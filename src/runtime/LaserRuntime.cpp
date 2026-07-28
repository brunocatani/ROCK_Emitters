#include "PCH.h"

#include "runtime/LaserRuntime.h"

#include <span>

namespace rock_emitters
{
    namespace
    {
        using namespace rock::provider;
        using laser_policy::EmitterIdentity;
        using laser_policy::ModuleIdentity;
        using laser_policy::ModuleKey;
        using laser_policy::Transform;
        using laser_policy::Vec3;

        constexpr std::uint32_t kOpenVrTriggerButton = 33;
        constexpr float kLaserMaximumDistanceGame = 4096.0f;
        constexpr float kRayStartBiasGame = 1.5f;
        constexpr float kHitCrossHalfExtentGame = 0.45f;
        constexpr float kNormalLineLengthGame = 2.0f;
        constexpr std::uint32_t kInputLeaseFrames = 2;
        constexpr std::uint32_t kOverlayLeaseFrames = 2;
        constexpr std::uint32_t kTargetGroup = 1;
        constexpr std::uint32_t kTargetPriority = 100;
        constexpr std::uint64_t kTargetRetryFrames = 90;
        constexpr std::size_t kMaxLaserModules =
            ROCK_PROVIDER_MAX_WORLD_RAYCASTS_PER_OWNER_PER_FRAME_V1;
        constexpr std::size_t kMaxLinesPerLaser = 5;
        constexpr std::size_t kMaxDebugLines =
            ROCK_PROVIDER_MAX_WORLD_RAYCASTS_PER_OWNER_PER_FRAME_V1 *
            kMaxLinesPerLaser;

        struct FrameModule
        {
            ModuleIdentity identity{};
            RockProviderWeaponEmitterV1 emitter{};
            bool effectStateKnown{ false };
            bool authoredActive{ false };
            std::size_t stateIndex{
                ROCK_PROVIDER_MAX_WORLD_RAYCASTS_PER_OWNER_PER_FRAME_V1
            };
        };

        [[nodiscard]] bool hasEmitterFlag(
            const std::uint32_t flags,
            const RockProviderWeaponEmitterFlagV1 flag) noexcept
        {
            return (flags & static_cast<std::uint32_t>(flag)) != 0;
        }

        [[nodiscard]] bool hasGripStateFlag(
            const std::uint32_t flags,
            const RockProviderEquippedWeaponGripStateFlagV1 flag) noexcept
        {
            return (flags & static_cast<std::uint32_t>(flag)) != 0;
        }

        [[nodiscard]] std::size_t boundedLength(
            const char* value,
            const std::size_t capacity) noexcept
        {
            if (!value) {
                return 0;
            }
            for (std::size_t index = 0; index < capacity; ++index) {
                if (value[index] == '\0') {
                    return index;
                }
            }
            return capacity;
        }

        [[nodiscard]] Transform toPolicyTransform(
            const RockProviderTransform& source) noexcept
        {
            Transform target{};
            std::copy(
                std::begin(source.rotate),
                std::end(source.rotate),
                std::begin(target.rotate));
            std::copy(
                std::begin(source.translate),
                std::end(source.translate),
                std::begin(target.translate));
            target.scale = source.scale;
            return target;
        }

        [[nodiscard]] bool finiteVector(const Vec3& value) noexcept
        {
            return std::isfinite(value.x) &&
                   std::isfinite(value.y) &&
                   std::isfinite(value.z);
        }

        [[nodiscard]] bool isEligibleLaserGrip(
            const RockProviderWeaponPartGripStateV1& grip,
            const std::uint64_t weaponGenerationKey) noexcept
        {
            if (grip.active == 0 ||
                grip.weaponGenerationKey != weaponGenerationKey) {
                return false;
            }
            return grip.partKind == static_cast<std::uint32_t>(
                       RockProviderWeaponPartKindV1::LaserSight) ||
                   grip.partKind == static_cast<std::uint32_t>(
                       RockProviderWeaponPartKindV1::
                           LaserFlashlightCombo);
        }

        void appendLine(
            std::array<RockProviderDebugOverlayLineV1, kMaxDebugLines>&
                lines,
            std::uint32_t& lineCount,
            const Vec3& start,
            const Vec3& end,
            const std::array<float, 4>& color) noexcept
        {
            if (lineCount >= lines.size() ||
                !finiteVector(start) ||
                !finiteVector(end)) {
                return;
            }
            auto& line = lines[lineCount++];
            line.startGame[0] = start.x;
            line.startGame[1] = start.y;
            line.startGame[2] = start.z;
            line.endGame[0] = end.x;
            line.endGame[1] = end.y;
            line.endGame[2] = end.z;
            std::copy(
                color.begin(),
                color.end(),
                std::begin(line.color));
        }

        [[nodiscard]] const char* handName(
            const RockProviderHand hand) noexcept
        {
            return hand == RockProviderHand::Left ? "left" : "right";
        }
    }

    LaserRuntime& LaserRuntime::get()
    {
        static LaserRuntime runtime;
        return runtime;
    }

    void LaserRuntime::start()
    {
        bool expected = false;
        if (!_discoveryStarted.compare_exchange_strong(
                expected,
                true,
                std::memory_order_acq_rel)) {
            return;
        }

        _discoveryThread = std::jthread(
            [this](const std::stop_token stopToken) {
                for (std::uint32_t attempt = 0;
                     !stopToken.stop_requested();
                     ++attempt) {
                    const bool logFailure =
                        attempt == 0 || (attempt % 20) == 19;
                    try {
                        if (connectOnce(logFailure)) {
                            return;
                        }
                    } catch (const std::exception& error) {
                        if (logFailure) {
                            logger::error(
                                "ROCK provider discovery failed: {}.",
                                error.what());
                        }
                    } catch (...) {
                        if (logFailure) {
                            logger::error(
                                "ROCK provider discovery failed with an "
                                "unknown exception.");
                        }
                    }
                    std::this_thread::sleep_for(250ms);
                }
            });
    }

    void LaserRuntime::requestSessionReset() noexcept
    {
        _sessionResetRequested.store(true, std::memory_order_release);
    }

    void LaserRuntime::shutdown()
    {
        if (_discoveryThread.joinable()) {
            _discoveryThread.request_stop();
            _discoveryThread.join();
        }

        const auto* api = RockProviderApi::inst;
        const auto callbackToken =
            _callbackToken.exchange(0, std::memory_order_acq_rel);
        const auto ownerToken =
            _ownerToken.exchange(0, std::memory_order_acq_rel);
        if (api && callbackToken != 0 && ownerToken != 0 &&
            api->unregisterFrameCallbackForOwnerV1) {
            (void)api->unregisterFrameCallbackForOwnerV1(
                ownerToken,
                callbackToken);
        }
        if (api && ownerToken != 0 && api->unregisterConsumerV1) {
            (void)api->unregisterConsumerV1(ownerToken);
        }
        resetWeaponState();
    }

    bool LaserRuntime::connectOnce(const bool logFailure)
    {
        if (_callbackToken.load(std::memory_order_acquire) != 0) {
            return true;
        }

        const int initializeResult = RockProviderApi::initialize(
            ROCK_PROVIDER_API_VERSION,
            ROCK_PROVIDER_API_V1_WORLD_RAYCASTS_TABLE_BYTES);
        const auto* api = RockProviderApi::inst;
        if (initializeResult != 0 || !api) {
            if (logFailure) {
                logger::warn(
                    "ROCK provider is not available yet (error {}).",
                    initializeResult);
            }
            return false;
        }

        RockProviderLimitsV1 limits{};
        const bool featuresAvailable =
            api->getProviderLimitsV1 &&
            api->getProviderLimitsV1(&limits) &&
            supportsWeaponPartInteractionV1(limits) &&
            supportsWeaponPartGripStateV1(limits) &&
            supportsRawWandButtonStateV1(limits) &&
            supportsWeaponEmittersV1(limits) &&
            supportsEquippedWeaponGripStateV1(limits) &&
            supportsDebugOverlayPublicationV1(limits) &&
            supportsOwnerFrameCallbacksV1() &&
            supportsWorldRaycastsV1();
        if (!featuresAvailable) {
            if (logFailure) {
                logger::warn(
                    "ROCK V1 is missing one or more emitter prototype "
                    "features.");
            }
            return false;
        }

        if (!api->registerConsumerV1 ||
            !api->unregisterConsumerV1 ||
            !api->registerFrameCallbackForOwnerV1 ||
            !api->unregisterFrameCallbackForOwnerV1 ||
            !api->setWeaponPartTargetsV1 ||
            !api->clearWeaponPartTargetsV1 ||
            !api->getWeaponPartGripStateV1 ||
            !api->getRawWandButtonStateV1 ||
            !api->setHandInputSuppressionV1 ||
            !api->clearHandInputSuppressionV1 ||
            !api->copyWeaponEmittersV1 ||
            !api->getEquippedWeaponGripStateV1 ||
            !api->publishDebugOverlayV1 ||
            !api->clearDebugOverlayV1 ||
            !api->queryWorldRaycastV1) {
            if (logFailure) {
                logger::warn(
                    "ROCK V1 table is missing a required function pointer.");
            }
            return false;
        }

        RockProviderConsumerRegistrationV1 registration{};
        std::snprintf(
            registration.modName,
            sizeof(registration.modName),
            "ROCK Emitters");
        registration.requestedCapabilities =
            static_cast<std::uint32_t>(
                RockProviderConsumerCapabilityV1::FrameSnapshots) |
            static_cast<std::uint32_t>(
                RockProviderConsumerCapabilityV1::
                    HandInputSuppression) |
            static_cast<std::uint32_t>(
                RockProviderConsumerCapabilityV1::
                    WeaponPartInteraction) |
            static_cast<std::uint32_t>(
                RockProviderConsumerCapabilityV1::
                    EquippedWeaponGripState) |
            static_cast<std::uint32_t>(
                RockProviderConsumerCapabilityV1::
                    DebugOverlayPublication) |
            static_cast<std::uint32_t>(
                RockProviderConsumerCapabilityV1::WorldRaycasts);

        RockProviderConsumerHandleV1 handle{};
        const auto registrationResult =
            api->registerConsumerV1(&registration, &handle);
        constexpr std::array requiredCapabilities{
            RockProviderConsumerCapabilityV1::FrameSnapshots,
            RockProviderConsumerCapabilityV1::HandInputSuppression,
            RockProviderConsumerCapabilityV1::WeaponPartInteraction,
            RockProviderConsumerCapabilityV1::EquippedWeaponGripState,
            RockProviderConsumerCapabilityV1::DebugOverlayPublication,
            RockProviderConsumerCapabilityV1::WorldRaycasts,
        };
        bool capabilitiesGranted =
            registrationResult == RockProviderResultV1::Ok &&
            handle.ownerToken != 0;
        for (const auto capability : requiredCapabilities) {
            capabilitiesGranted =
                capabilitiesGranted &&
                hasConsumerCapabilityV1(
                    handle.grantedCapabilities,
                    capability);
        }
        if (!capabilitiesGranted) {
            if (handle.ownerToken != 0) {
                (void)api->unregisterConsumerV1(handle.ownerToken);
            }
            if (logFailure) {
                logger::warn(
                    "ROCK consumer registration failed or omitted a "
                    "required capability (result {}).",
                    static_cast<std::uint32_t>(registrationResult));
            }
            return false;
        }

        _ownerToken.store(
            handle.ownerToken,
            std::memory_order_release);
        std::uint64_t callbackToken = 0;
        const auto callbackResult =
            api->registerFrameCallbackForOwnerV1(
                handle.ownerToken,
                &LaserRuntime::onRockFrame,
                this,
                &callbackToken);
        if (callbackResult != RockProviderResultV1::Ok ||
            callbackToken == 0) {
            _ownerToken.store(0, std::memory_order_release);
            (void)api->unregisterConsumerV1(handle.ownerToken);
            if (logFailure) {
                logger::warn(
                    "ROCK rejected the owner frame callback (result {}).",
                    static_cast<std::uint32_t>(callbackResult));
            }
            return false;
        }

        _callbackToken.store(
            callbackToken,
            std::memory_order_release);
        logger::info(
            "Connected to ROCK V1: owner={}, callback={}, ray budget={} "
            "per frame.",
            handle.ownerToken,
            callbackToken,
            ROCK_PROVIDER_MAX_WORLD_RAYCASTS_PER_OWNER_PER_FRAME_V1);
        return true;
    }

    void ROCK_PROVIDER_CALL LaserRuntime::onRockFrame(
        const RockProviderFrameSnapshot* snapshot,
        void* userData) noexcept
    {
        if (!snapshot || !userData) {
            return;
        }
        auto* runtime = static_cast<LaserRuntime*>(userData);
        try {
            runtime->processFrame(*snapshot);
        } catch (const std::exception& error) {
            logger::error(
                "Laser frame failed: {}.",
                error.what());
        } catch (...) {
            logger::error(
                "Laser frame failed with an unknown exception.");
        }
    }

    void LaserRuntime::resetWeaponState() noexcept
    {
        _weaponGenerationKey = 0;
        _targetsWeaponGenerationKey = 0;
        _nextTargetRetryFrame = 0;
        _moduleStates = {};
        for (auto& hand : _hands) {
            hand.trigger.reset();
            hand.suppressionActive = false;
        }
        _overlayPublished = false;
        _lastTargetInstallResult = -1;
        _lastRaycastResult = -1;
        _lastOverlayResult = -1;
    }

    void LaserRuntime::clearTransientResources(
        const RockProviderFrameSnapshot& snapshot)
    {
        (void)snapshot;
        const auto* api = RockProviderApi::inst;
        const auto ownerToken =
            _ownerToken.load(std::memory_order_acquire);
        if (!api || ownerToken == 0) {
            return;
        }

        constexpr std::array hands{
            RockProviderHand::Right,
            RockProviderHand::Left,
        };
        for (std::size_t index = 0; index < hands.size(); ++index) {
            if (_hands[index].suppressionActive) {
                (void)api->clearHandInputSuppressionV1(
                    ownerToken,
                    hands[index]);
                _hands[index].suppressionActive = false;
            }
            _hands[index].trigger.reset();
        }
        if (_overlayPublished) {
            (void)api->clearDebugOverlayV1(ownerToken);
            _overlayPublished = false;
        }
        if (_targetsWeaponGenerationKey != 0) {
            (void)api->clearWeaponPartTargetsV1(ownerToken);
            _targetsWeaponGenerationKey = 0;
        }
    }

    std::size_t LaserRuntime::findOrCreateModuleState(
        const ModuleKey& key,
        const bool seedEnabled)
    {
        for (std::size_t index = 0;
             index < _moduleStates.size();
             ++index) {
            if (_moduleStates[index].occupied &&
                _moduleStates[index].key == key) {
                return index;
            }
        }
        for (std::size_t index = 0;
             index < _moduleStates.size();
             ++index) {
            if (_moduleStates[index].occupied) {
                continue;
            }
            _moduleStates[index].occupied = true;
            _moduleStates[index].enabled = seedEnabled;
            _moduleStates[index].explicitlyToggled = false;
            _moduleStates[index].key = key;
            return index;
        }
        return _moduleStates.size();
    }

    void LaserRuntime::processFrame(
        const RockProviderFrameSnapshot& snapshot)
    {
        const auto* api = RockProviderApi::inst;
        const auto ownerToken =
            _ownerToken.load(std::memory_order_acquire);
        if (!api || ownerToken == 0) {
            return;
        }

        if (_sessionResetRequested.exchange(
                false,
                std::memory_order_acq_rel)) {
            clearTransientResources(snapshot);
            resetWeaponState();
        }

        if (snapshot.providerReady == 0 ||
            snapshot.weaponGenerationKey == 0) {
            if (_weaponGenerationKey != 0 ||
                _overlayPublished ||
                _targetsWeaponGenerationKey != 0) {
                clearTransientResources(snapshot);
                resetWeaponState();
            }
            return;
        }

        if (_weaponGenerationKey != snapshot.weaponGenerationKey) {
            clearTransientResources(snapshot);
            resetWeaponState();
            _weaponGenerationKey = snapshot.weaponGenerationKey;
            logger::info(
                "Weapon generation {}: rebuilding laser-module state.",
                _weaponGenerationKey);
        }

        if (_targetsWeaponGenerationKey != _weaponGenerationKey &&
            snapshot.frameIndex >= _nextTargetRetryFrame) {
            std::array<RockProviderWeaponPartTargetV1, 2> targets{};
            constexpr std::array partKinds{
                RockProviderWeaponPartKindV1::LaserSight,
                RockProviderWeaponPartKindV1::LaserFlashlightCombo,
            };
            for (std::size_t index = 0;
                 index < targets.size();
                 ++index) {
                auto& target = targets[index];
                target.flags =
                    static_cast<std::uint32_t>(
                        RockProviderWeaponPartTargetFlagV1::
                            MatchPartKind) |
                    static_cast<std::uint32_t>(
                        RockProviderWeaponPartTargetFlagV1::
                            NonExclusive);
                target.grabMode =
                    RockProviderWeaponPartGrabModeV1::AttachOnly;
                target.weaponGenerationKey = _weaponGenerationKey;
                target.partKind =
                    static_cast<std::uint32_t>(partKinds[index]);
                target.groupId = kTargetGroup;
                target.priority = kTargetPriority;
            }
            const auto targetResult =
                api->setWeaponPartTargetsV1(
                    ownerToken,
                    targets.data(),
                    static_cast<std::uint32_t>(targets.size()));
            const int resultValue =
                static_cast<int>(targetResult);
            if (targetResult == RockProviderResultV1::Ok) {
                _targetsWeaponGenerationKey = _weaponGenerationKey;
                _lastTargetInstallResult = resultValue;
            } else {
                _nextTargetRetryFrame =
                    snapshot.frameIndex + kTargetRetryFrames;
                if (_lastTargetInstallResult != resultValue) {
                    logger::warn(
                        "Laser part target registration failed "
                        "(result {}); normal ROCK grip behavior remains.",
                        resultValue);
                    _lastTargetInstallResult = resultValue;
                }
            }
        }

        RockProviderEquippedWeaponGripStateV1 weaponGrip{};
        if (!api->getEquippedWeaponGripStateV1(
                ownerToken,
                &weaponGrip) ||
            !hasGripStateFlag(
                weaponGrip.flags,
                RockProviderEquippedWeaponGripStateFlagV1::Valid) ||
            weaponGrip.weaponGenerationKey !=
                _weaponGenerationKey) {
            clearTransientResources(snapshot);
            return;
        }

        std::array<
            RockProviderWeaponEmitterV1,
            ROCK_PROVIDER_MAX_WEAPON_EMITTERS_V1>
            emitters{};
        const auto emitterCount =
            (std::min)(
                api->copyWeaponEmittersV1(
                    emitters.data(),
                    static_cast<std::uint32_t>(emitters.size())),
                static_cast<std::uint32_t>(emitters.size()));

        std::array<FrameModule, kMaxLaserModules> frameModules{};
        std::uint32_t frameModuleCount = 0;
        for (std::uint32_t emitterIndex = 0;
             emitterIndex < emitterCount;
             ++emitterIndex) {
            const auto& emitter = emitters[emitterIndex];
            if (emitter.kind != RockProviderWeaponEmitterKindV1::Laser ||
                emitter.weaponGenerationKey != _weaponGenerationKey ||
                !hasEmitterFlag(
                    emitter.flags,
                    RockProviderWeaponEmitterFlagV1::TransformValid) ||
                !hasEmitterFlag(
                    emitter.flags,
                    RockProviderWeaponEmitterFlagV1::DirectionValid)) {
                continue;
            }

            const auto sourceNameLength = boundedLength(
                emitter.sourceName,
                sizeof(emitter.sourceName));
            const auto key = laser_policy::makeModuleKey(
                EmitterIdentity{
                    .omodFormId = emitter.omodFormId,
                    .attachPointFormId =
                        emitter.attachPointFormId,
                    .addOnNodeValue = emitter.addOnNodeValue,
                    .sourceName = std::string_view(
                        emitter.sourceName,
                        sourceNameLength),
                    .stableRow = emitterIndex,
                });

            FrameModule* module = nullptr;
            for (std::uint32_t moduleIndex = 0;
                 moduleIndex < frameModuleCount;
                 ++moduleIndex) {
                if (frameModules[moduleIndex].identity.key == key) {
                    module = &frameModules[moduleIndex];
                    break;
                }
            }
            if (!module) {
                if (frameModuleCount >= frameModules.size()) {
                    continue;
                }
                module = &frameModules[frameModuleCount++];
                module->identity = {
                    .key = key,
                    .omodFormId = emitter.omodFormId,
                    .attachPointFormId =
                        emitter.attachPointFormId,
                };
                module->emitter = emitter;
            }

            if (hasEmitterFlag(
                    emitter.flags,
                    RockProviderWeaponEmitterFlagV1::
                        EffectStateKnown)) {
                module->effectStateKnown = true;
                module->authoredActive =
                    module->authoredActive || emitter.active != 0;
            }
        }

        for (std::uint32_t moduleIndex = 0;
             moduleIndex < frameModuleCount;
             ++moduleIndex) {
            auto& module = frameModules[moduleIndex];
            module.stateIndex = findOrCreateModuleState(
                module.identity.key,
                module.effectStateKnown && module.authoredActive);
        }

        std::array<ModuleIdentity, kMaxLaserModules> moduleIdentities{};
        for (std::uint32_t moduleIndex = 0;
             moduleIndex < frameModuleCount;
             ++moduleIndex) {
            moduleIdentities[moduleIndex] =
                frameModules[moduleIndex].identity;
        }

        constexpr std::array hands{
            RockProviderHand::Right,
            RockProviderHand::Left,
        };
        std::array<bool, kMaxLaserModules> toggledThisFrame{};
        for (std::size_t handIndex = 0;
             handIndex < hands.size();
             ++handIndex) {
            const auto hand = hands[handIndex];
            RockProviderWeaponPartGripStateV1 grip{};
            const bool gripAvailable =
                api->getWeaponPartGripStateV1(hand, &grip);
            int moduleIndex = -1;
            if (gripAvailable &&
                isEligibleLaserGrip(
                    grip,
                    _weaponGenerationKey)) {
                moduleIndex = laser_policy::selectModuleForGrip(
                    std::span<const ModuleIdentity>(
                        moduleIdentities.data(),
                        frameModuleCount),
                    grip.omodFormId,
                    grip.attachPointFormId);
            }

            auto& handState = _hands[handIndex];
            if (moduleIndex < 0 ||
                frameModules[static_cast<std::size_t>(moduleIndex)]
                        .stateIndex >=
                    _moduleStates.size()) {
                if (handState.suppressionActive) {
                    (void)api->clearHandInputSuppressionV1(
                        ownerToken,
                        hand);
                    handState.suppressionActive = false;
                }
                handState.trigger.reset();
                continue;
            }

            RockProviderHandInputSuppressionRequestV1 suppression{};
            suppression.hand = hand;
            suppression.flags =
                static_cast<std::uint32_t>(
                    RockProviderHandInputSuppressionFlagV1::
                        SuppressHeldWeaponTriggerEquip) |
                static_cast<std::uint32_t>(
                    RockProviderHandInputSuppressionFlagV1::
                        SuppressOpenVrGameInput);
            suppression.leaseFrames = kInputLeaseFrames;
            suppression.worldGeneration = snapshot.worldGeneration;
            suppression.skeletonGeneration =
                snapshot.skeletonGeneration;
            suppression.providerGeneration =
                snapshot.providerGeneration;
            const auto suppressionResult =
                api->setHandInputSuppressionV1(
                    ownerToken,
                    &suppression);
            if (suppressionResult != RockProviderResultV1::Ok) {
                handState.suppressionActive = false;
                handState.trigger.reset();
                continue;
            }
            handState.suppressionActive = true;

            RockProviderRawWandButtonStateV1 input{};
            const bool inputRead =
                api->getRawWandButtonStateV1(
                    hand,
                    kOpenVrTriggerButton,
                    &input);
            const bool shouldToggle = handState.trigger.update(
                true,
                inputRead && input.available != 0,
                inputRead && input.held != 0);
            if (!shouldToggle) {
                continue;
            }

            auto& frameModule =
                frameModules[static_cast<std::size_t>(moduleIndex)];
            if (toggledThisFrame[
                    static_cast<std::size_t>(moduleIndex)]) {
                continue;
            }
            toggledThisFrame[
                static_cast<std::size_t>(moduleIndex)] = true;
            auto& moduleState =
                _moduleStates[frameModule.stateIndex];
            moduleState.enabled = !moduleState.enabled;
            moduleState.explicitlyToggled = true;
            logger::info(
                "{}-hand trigger toggled laser module {}:{} {}.",
                handName(hand),
                static_cast<std::uint32_t>(
                    frameModule.identity.key.kind),
                frameModule.identity.key.value,
                moduleState.enabled ? "on" : "off");
        }

        const auto weaponWorld =
            toPolicyTransform(weaponGrip.weaponWorld);
        std::array<
            RockProviderDebugOverlayLineV1,
            kMaxDebugLines>
            lines{};
        std::uint32_t lineCount = 0;
        constexpr std::array<float, 4> laserColor{
            1.0f,
            0.02f,
            0.01f,
            1.0f,
        };
        constexpr std::array<float, 4> hitColor{
            1.0f,
            0.18f,
            0.04f,
            1.0f,
        };
        constexpr std::array<float, 4> normalColor{
            1.0f,
            0.85f,
            0.05f,
            1.0f,
        };

        for (std::uint32_t moduleIndex = 0;
             moduleIndex < frameModuleCount;
             ++moduleIndex) {
            const auto& module = frameModules[moduleIndex];
            if (module.stateIndex >= _moduleStates.size() ||
                !_moduleStates[module.stateIndex].enabled) {
                continue;
            }

            const Vec3 localOrigin{
                module.emitter.weaponLocalTransform.translate[0],
                module.emitter.weaponLocalTransform.translate[1],
                module.emitter.weaponLocalTransform.translate[2],
            };
            const Vec3 localDirection{
                module.emitter.forwardWeaponLocal.x,
                module.emitter.forwardWeaponLocal.y,
                module.emitter.forwardWeaponLocal.z,
            };
            const Vec3 worldOrigin =
                laser_policy::transformPoint(
                    weaponWorld,
                    localOrigin);
            Vec3 worldDirection{};
            if (!finiteVector(worldOrigin) ||
                !laser_policy::transformDirection(
                    weaponWorld,
                    localDirection,
                    worldDirection)) {
                continue;
            }

            RockProviderWorldRaycastRequestV1 request{};
            request.startGame = {
                worldOrigin.x +
                    worldDirection.x * kRayStartBiasGame,
                worldOrigin.y +
                    worldDirection.y * kRayStartBiasGame,
                worldOrigin.z +
                    worldDirection.z * kRayStartBiasGame,
            };
            request.directionGame = {
                worldDirection.x,
                worldDirection.y,
                worldDirection.z,
            };
            request.maxDistanceGame =
                kLaserMaximumDistanceGame - kRayStartBiasGame;
            request.worldGeneration = snapshot.worldGeneration;
            request.skeletonGeneration =
                snapshot.skeletonGeneration;
            request.providerGeneration =
                snapshot.providerGeneration;

            RockProviderWorldRaycastResultV1 raycast{};
            const auto raycastResult = api->queryWorldRaycastV1(
                ownerToken,
                &request,
                &raycast);
            const int raycastResultValue =
                static_cast<int>(raycastResult);
            if (raycastResult != RockProviderResultV1::Ok) {
                if (_lastRaycastResult != raycastResultValue) {
                    logger::warn(
                        "World raycast unavailable (result {}).",
                        raycastResultValue);
                    _lastRaycastResult = raycastResultValue;
                }
                if (raycastResult ==
                    RockProviderResultV1::CapacityFull) {
                    break;
                }
                continue;
            }
            _lastRaycastResult =
                static_cast<int>(RockProviderResultV1::Ok);

            const Vec3 hitPoint{
                raycast.hitPointGame.x,
                raycast.hitPointGame.y,
                raycast.hitPointGame.z,
            };
            appendLine(
                lines,
                lineCount,
                worldOrigin,
                hitPoint,
                laserColor);

            if (raycast.hit == 0) {
                continue;
            }

            appendLine(
                lines,
                lineCount,
                {
                    hitPoint.x - kHitCrossHalfExtentGame,
                    hitPoint.y,
                    hitPoint.z,
                },
                {
                    hitPoint.x + kHitCrossHalfExtentGame,
                    hitPoint.y,
                    hitPoint.z,
                },
                hitColor);
            appendLine(
                lines,
                lineCount,
                {
                    hitPoint.x,
                    hitPoint.y - kHitCrossHalfExtentGame,
                    hitPoint.z,
                },
                {
                    hitPoint.x,
                    hitPoint.y + kHitCrossHalfExtentGame,
                    hitPoint.z,
                },
                hitColor);
            appendLine(
                lines,
                lineCount,
                {
                    hitPoint.x,
                    hitPoint.y,
                    hitPoint.z - kHitCrossHalfExtentGame,
                },
                {
                    hitPoint.x,
                    hitPoint.y,
                    hitPoint.z + kHitCrossHalfExtentGame,
                },
                hitColor);

            const auto normalFlag =
                static_cast<std::uint32_t>(
                    RockProviderWorldRaycastResultFlagV1::
                        NormalValid);
            if ((raycast.flags & normalFlag) != 0) {
                appendLine(
                    lines,
                    lineCount,
                    hitPoint,
                    {
                        hitPoint.x +
                            raycast.hitNormalGame.x *
                                kNormalLineLengthGame,
                        hitPoint.y +
                            raycast.hitNormalGame.y *
                                kNormalLineLengthGame,
                        hitPoint.z +
                            raycast.hitNormalGame.z *
                                kNormalLineLengthGame,
                    },
                    normalColor);
            }
        }

        RockProviderDebugOverlayPublicationV1 publication{};
        publication.lineCount = lineCount;
        publication.lines =
            lineCount != 0 ? lines.data() : nullptr;
        publication.worldGeneration = snapshot.worldGeneration;
        publication.skeletonGeneration =
            snapshot.skeletonGeneration;
        publication.providerGeneration =
            snapshot.providerGeneration;
        publication.leaseFrames = kOverlayLeaseFrames;
        const auto overlayResult = api->publishDebugOverlayV1(
            ownerToken,
            &publication);
        const int overlayResultValue =
            static_cast<int>(overlayResult);
        if (overlayResult != RockProviderResultV1::Ok &&
            _lastOverlayResult != overlayResultValue) {
            logger::warn(
                "Debug overlay publication failed (result {}).",
                overlayResultValue);
        }
        _lastOverlayResult = overlayResultValue;
        _overlayPublished =
            overlayResult == RockProviderResultV1::Ok &&
            lineCount != 0;
    }
}
