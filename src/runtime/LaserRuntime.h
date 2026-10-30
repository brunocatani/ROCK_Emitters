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
        void preloadAssets() noexcept { for (auto& slot : _slots) slot.weaponLight.preloadFlashlightTexture(); }
        void requestSessionReset() noexcept;

    private:
        static constexpr std::size_t kMaxDebugLinesPerSlot = 5;
        using DebugLines = std::array<rpsui::sdk::WorldLineV1, kMaxDebugLinesPerSlot * rock::api::kMaxWeaponSlots>;

        // Every equipped weapon (ROCK weapon slot) has its own muzzle ray,
        // surface dot, hit light, flashlight and emitter scene.
        struct WeaponSlot
        {
            explicit WeaponSlot(std::uint32_t index) noexcept : slot(index), weaponEmitters(index) {}
            std::uint32_t slot{};
            LaserDotScene laserDot{};
            LaserHitLightScene hitLight{};
            LaserHitLightScene weaponLight{};
            WeaponEmitterScene weaponEmitters;
            weapon_emitter::Mode emitterMode{ weapon_emitter::Mode::Off };
            std::uint32_t accessoryForm{};
            std::uint64_t accessoryTransition{};
            std::uint64_t weaponGenerationKey{};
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
        void hideHitEffects(WeaponSlot&) noexcept;
        void hideAllHitEffects() noexcept;
        void resetHitEffects() noexcept;
        void clearOverlay() noexcept;
        void releaseTrigger() noexcept;
        void resetAccessories(WeaponSlot&) noexcept;
        void resetAllAccessories() noexcept;
        bool updateAccessories(const rock::api::core::Snapshot&, WeaponSlot&,
            const rock::api::weapon::WeaponState&,
            const rock::api::weapon::Grip&, const EmitterSettings&);
        // The emitter mode last chosen for a weapon form this session, so a
        // weapon keeps it when it moves between slots or is equipped again.
        // Dual-wielded weapons have no free hand to cycle it.
        [[nodiscard]] weapon_emitter::Mode rememberedMode(std::uint32_t form) const noexcept;
        void rememberMode(std::uint32_t form, weapon_emitter::Mode mode) noexcept;

        RockConnection _rock;
        DebugDrawClient _debugDraw;
        EmitterConfig _config{};
        std::array<WeaponSlot, rock::api::kMaxWeaponSlots> _slots{ WeaponSlot{ 0 }, WeaponSlot{ 1 } };
        struct ModeMemory { std::uint32_t form{}; weapon_emitter::Mode mode{ weapon_emitter::Mode::Off }; };
        std::array<ModeMemory, 16> _modeMemory{};
        std::size_t _modeMemoryNext{};
        // ROCK leases the support trigger for slot 0 only; a weapon left
        // alone in slot 1 is promoted into slot 0 when the first leaves.
        std::uint64_t _triggerSequence{};
        rock::api::Hand _triggerHand{ rock::api::Hand::None };
        bool _triggerClaimed{}, _inputUnavailableLogged{};
        int _triggerResult{ -1 };
        bool _configStarted{ false };
        std::atomic_bool _sessionResetRequested{ false };
        std::jthread _configThread{};
        int _lastConnectResult{ -1 };

        std::uint64_t _worldGeneration{ 0 };
        bool _overlayPublished{ false };
        std::uint64_t _lastSurfaceDiagnostic{};
    };
}
