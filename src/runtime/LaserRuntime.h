#pragma once

#include "runtime/RockConnection.h"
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

        void connectOnce();
        void processFrame(
            const rock::api::core::SnapshotV1& snapshot);
        void resetWeaponState() noexcept;
        void hideHitEffects() noexcept;
        void resetHitEffects() noexcept;
        void clearOverlay() noexcept;

        RockConnection _rock;
        EmitterConfig _config{};
        LaserDotScene _laserDot{};
        LaserHitLightScene _hitLight{};
        bool _configStarted{ false };
        std::atomic_bool _sessionResetRequested{ false };
        std::jthread _configThread{};
        int _lastConnectResult{ -1 };

        std::uint64_t _worldGeneration{ 0 };
        std::uint64_t _weaponGenerationKey{ 0 };
        std::uint32_t _weaponDiagnosticMask{ 0 };
        bool _overlayPublished{ false };
        int _lastRaycastResult{ -1 };
        int _lastOverlayResult{ -1 };
    };
}
