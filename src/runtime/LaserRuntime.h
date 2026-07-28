#pragma once

#include "ROCKProviderApi.h"
#include "runtime/LaserPolicy.h"

#include <array>
#include <atomic>
#include <cstddef>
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
        void shutdown();

    private:
        static constexpr std::size_t kMaxLaserModules =
            rock::provider::
                ROCK_PROVIDER_MAX_WORLD_RAYCASTS_PER_OWNER_PER_FRAME_V1;

        struct ModuleState
        {
            bool occupied{ false };
            bool enabled{ false };
            bool explicitlyToggled{ false };
            laser_policy::ModuleKey key{};
        };

        struct HandState
        {
            laser_policy::TriggerLatch trigger{};
            bool suppressionActive{ false };
        };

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
        void clearTransientResources(
            const rock::provider::RockProviderFrameSnapshot& snapshot);

        [[nodiscard]] std::size_t findOrCreateModuleState(
            const laser_policy::ModuleKey& key,
            bool seedEnabled);

        std::atomic_bool _discoveryStarted{ false };
        std::atomic_bool _sessionResetRequested{ false };
        std::atomic_uint64_t _ownerToken{ 0 };
        std::atomic_uint64_t _callbackToken{ 0 };
        std::jthread _discoveryThread{};

        std::uint64_t _weaponGenerationKey{ 0 };
        std::uint64_t _targetsWeaponGenerationKey{ 0 };
        std::uint64_t _nextTargetRetryFrame{ 0 };
        std::array<ModuleState, kMaxLaserModules> _moduleStates{};
        std::array<HandState, 2> _hands{};
        bool _overlayPublished{ false };
        int _lastTargetInstallResult{ -1 };
        int _lastRaycastResult{ -1 };
        int _lastOverlayResult{ -1 };
    };
}
