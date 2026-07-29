#pragma once

#include "ROCKProviderApi.h"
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

        static void ROCK_PROVIDER_CALL onRockFrame(
            const rock::provider::RockProviderFrameSnapshot* snapshot,
            void* userData) noexcept;

        [[nodiscard]] bool connectOnce(bool logFailure);
        void processFrame(
            const rock::provider::RockProviderFrameSnapshot& snapshot);
        void resetWeaponState() noexcept;
        void hideHitEffects() noexcept;
        void resetHitEffects() noexcept;
        void clearOverlay() noexcept;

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
