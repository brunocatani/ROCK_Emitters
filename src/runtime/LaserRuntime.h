#pragma once

#include "runtime/RockConnection.h"
#include "runtime/EmitterConfig.h"
#include "runtime/LaserDotScene.h"
#include "runtime/LaserHitLightScene.h"
#include "runtime/WeaponEmitterScene.h"

#include <atomic>
#include <cstdint>
#include <thread>

namespace rock_emitters
{
    class LaserRuntime
    {
    public:
        static LaserRuntime& get();

        void start();
        void preloadAssets() noexcept { _weaponLight.preloadFlashlightTexture(); }
        void requestSessionReset() noexcept;

    private:
        LaserRuntime() = default;
        ~LaserRuntime() = default;
        LaserRuntime(const LaserRuntime&) = delete;
        LaserRuntime& operator=(const LaserRuntime&) = delete;

        static void ROCK_CALL onRockFrame(
            const rock::api::core::SnapshotV1* snapshot,
            void* userData) noexcept;

        void connectOnce();
        void processFrame(
            const rock::api::core::SnapshotV1& snapshot);
        void resetWeaponState() noexcept;
        void hideHitEffects() noexcept;
        void resetHitEffects() noexcept;
        void clearOverlay() noexcept;
        void resetAccessories() noexcept;
        bool updateAccessories(const rock::api::core::SnapshotV1&,
            const rock::api::weapon::EquippedWeaponStateV1&,
            const rock::api::weapon::EquippedWeaponGripStateV1&, const EmitterSettings&);

        RockConnection _rock;
        EmitterConfig _config{};
        LaserDotScene _laserDot{};
        LaserHitLightScene _hitLight{};
        LaserHitLightScene _weaponLight{};
        WeaponEmitterScene _weaponEmitters{};
        weapon_emitter::Mode _emitterMode{weapon_emitter::Mode::Off};
        std::uint32_t _accessoryForm{};
        std::uint64_t _accessoryTransition{}, _triggerSequence{};
        rock::api::Hand _triggerHand{rock::api::Hand::None};
        bool _triggerClaimed{}, _inputUnavailableLogged{};
        int _triggerResult{-1};
        bool _configStarted{ false };
        std::atomic_bool _sessionResetRequested{ false };
        std::jthread _configThread{};
        int _lastConnectResult{ -1 };

        std::uint64_t _worldGeneration{ 0 };
        std::uint64_t _weaponGenerationKey{ 0 };
        std::uint32_t _weaponDiagnosticMask{ 0 };
        bool _overlayPublished{ false };
        std::uint64_t _lastSurfaceDiagnostic{};
        int _lastRaycastResult{ -1 };
        int _lastOverlayResult{ -1 };
    };
}
