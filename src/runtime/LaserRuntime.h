#pragma once

#include <ROCK/Client.h>
#include <ROCK/Weapon.h>
#include <ROCK/Collision.h>
#include <ROCK/Diagnostics.h>
#include "runtime/EmitterConfig.h"
#include "runtime/LaserDotScene.h"
#include "runtime/LaserHitLightScene.h"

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
        void requestSessionReset() noexcept;

    private:
        LaserRuntime() = default;
        ~LaserRuntime() = default;
        LaserRuntime(const LaserRuntime&) = delete;
        LaserRuntime& operator=(const LaserRuntime&) = delete;

        static void ROCK_CALL onRockFrame(
            const rock::api::core::SnapshotV1* snapshot,
            void* userData) noexcept;

        [[nodiscard]] bool connectOnce(bool logFailure);
        void processFrame(
            const rock::api::core::SnapshotV1& snapshot);
        void resetWeaponState() noexcept;
        void hideHitEffects() noexcept;
        void resetHitEffects() noexcept;
        void clearOverlay() noexcept;

        rock::api::Client _client;
        const rock::api::core::ApiV1* _core{};
        const rock::api::weapon::ApiV1* _weapon{};
        const rock::api::collision::ApiV1* _collision{};
        const rock::api::diagnostics::ApiV1* _diagnostics{};
        std::atomic_bool _connectPending{false};
        EmitterConfig _config{};
        LaserDotScene _laserDot{};
        LaserHitLightScene _hitLight{};
        std::atomic_bool _discoveryStarted{ false };
        std::atomic_bool _sessionResetRequested{ false };
        std::atomic_uint64_t _ownerToken{ 0 };
        std::atomic_uint64_t _callbackToken{ 0 };
        std::jthread _discoveryThread{};

        std::uint64_t _worldGeneration{ 0 };
        std::uint64_t _weaponGenerationKey{ 0 };
        std::uint32_t _weaponDiagnosticMask{ 0 };
        bool _overlayPublished{ false };
        int _lastRaycastResult{ -1 };
        int _lastOverlayResult{ -1 };
    };
}
