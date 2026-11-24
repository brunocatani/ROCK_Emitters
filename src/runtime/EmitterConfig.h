#pragma once

#include "runtime/LaserAppearance.h"

#include <RPS/Settings/Store.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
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

    // ROCK_Emitters.toml through RPS Framework's settings store.
    //
    // Threads: the settings thread (run(), started by LaserRuntime) owns the
    // store and all filesystem access, and is the only writer of the published
    // settings. ROCK's frame callback reads a coherent snapshot of them on the
    // game's main thread. Mods Config's live preview calls the preview
    // functions on the game's main thread too: they only record the request
    // under _previewMutex and wake the settings thread, which lays the preview
    // values over the file's and publishes them at once.
    class EmitterConfig final
    {
    public:
        static constexpr std::string_view kFileName = "ROCK_Emitters.toml";
        // The TOML table every option is in.
        static constexpr std::string_view kTable = "Main";

        // Unsaved values by [Main] key, as the text the file would hold.
        using PreviewValues = std::map<std::string, std::string, std::less<>>;

        // The settings thread: loads the file, then watches it every 250 ms
        // and applies preview requests as they arrive, until stop is requested.
        void run(std::stop_token stopToken);

        [[nodiscard]] EmitterSettings snapshot() const noexcept;

        // Main thread (Mods Config's live preview). A preview value is laid over
        // the file's value without writing the file, until it is discarded or
        // cleared. False for a key that is no [Main] option.
        [[nodiscard]] bool setPreviewValue(std::string_view key, std::string_view value);
        void discardPreviewValue(std::string_view key);
        void clearPreviewValues();
        // Reads the file at once instead of at the next 250 ms check.
        void requestImmediateReload();

        // The [Main] options in file order, and the INI keys of earlier versions.
        [[nodiscard]] static std::vector<RPS::Settings::Definition> definitions();
        [[nodiscard]] static bool isOption(std::string_view key) noexcept;
        [[nodiscard]] static std::unique_ptr<RPS::Settings::Store> makeStore(const std::filesystem::path& directory);
        // Loaded values, or nullopt with the reason when one is out of range;
        // the last valid settings then stay active.
        [[nodiscard]] static std::optional<EmitterSettings> fromStore(
            const RPS::Settings::Store& store,
            std::string& error) noexcept;
        // The same with preview values laid over the loaded ones, checked alike.
        [[nodiscard]] static std::optional<EmitterSettings> fromStore(
            const RPS::Settings::Store& store,
            const PreviewValues& previews,
            std::string& error) noexcept;

    private:
        // What the main thread asked of the settings thread since it last looked.
        struct PendingWork
        {
            PreviewValues previews;
            bool previewsChanged{ false };
            bool reloadRequested{ false };
        };

        struct FileStamp
        {
            std::filesystem::file_time_type writeTime{};
            std::uintmax_t size{ 0 };

            [[nodiscard]] bool operator==(const FileStamp&) const = default;
        };

        [[nodiscard]] static std::filesystem::path resolveDirectory() noexcept;
        [[nodiscard]] static std::optional<FileStamp> captureStamp(
            const std::filesystem::path& path) noexcept;
        void initialize() noexcept;
        void poll() noexcept;
        // False when the file is rejected and nothing was published.
        [[nodiscard]] bool reload(bool initialLoad, const FileStamp& stamp) noexcept;
        // Settings thread: takes the main thread's requests. True when the
        // preview values changed.
        [[nodiscard]] bool takePendingWork(bool& reloadRequested) noexcept;
        // Publishes the file's last valid values with the preview values over them.
        void publishActive() noexcept;
        void publish(const EmitterSettings& settings) noexcept;

        std::unique_ptr<RPS::Settings::Store> _store;
        std::filesystem::path _path;
        std::optional<FileStamp> _observedStamp;
        // Settings thread: the file's last valid values, and the preview values in use.
        std::optional<EmitterSettings> _fileSettings;
        PreviewValues _previews;
        // Guards _pending; _wake ends the settings thread's wait early.
        std::mutex _previewMutex;
        std::condition_variable_any _wake;
        PendingWork _pending;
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
