#include "PCH.h"

#include "runtime/LaserRuntime.h"
#include "runtime/LaserDotPolicy.h"
#include "runtime/MuzzleRayPolicy.h"

namespace rock_emitters
{
    namespace
    {
        using namespace rock::provider;
        using muzzle_ray_policy::MuzzleRay;
        using muzzle_ray_policy::Vec3;

        constexpr float kLaserMaximumDistanceGame = 4096.0f;
        constexpr float kHitCrossHalfExtentGame = 0.45f;
        constexpr float kNormalLineLengthGame = 2.0f;
        constexpr std::uint32_t kOverlayLeaseFrames = 2;
        constexpr std::size_t kMaxDebugLines = 5;
        constexpr std::uint32_t kDiagnosticGripQueryFailed = 1u << 0;
        constexpr std::uint32_t kDiagnosticGripInvalid = 1u << 1;
        constexpr std::uint32_t kDiagnosticMuzzleUnavailable = 1u << 2;
        constexpr std::uint32_t kDiagnosticGenerationMismatch = 1u << 3;
        constexpr std::uint32_t kDiagnosticRayInvalid = 1u << 4;
        constexpr std::uint32_t kDiagnosticRaycastMiss = 1u << 5;
        constexpr std::uint32_t kDiagnosticHitPoseInvalid = 1u << 6;
        constexpr std::uint32_t kDiagnosticDotSceneRejected = 1u << 7;
        constexpr std::uint32_t kDiagnosticDotVisible = 1u << 8;
        constexpr std::uint32_t
            kDiagnosticHitLightSceneRejected = 1u << 9;
        constexpr std::uint32_t
            kDiagnosticHitLightVisible = 1u << 10;

        [[nodiscard]] bool hasGripStateFlag(
            const std::uint32_t flags,
            const RockProviderEquippedWeaponGripStateFlagV1 flag) noexcept
        {
            return (flags & static_cast<std::uint32_t>(flag)) != 0;
        }

        [[nodiscard]] bool finiteVector(const Vec3& value) noexcept
        {
            return std::isfinite(value.x) &&
                   std::isfinite(value.y) &&
                   std::isfinite(value.z);
        }

        [[nodiscard]] Vec3 toVector(
            const RockProviderPoint3& point) noexcept
        {
            return { point.x, point.y, point.z };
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
                _config.initialize();
                for (std::uint32_t attempt = 0;
                     !stopToken.stop_requested();
                     ++attempt) {
                    _config.poll();
                    if (_callbackToken.load(
                            std::memory_order_acquire) == 0) {
                        const bool logFailure =
                            attempt == 0 || (attempt % 20) == 19;
                        try {
                            (void)connectOnce(logFailure);
                        } catch (const std::exception& error) {
                            if (logFailure) {
                                logger::error(
                                    "ROCK provider discovery failed: {}.",
                                    error.what());
                            }
                        } catch (...) {
                            if (logFailure) {
                                logger::error(
                                    "ROCK provider discovery failed with "
                                    "an unknown exception.");
                            }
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
            supportsEquippedWeaponGripStateV1(limits) &&
            supportsDebugOverlayPublicationV1(limits) &&
            supportsOwnerFrameCallbacksV1() &&
            supportsWorldRaycastsV1();
        if (!featuresAvailable) {
            if (logFailure) {
                logger::warn(
                    "ROCK V1 is missing one or more universal muzzle-ray "
                    "features.");
            }
            return false;
        }

        if (!api->registerConsumerV1 ||
            !api->unregisterConsumerV1 ||
            !api->registerFrameCallbackForOwnerV1 ||
            !api->unregisterFrameCallbackForOwnerV1 ||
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
            "Connected to ROCK V1: owner={}, callback={}; the native "
            "surface dot, non-shadow hit light, and optional debug "
            "visualizer share one exact-origin muzzle ray per enabled "
            "frame.",
            handle.ownerToken,
            callbackToken);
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
                "Muzzle-ray frame failed: {}.",
                error.what());
        } catch (...) {
            logger::error(
                "Muzzle-ray frame failed with an unknown exception.");
        }
    }

    void LaserRuntime::resetWeaponState() noexcept
    {
        _weaponGenerationKey = 0;
        _weaponDiagnosticMask = 0;
        _lastRaycastResult = -1;
        _lastOverlayResult = -1;
    }

    void LaserRuntime::hideHitEffects() noexcept
    {
        _laserDot.hide();
        _hitLight.hide();
    }

    void LaserRuntime::resetHitEffects() noexcept
    {
        _laserDot.reset();
        _hitLight.reset();
    }

    void LaserRuntime::clearOverlay() noexcept
    {
        if (!_overlayPublished) {
            return;
        }
        const auto* api = RockProviderApi::inst;
        const auto ownerToken =
            _ownerToken.load(std::memory_order_acquire);
        if (api && ownerToken != 0 && api->clearDebugOverlayV1) {
            (void)api->clearDebugOverlayV1(ownerToken);
        }
        _overlayPublished = false;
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
            clearOverlay();
            resetHitEffects();
            _worldGeneration = 0;
            resetWeaponState();
        }

        if (_worldGeneration != snapshot.worldGeneration) {
            clearOverlay();
            resetHitEffects();
            resetWeaponState();
            _worldGeneration = snapshot.worldGeneration;
        }

        const auto settings = _config.snapshot();
        if (!settings.enabled ||
            (!settings.dotEnabled &&
             !settings.hitLightEnabled &&
             !settings.debugVisualizer) ||
            snapshot.providerReady == 0 ||
            snapshot.menuBlocking != 0 ||
            snapshot.configBlocking != 0 ||
             snapshot.weaponGenerationKey == 0) {
            clearOverlay();
            hideHitEffects();
            resetWeaponState();
            return;
        }

        if (_weaponGenerationKey != snapshot.weaponGenerationKey) {
            clearOverlay();
            hideHitEffects();
            resetWeaponState();
            _weaponGenerationKey = snapshot.weaponGenerationKey;
            logger::info(
                "Weapon generation {}: laser dot={}, hit light={}, "
                "debug visualizer={}.",
                _weaponGenerationKey,
                settings.dotEnabled,
                settings.hitLightEnabled,
                settings.debugVisualizer);
        }

        /*
         * A missing impact effect can fail at independent provider, raycast,
         * policy, mesh-scene, light-scene, or renderer-registration gates.
         * Record each reached stage once per weapon generation so one runtime
         * session identifies the broken gate without per-frame log traffic.
         */
        const auto logDiagnosticOnce =
            [this](const std::uint32_t stage) noexcept {
                if ((_weaponDiagnosticMask & stage) != 0) {
                    return false;
                }
                _weaponDiagnosticMask |= stage;
                return true;
            };

        RockProviderEquippedWeaponGripStateV1 weaponState{};
        const bool weaponStateQuerySucceeded =
            api->getEquippedWeaponGripStateV1(
                ownerToken,
                &weaponState);
        if (!weaponStateQuerySucceeded) {
            if (logDiagnosticOnce(kDiagnosticGripQueryFailed)) {
                logger::warn(
                    "Laser trace stage=grip-query-failed "
                    "snapshotGeneration={}.",
                    snapshot.weaponGenerationKey);
            }
            clearOverlay();
            hideHitEffects();
            return;
        }
        if (!hasGripStateFlag(
                weaponState.flags,
                RockProviderEquippedWeaponGripStateFlagV1::Valid)) {
            if (logDiagnosticOnce(kDiagnosticGripInvalid)) {
                logger::warn(
                    "Laser trace stage=grip-invalid flags=0x{:08X} "
                    "stateGeneration={} snapshotGeneration={}.",
                    weaponState.flags,
                    weaponState.weaponGenerationKey,
                    snapshot.weaponGenerationKey);
            }
            clearOverlay();
            hideHitEffects();
            return;
        }
        if (!hasGripStateFlag(
                weaponState.flags,
                RockProviderEquippedWeaponGripStateFlagV1::
                    MuzzleWorldValid)) {
            if (logDiagnosticOnce(
                    kDiagnosticMuzzleUnavailable)) {
                logger::warn(
                    "Laser trace stage=muzzle-unavailable "
                    "flags=0x{:08X} stateGeneration={} "
                    "snapshotGeneration={} origin=({:.3f},{:.3f},"
                    "{:.3f}) direction=({:.6f},{:.6f},{:.6f}).",
                    weaponState.flags,
                    weaponState.weaponGenerationKey,
                    snapshot.weaponGenerationKey,
                    weaponState.muzzleOriginGame.x,
                    weaponState.muzzleOriginGame.y,
                    weaponState.muzzleOriginGame.z,
                    weaponState.muzzleDirectionGame.x,
                    weaponState.muzzleDirectionGame.y,
                    weaponState.muzzleDirectionGame.z);
            }
            clearOverlay();
            hideHitEffects();
            return;
        }
        if (weaponState.weaponGenerationKey !=
            snapshot.weaponGenerationKey) {
            if (logDiagnosticOnce(
                    kDiagnosticGenerationMismatch)) {
                logger::warn(
                    "Laser trace stage=generation-mismatch "
                    "stateGeneration={} snapshotGeneration={}.",
                    weaponState.weaponGenerationKey,
                    snapshot.weaponGenerationKey);
            }
            clearOverlay();
            hideHitEffects();
            return;
        }

        MuzzleRay ray{};
        if (!muzzle_ray_policy::buildMuzzleRay(
                toVector(weaponState.muzzleOriginGame),
                toVector(weaponState.muzzleDirectionGame),
                kLaserMaximumDistanceGame,
                ray)) {
            if (logDiagnosticOnce(kDiagnosticRayInvalid)) {
                logger::warn(
                    "Laser trace stage=ray-invalid "
                    "origin=({:.3f},{:.3f},{:.3f}) "
                    "direction=({:.6f},{:.6f},{:.6f}).",
                    weaponState.muzzleOriginGame.x,
                    weaponState.muzzleOriginGame.y,
                    weaponState.muzzleOriginGame.z,
                    weaponState.muzzleDirectionGame.x,
                    weaponState.muzzleDirectionGame.y,
                    weaponState.muzzleDirectionGame.z);
            }
            clearOverlay();
            hideHitEffects();
            return;
        }

        RockProviderWorldRaycastRequestV1 request{};
        request.startGame = {
            ray.visualOrigin.x,
            ray.visualOrigin.y,
            ray.visualOrigin.z,
        };
        request.directionGame = {
            ray.direction.x,
            ray.direction.y,
            ray.direction.z,
        };
        request.maxDistanceGame = ray.maximumDistanceGame;
        request.worldGeneration = snapshot.worldGeneration;
        request.skeletonGeneration = snapshot.skeletonGeneration;
        request.providerGeneration = snapshot.providerGeneration;

        RockProviderWorldRaycastResultV1 raycast{};
        const auto raycastResult = api->queryWorldRaycastV1(
            ownerToken,
            &request,
            &raycast);
        const int raycastResultValue =
            static_cast<int>(raycastResult);
        if (raycastResult != RockProviderResultV1::Ok) {
            clearOverlay();
            hideHitEffects();
            if (_lastRaycastResult != raycastResultValue) {
                logger::warn(
                    "World raycast unavailable (result {}).",
                    raycastResultValue);
                _lastRaycastResult = raycastResultValue;
            }
            return;
        }
        _lastRaycastResult =
            static_cast<int>(RockProviderResultV1::Ok);

        const auto hitPoint = toVector(raycast.hitPointGame);
        const auto normalFlag =
            static_cast<std::uint32_t>(
                RockProviderWorldRaycastResultFlagV1::NormalValid);
        const bool normalValid =
            (raycast.flags & normalFlag) != 0;
        const bool hitEffectEnabled =
            settings.dotEnabled || settings.hitLightEnabled;
        if (hitEffectEnabled && raycast.hit != 0) {
            laser_dot_policy::LaserDotPose hitPose{};
            const Vec3 hitNormal = normalValid ?
                toVector(raycast.hitNormalGame) :
                Vec3{};
            if (!laser_dot_policy::buildLaserDotPose(
                    hitPoint,
                    hitNormal,
                    ray.direction,
                    raycast.hitDistanceGame,
                    settings.dotRadiusGame,
                    settings.dotSurfaceOffsetGame,
                    hitPose)) {
                if (logDiagnosticOnce(
                        kDiagnosticHitPoseInvalid)) {
                    logger::warn(
                        "Laser trace stage=hit-pose-invalid "
                        "hitDistance={:.3f} hit=({:.3f},{:.3f},"
                        "{:.3f}) normalValid={} normal=({:.6f},"
                        "{:.6f},{:.6f}).",
                        raycast.hitDistanceGame,
                        raycast.hitPointGame.x,
                        raycast.hitPointGame.y,
                        raycast.hitPointGame.z,
                        normalValid,
                        raycast.hitNormalGame.x,
                        raycast.hitNormalGame.y,
                        raycast.hitNormalGame.z);
                }
                hideHitEffects();
            } else {
                if (!settings.dotEnabled) {
                    _laserDot.hide();
                } else {
                    float effectiveEmissionScale = 0.0f;
                    const bool emissionScaleValid =
                        laser_dot_policy::resolveDistanceEmissionScale(
                            raycast.hitDistanceGame,
                            settings.dotEmissionScale,
                            settings.dotNearEmissionScale,
                            effectiveEmissionScale);
                    if (!emissionScaleValid ||
                        !_laserDot.show(
                            hitPose,
                            effectiveEmissionScale)) {
                        if (logDiagnosticOnce(
                                kDiagnosticDotSceneRejected)) {
                            logger::warn(
                                "Laser trace "
                                "stage=dot-scene-rejected "
                                "center=({:.3f},{:.3f},{:.3f}) "
                                "configuredRadius={:.3f} "
                                "renderRadius={:.3f} "
                                "farEmission={:.3f} "
                                "nearEmission={:.3f} "
                                "effectiveEmission={:.3f}.",
                                hitPose.centerGame.x,
                                hitPose.centerGame.y,
                                hitPose.centerGame.z,
                                hitPose.configuredRadiusGame,
                                hitPose.renderRadiusGame,
                                settings.dotEmissionScale,
                                settings.dotNearEmissionScale,
                                effectiveEmissionScale);
                        }
                        _laserDot.hide();
                    } else if (logDiagnosticOnce(
                                   kDiagnosticDotVisible)) {
                        logger::info(
                            "Laser trace stage=dot-visible "
                            "hitDistance={:.3f} "
                            "hit=({:.3f},{:.3f},{:.3f}) "
                            "normalValid={} "
                            "configuredRadius={:.3f} "
                            "renderRadius={:.3f} "
                            "farEmission={:.3f} "
                            "nearEmission={:.3f} "
                            "effectiveEmission={:.3f}.",
                            raycast.hitDistanceGame,
                            raycast.hitPointGame.x,
                            raycast.hitPointGame.y,
                            raycast.hitPointGame.z,
                            normalValid,
                            hitPose.configuredRadiusGame,
                            hitPose.renderRadiusGame,
                            settings.dotEmissionScale,
                            settings.dotNearEmissionScale,
                            effectiveEmissionScale);
                    }
                }

                if (!settings.hitLightEnabled) {
                    _hitLight.hide();
                } else if (!_hitLight.show(
                               hitPose,
                               settings.hitLightIntensity,
                               settings
                                   .hitLightSurfaceOffsetGame)) {
                    if (logDiagnosticOnce(
                            kDiagnosticHitLightSceneRejected)) {
                        logger::warn(
                            "Laser trace "
                            "stage=hit-light-scene-rejected "
                            "center=({:.3f},{:.3f},{:.3f}) "
                            "intensity={:.3f} surfaceOffset={:.3f}.",
                            hitPose.centerGame.x,
                            hitPose.centerGame.y,
                            hitPose.centerGame.z,
                            settings.hitLightIntensity,
                            settings
                                .hitLightSurfaceOffsetGame);
                    }
                    _hitLight.hide();
                } else if (logDiagnosticOnce(
                               kDiagnosticHitLightVisible)) {
                    logger::info(
                        "Laser trace stage=hit-light-visible "
                        "hitDistance={:.3f} intensity={:.3f} "
                        "surfaceOffset={:.3f}.",
                        raycast.hitDistanceGame,
                        settings.hitLightIntensity,
                        settings.hitLightSurfaceOffsetGame);
                }
            }
        } else {
            if (hitEffectEnabled &&
                logDiagnosticOnce(kDiagnosticRaycastMiss)) {
                logger::info(
                    "Laser trace stage=raycast-miss "
                    "origin=({:.3f},{:.3f},{:.3f}) "
                    "direction=({:.6f},{:.6f},{:.6f}) "
                    "endpoint=({:.3f},{:.3f},{:.3f}).",
                    ray.visualOrigin.x,
                    ray.visualOrigin.y,
                    ray.visualOrigin.z,
                    ray.direction.x,
                    ray.direction.y,
                    ray.direction.z,
                    raycast.hitPointGame.x,
                    raycast.hitPointGame.y,
                    raycast.hitPointGame.z);
            }
            hideHitEffects();
        }

        if (!settings.debugVisualizer) {
            clearOverlay();
            return;
        }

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

        appendLine(
            lines,
            lineCount,
            ray.visualOrigin,
            hitPoint,
            laserColor);

        if (raycast.hit != 0) {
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

            if (normalValid) {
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
        publication.lines = lines.data();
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
        if (overlayResult != RockProviderResultV1::Ok) {
            clearOverlay();
            return;
        }
        _overlayPublished = lineCount != 0;
    }
}
