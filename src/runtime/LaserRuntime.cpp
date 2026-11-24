#include "PCH.h"
#include "support/CrashCapture.h"

#include "runtime/LaserRuntime.h"
#include <Windows.h>
#include "runtime/LaserDotPolicy.h"
#include "runtime/MuzzleRayPolicy.h"
#include "runtime/ReticleRenderer.h"
#include "runtime/RenderPassLifetimeTrace.h"

namespace rock_emitters
{
    namespace
    {

        using muzzle_ray_policy::MuzzleRay;
        using muzzle_ray_policy::Vec3;

        constexpr float kLaserMaximumDistanceGame = 4096.0f;
        constexpr float kHitCrossHalfExtentGame = 0.45f;
        constexpr float kNormalLineLengthGame = 2.0f;
        constexpr std::uint32_t kOverlayLeaseFrames = 2;
        constexpr std::uint32_t kDiagnosticGripQueryFailed = 1u << 0;
        constexpr std::uint32_t kDiagnosticGripInvalid = 1u << 1;
        constexpr std::uint32_t kDiagnosticMuzzleUnavailable = 1u << 2;
        constexpr std::uint32_t kDiagnosticWeaponMismatch = 1u << 3;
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
            const rock::api::weapon::GripFlag flag) noexcept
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
            const rock::api::Point3& point) noexcept
        {
            return { point.x, point.y, point.z };
        }

        template <std::size_t N>
        void appendLine(
            std::array<rpsui::api::world_draw::Line, N>& lines,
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
            line.start[0] = start.x;
            line.start[1] = start.y;
            line.start[2] = start.z;
            line.end[0] = end.x;
            line.end[1] = end.y;
            line.end[2] = end.z;
            std::copy(
                color.begin(),
                color.end(),
                std::begin(line.color));
        }
    }

    LaserRuntime& LaserRuntime::get()
    {
        static auto* runtime = new LaserRuntime();
        return *runtime;
    }

    void LaserRuntime::start()
    {
        (void)ReticleRenderer::start();
        // PostLoad/PostPostLoad retry discovery after every DLL is loaded.
        // An F4SE task is not necessarily ROCK's animation owner thread.
        connectOnce();
        if (_configStarted) {
            return;
        }

        _configThread = std::jthread(
            [this](const std::stop_token stopToken) {
                _config.initialize();
                while (!stopToken.stop_requested()) {
                    _config.poll();
                    std::this_thread::sleep_for(250ms);
                }
            });
        _configStarted = true;
    }

    void LaserRuntime::requestSessionReset() noexcept
    {
        ReticleRenderer::clear();
        _sessionResetRequested.store(true, std::memory_order_release);
    }

    void LaserRuntime::connectOnce()
    {
        if (_rock.callbackToken() != 0) {
            return;
        }

        const auto module = GetModuleHandleA("ROCK.dll");
        const auto query = module ?
            reinterpret_cast<rock::api::QueryInterfaceV1>(
                GetProcAddress(module, rock::api::kQueryExportName)) :
            nullptr;
        const auto status = query ?
            _rock.connect(query, &LaserRuntime::onRockFrame, this) :
            rock::api::Status::NotReady;
        const int result = static_cast<int>(status);
        if (status != rock::api::Status::Ok) {
            if (_lastConnectResult != result) {
                logger::warn(
                    "ROCK modular muzzle-ray startup unavailable: result={}, "
                    "retainedOwner={}. Retrying at the next F4SE lifecycle message.",
                    result, _rock.owner());
            }
            _lastConnectResult = result;
            return;
        }
        _lastConnectResult = result;
        logger::info(
            "Connected to ROCK: owner={}, callback={}, input={}; the native "
            "surface dot, shadowed hit light, and optional debug "
            "visualizer share one exact-origin muzzle ray per enabled "
            "frame; each equipped weapon's sight aims along its own ray.",
            _rock.owner(),
            _rock.callbackToken(),
            _rock.input() != nullptr);
    }

    void ROCK_CALL LaserRuntime::onRockFrame(
        const rock::api::core::Snapshot* snapshot,
        void* userData) noexcept
    {
        if (!snapshot || !userData) {
            return;
        }
        auto* runtime = static_cast<LaserRuntime*>(userData);
        try {
            runtime->processFrame(*snapshot);
        } catch (const std::exception& error) {
            runtime->resetAccessories();runtime->hideHitEffects();
            logger::error(
                "Muzzle-ray frame failed: {}.",
                error.what());
        } catch (...) {
            runtime->resetAccessories();runtime->hideHitEffects();
            logger::error(
                "Muzzle-ray frame failed with an unknown exception.");
        }
    }

    void LaserRuntime::resetWeaponState(WeaponSlot& weapon) noexcept
    {
        weapon.sessionKey = 0;
        weapon.formId = 0;
        weapon.weaponDiagnosticMask = 0;
        weapon.lastRaycastResult = -1;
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
        _debugDraw.clear();
        _overlayPublished = false;
    }

    void LaserRuntime::resetAccessories() noexcept
    {
        if (_triggerClaimed && _rock.input()) (void)_rock.input()->clearSupportTrigger(_rock.owner());
        _triggerClaimed=false;_triggerHand=rock::api::Hand::None;
        _weaponEmitters.reset();_weaponLight.reset();_emitterMode=weapon_emitter::Mode::Off;
        _accessoryForm=0;_accessoryTransition=0;
    }

    bool LaserRuntime::updateAccessories(const rock::api::core::Snapshot& snapshot, const std::uint64_t sessionKey,
        const rock::api::weapon::WeaponState& equipped,
        const rock::api::weapon::Grip& grip, const EmitterSettings& settings)
    {
        using namespace rock::api;
        using weapon_emitter::Mode;
        if (!settings.weaponEmitterControl) {
            resetAccessories();return settings.laserEnabled;
        }
        const auto* input=_rock.input();
        if (!input) {
            resetAccessories();
            if (!_inputUnavailableLogged) {logger::warn("Automatic weapon emitters unavailable: ROCK Input is required; native attachments retained.");_inputUnavailableLogged=true;}
            return false;
        }
        if (_accessoryForm!=equipped.weaponFormId || _accessoryTransition!=equipped.transitionSequence) {
            resetAccessories();_accessoryForm=equipped.weaponFormId;_accessoryTransition=equipped.transitionSequence;
        }
        std::array<weapon::Emitter,weapon::kMaxEmitters> emitters{};std::uint32_t copied{};
        const auto emitterStatus=_rock.weapon()->copyEmitters(_rock.owner(),0u,emitters.data(),static_cast<std::uint32_t>(emitters.size()),&copied);
        if (emitterStatus!=Status::Ok) copied=0;
        auto caps=_weaponEmitters.update(sessionKey,{emitters.data(),(std::min)(std::size_t(copied),emitters.size())});
        caps.laser=caps.laser && settings.laserEnabled;
        caps.flashlight=caps.flashlight && settings.flashlightEnabled;
        if ((_emitterMode==Mode::Laser && !caps.laser) || (_emitterMode==Mode::Flashlight && !caps.flashlight))_emitterMode=Mode::Off;
        // The weapon's support grip hand owns the accessory trigger, unless the
        // grip goes through another mod's part target (a part that mod lets the
        // hand hold, such as a scope it detaches): that mod owns the trigger then.
        const auto hand=equipped.supportHand;
        const bool supporting=hand!=Hand::None;
        weaponparts::GripState partGrip{};
        const bool partOwnedElsewhere=supporting && _rock.parts() &&
            _rock.parts()->getGripState(_rock.owner(),hand,&partGrip)==Status::Ok && partGrip.active &&
            partGrip.targetOwner!=0 && partGrip.targetOwner!=_rock.owner();
        if (partOwnedElsewhere!=_triggerYielded) {
            logger::info("Weapon emitter trigger {} part owner={:#x} part={:08X}",partOwnedElsewhere?"yielded to":"back from",
                partGrip.targetOwner,partGrip.omodFormId);
            _triggerYielded=partOwnedElsewhere;
        }
        if (supporting && !partOwnedElsewhere && (caps.laser || caps.flashlight)) {
            input::SupportTriggerRequest request;
            request.weaponSlot=0u;
            request.weaponFormId=equipped.weaponFormId;request.hand=hand;
            auto status=_rock.weapon()->getInteractionKey(_rock.owner(),0u,&request.weaponGenerationKey);
            if(status==Status::Ok)status=input->getSample(_rock.owner(),&request.sample);
            if(status==Status::Ok)status=input->setSupportTrigger(_rock.owner(),&request);
            input::SupportTriggerState state;
            if(status==Status::Ok)status=input->getSupportTrigger(_rock.owner(),&state);
            const bool acquired=status==Status::Ok && state.active && state.owner==_rock.owner() && state.hand==hand;
            if(acquired) {
                if(_triggerClaimed && _triggerHand==hand && state.pressSequence!=_triggerSequence) {
                    _emitterMode=weapon_emitter::next(_emitterMode,caps);
                    logger::info("Weapon emitter mode={} form={:08X} supportHand={} laserPresent={} flashlightPresent={} press={}",
                        _emitterMode==Mode::Off?"off":_emitterMode==Mode::Laser?"laser":"flashlight",equipped.weaponFormId,
                        hand==Hand::Left?"left":"right",caps.laser,caps.flashlight,state.pressSequence);
                }
                _triggerSequence=state.pressSequence;_triggerHand=hand;_triggerClaimed=true;
            } else {
                if(_triggerClaimed)(void)input->clearSupportTrigger(_rock.owner());
                _triggerClaimed=false;
            }
            if(_triggerResult!=static_cast<int>(status)) {
                logger::info("Weapon emitter trigger claim result={} support={} frame={}",static_cast<int>(status),hand==Hand::Left?"left":"right",snapshot.sample.frameIndex);
                _triggerResult=static_cast<int>(status);
            }
        } else if(_triggerClaimed) {
            (void)input->clearSupportTrigger(_rock.owner());_triggerClaimed=false;_triggerHand=Hand::None;
        }
        // An off flashlight leaves no light behind: a registered shadow light keeps
        // its shadow pass wherever it was left even at zero dimmer, so off
        // unregisters it and the next press registers a new one.
        if(_emitterMode==Mode::Flashlight) {
            RE::NiTransform world;
            if(!_weaponEmitters.flashlightWorld(grip,world) || !_weaponLight.showFlashlight(world,settings.flashlightIntensity))_weaponLight.hide();
        } else _weaponLight.reset();
        return _emitterMode==Mode::Laser && caps.laser;
    }

    void LaserRuntime::processFrame(
        const rock::api::core::Snapshot& snapshot)
    {
        auto reticleFrame = ReticleRenderer::beginFrame();
        ReticleRenderer::report();
        const auto ownerToken = _rock.owner();
        if (ownerToken == 0) {
            return;
        }

        if (_sessionResetRequested.exchange(
                false,
                std::memory_order_acq_rel)) {
            clearOverlay();
            resetHitEffects();
            resetAccessories();
            _worldGeneration = 0;
            for (auto& weapon : _slots) resetWeaponState(weapon);
        }

        if (_worldGeneration != snapshot.sample.worldGeneration) {
            ReticleRenderer::clear();
            clearOverlay();
            resetHitEffects();
            resetAccessories();
            for (auto& weapon : _slots) resetWeaponState(weapon);
            _worldGeneration = snapshot.sample.worldGeneration;
        }

        const auto settings = _config.snapshot();
        render_pass_trace::setEnabled(settings.renderPassTrace);
        render_pass_trace::report();
        ReticleRenderer::setStereoDiagnostics(settings.stereoDiagnostics);
        const bool laserEnabled = settings.laserEnabled &&
            (settings.dotEnabled || settings.hitLightEnabled || settings.debugVisualizer);
        if (!settings.enabled ||
            (!laserEnabled && !settings.correctedReticles && !settings.weaponEmitterControl) ||
            snapshot.providerReady == 0 ||
            snapshot.menuBlocking != 0 ||
            snapshot.configBlocking != 0) {
            clearOverlay();
            hideHitEffects();
            if ((snapshot.menuBlocking || snapshot.configBlocking) && settings.enabled) {
                // A menu keeps the weapon's mode; a weapon changed meanwhile
                // resets it at the next accessory update.
                if(_triggerClaimed && _rock.input()) (void)_rock.input()->clearSupportTrigger(_rock.owner());
                _triggerClaimed=false;_triggerHand=rock::api::Hand::None;
                _weaponEmitters.reset();_weaponLight.reset();
            } else resetAccessories();
            ReticleRenderer::clear();
            for (auto& weapon : _slots) resetWeaponState(weapon);
            return;
        }

        ReticleAims aims{};
        DebugLines lines{};
        std::uint32_t lineCount = 0;
        for (std::size_t index = 0; index < _slots.size(); ++index) {
            processSlot(snapshot, settings, _slots[index], aims[index], lines, lineCount);
        }

        const auto* ui=RE::UI::GetSingleton();
        if (settings.correctedReticles && ui && !ui->GetMenuOpen(RE::BSFixedString{"ScopeMenu"})) {
            ReticleRenderer::publish(reticleFrame, aims,
                settings.reticleVisibilityAssist, settings.reticleBrightness, settings.stereoDiagnostics);
        }

        if (!settings.debugVisualizer || lineCount == 0) {
            clearOverlay();
            return;
        }
        rpsui::api::world_draw::Publication publication{};
        publication.lineCount = lineCount;
        publication.lines = lines.data();
        publication.leaseFrames = kOverlayLeaseFrames;
        if (!_debugDraw.submit(publication)) {
            clearOverlay();
            return;
        }
        _overlayPublished = true;
    }

    void LaserRuntime::processSlot(const rock::api::core::Snapshot& snapshot, const EmitterSettings& settings,
        WeaponSlot& weapon, ReticleAim& aim, DebugLines& lines, std::uint32_t& lineCount)
    {
        const auto ownerToken = _rock.owner();
        // Lasers, flashlights and their trigger belong to slot 0.
        const bool accessories = weapon.slot == 0;
        const auto releaseAccessories = [&]() noexcept {
            if (accessories) {
                hideHitEffects();
                resetAccessories();
            }
        };
        rock::api::weapon::WeaponState equipped{};
        const bool identityAvailable =
            _rock.weapon()->getWeaponState(ownerToken, weapon.slot, &equipped) ==
                rock::api::Status::Ok &&
            equipped.sample.frameIndex == snapshot.sample.frameIndex &&
            equipped.sample.worldGeneration == snapshot.sample.worldGeneration &&
            equipped.sample.skeletonGeneration == snapshot.sample.skeletonGeneration &&
            equipped.sample.providerGeneration == snapshot.sample.providerGeneration;
        constexpr auto requiredFlags =
            static_cast<std::uint32_t>(rock::api::weapon::WeaponStateFlag::Valid) |
            static_cast<std::uint32_t>(rock::api::weapon::WeaponStateFlag::WeaponDrawn) |
            static_cast<std::uint32_t>(rock::api::weapon::WeaponStateFlag::WeaponPresent);
        if (!identityAvailable || equipped.weaponFormId == 0 ||
            (equipped.flags & requiredFlags) != requiredFlags) {
            releaseAccessories();
            resetWeaponState(weapon);
            return;
        }

        if (weapon.sessionKey == 0 || weapon.formId != equipped.weaponFormId) {
            if (accessories) hideHitEffects();
            resetWeaponState(weapon);
            weapon.sessionKey = ++_lastWeaponSession;
            weapon.formId = equipped.weaponFormId;
            if (weapon.slot == 0) crash_capture::weaponChanged(weapon.sessionKey);
            logger::info(
                "Weapon slot {} session {} form {:08X}: laser enabled={}, dot={}, hit light={}, "
                "debug visualizer={}.",
                weapon.slot,
                weapon.sessionKey,
                weapon.formId,
                settings.laserEnabled,
                settings.dotEnabled,
                settings.hitLightEnabled,
                settings.debugVisualizer);
        }
        aim.generation = weapon.sessionKey;

        /*
         * A missing impact effect can fail at independent provider, raycast,
         * policy, mesh-scene, light-scene, or renderer-registration gates.
         * Record each reached stage once per weapon generation so one runtime
         * session identifies the broken gate without per-frame log traffic.
         */
        const auto logDiagnosticOnce =
            [&weapon](const std::uint32_t stage) noexcept {
                if ((weapon.weaponDiagnosticMask & stage) != 0) {
                    return false;
                }
                weapon.weaponDiagnosticMask |= stage;
                return true;
            };

        rock::api::weapon::Grip weaponState{};
        const auto gripStatus =
            _rock.weapon()->getGrip(
                ownerToken,
                weapon.slot,
                &weaponState);
        if (gripStatus != rock::api::Status::Ok) {
            if (logDiagnosticOnce(kDiagnosticGripQueryFailed)) {
                logger::warn(
                    "Laser trace slot={} stage=grip-query-failed result={} "
                    "session={}.",
                    weapon.slot,
                    static_cast<int>(gripStatus),
                    weapon.sessionKey);
            }
            releaseAccessories();
            return;
        }
        if (!hasGripStateFlag(
                weaponState.flags,
                rock::api::weapon::GripFlag::Valid)) {
            if (logDiagnosticOnce(kDiagnosticGripInvalid)) {
                logger::warn(
                    "Laser trace slot={} stage=grip-invalid flags=0x{:08X} "
                    "session={}.",
                    weapon.slot,
                    weaponState.flags,
                    weapon.sessionKey);
            }
            releaseAccessories();
            return;
        }
        if (!hasGripStateFlag(
                weaponState.flags,
                rock::api::weapon::GripFlag::MuzzleWorldValid)) {
            if (logDiagnosticOnce(
                    kDiagnosticMuzzleUnavailable)) {
                logger::warn(
                    "Laser trace slot={} stage=muzzle-unavailable "
                    "flags=0x{:08X} session={} "
                    "origin=({:.3f},{:.3f},"
                    "{:.3f}) direction=({:.6f},{:.6f},{:.6f}).",
                    weapon.slot,
                    weaponState.flags,
                    weapon.sessionKey,
                    weaponState.muzzleOriginGame.x,
                    weaponState.muzzleOriginGame.y,
                    weaponState.muzzleOriginGame.z,
                    weaponState.muzzleDirectionGame.x,
                    weaponState.muzzleDirectionGame.y,
                    weaponState.muzzleDirectionGame.z);
            }
            releaseAccessories();
            return;
        }
        if (weaponState.weaponFormId != equipped.weaponFormId) {
            if (logDiagnosticOnce(kDiagnosticWeaponMismatch)) {
                logger::warn(
                    "Laser trace slot={} stage=weapon-mismatch "
                    "gripForm={:08X} stateForm={:08X}.",
                    weapon.slot,
                    weaponState.weaponFormId,
                    equipped.weaponFormId);
            }
            releaseAccessories();
            return;
        }

        const bool laserActive=accessories && updateAccessories(snapshot,weapon.sessionKey,equipped,weaponState,settings);

        MuzzleRay ray{};
        if (!muzzle_ray_policy::buildMuzzleRay(
                toVector(weaponState.muzzleOriginGame),
                toVector(weaponState.muzzleDirectionGame),
                kLaserMaximumDistanceGame,
                ray)) {
            if (logDiagnosticOnce(kDiagnosticRayInvalid)) {
                logger::warn(
                    "Laser trace slot={} stage=ray-invalid "
                    "origin=({:.3f},{:.3f},{:.3f}) "
                    "direction=({:.6f},{:.6f},{:.6f}).",
                    weapon.slot,
                    weaponState.muzzleOriginGame.x,
                    weaponState.muzzleOriginGame.y,
                    weaponState.muzzleOriginGame.z,
                    weaponState.muzzleDirectionGame.x,
                    weaponState.muzzleDirectionGame.y,
                    weaponState.muzzleDirectionGame.z);
            }
            if (accessories) hideHitEffects();
            return;
        }

        rock::api::collision::WorldRaycastRequest request{};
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
        request.worldGeneration = snapshot.sample.worldGeneration;
        request.skeletonGeneration = snapshot.sample.skeletonGeneration;
        request.providerGeneration = snapshot.sample.providerGeneration;

        rock::api::collision::WorldRaycastResult raycast{};
        const auto raycastResult = _rock.collision()->queryWorldRaycast(
            ownerToken,
            &request,
            &raycast);
        const int raycastResultValue =
            static_cast<int>(raycastResult);
        if (raycastResult != rock::api::Status::Ok) {
            if (accessories) hideHitEffects();
            if (weapon.lastRaycastResult != raycastResultValue) {
                logger::warn(
                    "World raycast unavailable slot={} (result {}).",
                    weapon.slot,
                    raycastResultValue);
                weapon.lastRaycastResult = raycastResultValue;
            }
            return;
        }
        weapon.lastRaycastResult =
            static_cast<int>(rock::api::Status::Ok);

        const auto hitPoint = toVector(raycast.hitPointGame);
        aim.aimed = true;
        aim.target = { raycast.hit != 0 ? hitPoint : ray.direction, raycast.hit != 0 };
        aim.boreDirection = ray.direction;

        const auto normalFlag =
            static_cast<std::uint32_t>(
                rock::api::collision::WorldRaycastResultFlag::NormalValid);
        const bool normalValid =
            (raycast.flags & normalFlag) != 0;
        const bool hitEffectEnabled =
            laserActive && (settings.dotEnabled || settings.hitLightEnabled);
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
                        "Laser trace slot={} stage=hit-pose-invalid "
                        "hitDistance={:.3f} hit=({:.3f},{:.3f},"
                        "{:.3f}) normalValid={} normal=({:.6f},"
                        "{:.6f},{:.6f}).",
                        weapon.slot,
                        raycast.hitDistanceGame,
                        raycast.hitPointGame.x,
                        raycast.hitPointGame.y,
                        raycast.hitPointGame.z,
                        normalValid,
                        raycast.hitNormalGame.x,
                        raycast.hitNormalGame.y,
                        raycast.hitNormalGame.z);
                }
                if (accessories) hideHitEffects();
            } else {
                const auto now=GetTickCount64();
                if(settings.stereoDiagnostics && now-_lastSurfaceDiagnostic>=2000) {
                    _lastSurfaceDiagnostic=now;
                    logger::info("Laser surface slot={} session={} hitDistance={:.4f} hit=({:.4f},{:.4f},{:.4f}) normalValid={} normal=({:.6f},{:.6f},{:.6f}) marker=({:.4f},{:.4f},{:.4f}) renderRadius={:.4f} planeOffset={:.4f} spillOffset={:.4f}",
                        weapon.slot,weapon.sessionKey,raycast.hitDistanceGame,hitPoint.x,hitPoint.y,hitPoint.z,normalValid,
                        hitPose.normal.x,hitPose.normal.y,hitPose.normal.z,hitPose.centerGame.x,hitPose.centerGame.y,hitPose.centerGame.z,
                        hitPose.renderRadiusGame,settings.dotSurfaceOffsetGame,settings.hitLightSurfaceOffsetGame);
                }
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
                            effectiveEmissionScale,
                            settings.laserColor)) {
                        if (logDiagnosticOnce(
                                kDiagnosticDotSceneRejected)) {
                            logger::warn(
                                "Laser trace slot={} "
                                "stage=dot-scene-rejected "
                                "center=({:.3f},{:.3f},{:.3f}) "
                                "configuredRadius={:.3f} "
                                "renderRadius={:.3f} "
                                "farEmission={:.3f} "
                                "nearEmission={:.3f} "
                                "effectiveEmission={:.3f}.",
                                weapon.slot,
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
                            "Laser trace slot={} stage=dot-visible "
                            "hitDistance={:.3f} "
                            "hit=({:.3f},{:.3f},{:.3f}) "
                            "normalValid={} "
                            "configuredRadius={:.3f} "
                            "renderRadius={:.3f} "
                            "farEmission={:.3f} "
                            "nearEmission={:.3f} "
                            "effectiveEmission={:.3f}.",
                            weapon.slot,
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
                                   .hitLightSurfaceOffsetGame,
                               settings.hitLightRadiusGame,
                               settings.laserColor)) {
                    if (logDiagnosticOnce(
                            kDiagnosticHitLightSceneRejected)) {
                        logger::warn(
                            "Laser trace slot={} "
                            "stage=hit-light-scene-rejected "
                            "center=({:.3f},{:.3f},{:.3f}) "
                            "intensity={:.3f} surfaceOffset={:.3f}.",
                            weapon.slot,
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
                        "Laser trace slot={} stage=hit-light-visible "
                        "hitDistance={:.3f} intensity={:.3f} "
                        "surfaceOffset={:.3f} radius={:.3f} color={}.",
                        weapon.slot,
                        raycast.hitDistanceGame,
                        settings.hitLightIntensity,
                        settings.hitLightSurfaceOffsetGame,
                        settings.hitLightRadiusGame,
                        laser_appearance::name(settings.laserColor));
                }
            }
        } else {
            if (hitEffectEnabled &&
                logDiagnosticOnce(kDiagnosticRaycastMiss)) {
                logger::info(
                    "Laser trace slot={} stage=raycast-miss "
                    "origin=({:.3f},{:.3f},{:.3f}) "
                    "direction=({:.6f},{:.6f},{:.6f}) "
                    "endpoint=({:.3f},{:.3f},{:.3f}).",
                    weapon.slot,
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
            if (accessories) hideHitEffects();
        }

        if (!laserActive || !settings.debugVisualizer) {
            return;
        }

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
    }
}
