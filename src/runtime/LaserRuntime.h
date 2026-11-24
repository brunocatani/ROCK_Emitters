#pragma once

#include "runtime/RockConnection.h"
#include "runtime/DebugDrawClient.h"
#include "runtime/EmitterConfig.h"
#include "runtime/LaserDotScene.h"
#include "runtime/LaserHitLightScene.h"
#include "runtime/ReticleRenderer.h"
#include "runtime/WeaponEmitterScene.h"

#include <array>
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
        // The settings, for Mods Config's live preview (main thread).
        [[nodiscard]] EmitterConfig& config() noexcept { return _config; }

    private:
        using DebugLines = std::array<rpsui::api::world_draw::Line, 5>;

        // Every equipped weapon (ROCK weapon slot) has its own muzzle ray for
        // its sight's aim. Lasers, flashlights and their trigger serve slot 0:
        // a weapon left alone in slot 1 is promoted into slot 0.
        struct WeaponSlot
        {
            std::uint32_t slot{};
            // One session spans the time a form stays drawn in this slot. Sights,
            // lasers and flashlights need the weapon, not its colliders, so nothing
            // here keys on ROCK's collider generation: it is 0 for the first second
            // and its later change would drop a sight already qualified. A model
            // swapped within a session is caught by the reticle's own resource
            // comparison and the emitter scene's rescans.
            std::uint64_t sessionKey{};
            std::uint32_t formId{};
            std::uint32_t weaponDiagnosticMask{};
            int lastRaycastResult{ -1 };
        };

        LaserRuntime() = default;
        ~LaserRuntime() = default;
        LaserRuntime(const LaserRuntime&) = delete;
        LaserRuntime& operator=(const LaserRuntime&) = delete;

        static void ROCK_CALL onRockFrame(
            const rock::api::core::Snapshot* snapshot,
            void* userData) noexcept;

        void connectOnce();
        void processFrame(
            const rock::api::core::Snapshot& snapshot);
        // Fills aim and appends debug lines when the slot's muzzle ray resolves.
        void processSlot(const rock::api::core::Snapshot& snapshot, const EmitterSettings& settings,
            WeaponSlot& weapon, ReticleAim& aim, DebugLines& lines, std::uint32_t& lineCount);
        void resetWeaponState(WeaponSlot&) noexcept;
        void hideHitEffects() noexcept;
        void resetHitEffects() noexcept;
        void clearOverlay() noexcept;
        void resetAccessories() noexcept;
        bool updateAccessories(const rock::api::core::Snapshot&, std::uint64_t sessionKey,
            const rock::api::weapon::WeaponState&,
            const rock::api::weapon::Grip&, const EmitterSettings&);

        RockConnection _rock;
        DebugDrawClient _debugDraw;
        EmitterConfig _config{};
        std::array<WeaponSlot, rock::api::kMaxWeaponSlots> _slots{ WeaponSlot{ 0 }, WeaponSlot{ 1 } };
        std::uint64_t _lastWeaponSession{};
        LaserDotScene _laserDot{};
        LaserHitLightScene _hitLight{};
        LaserHitLightScene _weaponLight{};
        WeaponEmitterScene _weaponEmitters{};
        weapon_emitter::Mode _emitterMode{weapon_emitter::Mode::Off};
        std::uint32_t _accessoryForm{};
        std::uint64_t _accessoryTransition{}, _triggerSequence{};
        rock::api::Hand _triggerHand{rock::api::Hand::None};
        bool _triggerClaimed{}, _inputUnavailableLogged{};
        // The support grip goes through another mod's part target; its trigger is that mod's.
        bool _triggerYielded{};
        int _triggerResult{-1};
        bool _configStarted{ false };
        std::atomic_bool _sessionResetRequested{ false };
        std::jthread _configThread{};
        int _lastConnectResult{ -1 };

        std::uint64_t _worldGeneration{ 0 };
        bool _overlayPublished{ false };
        std::uint64_t _lastSurfaceDiagnostic{};
    };
}
