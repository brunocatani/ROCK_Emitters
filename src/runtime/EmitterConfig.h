#pragma once

#include "runtime/LaserAppearance.h"

#include <RPS/Settings/Store.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rock_emitters
{
    struct EmitterSettings
    {
        bool enabled{ true };
        bool laserEnabled{ true };
        bool weaponEmitterControl{ true };
        bool flashlightEnabled{ true };
        float flashlightIntensity{ 1.8f };
        bool dotEnabled{ true };
        bool hitLightEnabled{ true };
        bool debugVisualizer{ false };
        bool stereoDiagnostics{ false };
        bool renderPassTrace{ false };
        bool correctedReticles{ true };
        bool reticleVisibilityAssist{ true };
        float reticleBrightness{ 2.0f };
        float dotRadiusGame{ 0.55f };
        float dotEmissionScale{ 32.0f };
        float dotNearEmissionScale{ 64.0f };
        float dotSurfaceOffsetGame{ 0.05f };
        float hitLightIntensity{ 6.0f };
        float hitLightRadiusGame{ 96.0f };
        laser_appearance::Color laserColor{ laser_appearance::Color::Red };
        float hitLightSurfaceOffsetGame{ 0.75f };
    };

    // ROCK_Emitters.toml through RPS Framework's settings store. The service
    // thread owns all filesystem access, including the store. ROCK's frame
    // callback reads a coherent snapshot from atomically published scalar settings.
    class EmitterConfig final
    {
    public:
        static constexpr std::string_view kFileName = "ROCK_Emitters.toml";

        void initialize() noexcept;
        void poll() noexcept;

        [[nodiscard]] EmitterSettings snapshot() const noexcept;

        // The [Main] options in file order, and the INI keys of earlier versions.
        [[nodiscard]] static std::vector<RPS::Settings::Definition> definitions();
        [[nodiscard]] static std::unique_ptr<RPS::Settings::Store> makeStore(const std::filesystem::path& directory);
        // Loaded values, or nullopt with the reason when one is out of range;
        // the last valid settings then stay active.
        [[nodiscard]] static std::optional<EmitterSettings> fromStore(
            const RPS::Settings::Store& store,
            std::string& error) noexcept;

    private:
        struct FileStamp
        {
            std::filesystem::file_time_type writeTime{};
            std::uintmax_t size{ 0 };

            [[nodiscard]] bool operator==(const FileStamp&) const = default;
        };

        [[nodiscard]] static std::filesystem::path resolveDirectory() noexcept;
        [[nodiscard]] static std::optional<FileStamp> captureStamp(
            const std::filesystem::path& path) noexcept;
        void reload(bool initialLoad, const FileStamp& stamp) noexcept;
        void publish(const EmitterSettings& settings) noexcept;

        std::unique_ptr<RPS::Settings::Store> _store;
        std::filesystem::path _path;
        std::optional<FileStamp> _observedStamp;
        std::atomic_uint64_t _settingsRevision{ 0 };
        std::atomic_bool _enabled{ true };
        std::atomic_bool _laserEnabled{ true };
        std::atomic_bool _weaponEmitterControl{ true };
        std::atomic_bool _flashlightEnabled{ true };
        std::atomic<float> _flashlightIntensity{ 1.8f };
        std::atomic_bool _dotEnabled{ true };
        std::atomic_bool _hitLightEnabled{ true };
        std::atomic_bool _debugVisualizer{ false };
        std::atomic_bool _stereoDiagnostics{ false };
        std::atomic_bool _renderPassTrace{ false };
        std::atomic_bool _correctedReticles{ true };
        std::atomic_bool _reticleVisibilityAssist{ true };
        std::atomic<float> _reticleBrightness{ 2.0f };
        std::atomic<float> _dotRadiusGame{ 0.55f };
        std::atomic<float> _dotEmissionScale{ 32.0f };
        std::atomic<float> _dotNearEmissionScale{ 64.0f };
        std::atomic<float> _dotSurfaceOffsetGame{ 0.05f };
        std::atomic<float> _hitLightIntensity{ 6.0f };
        std::atomic<float> _hitLightRadiusGame{ 96.0f };
        std::atomic<laser_appearance::Color> _laserColor{ laser_appearance::Color::Red };
        std::atomic<float>
            _hitLightSurfaceOffsetGame{ 0.75f };
        bool _initialized{ false };
        bool _missingFileLogged{ false };
    };
}
