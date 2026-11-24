#include "PCH.h"

#include "runtime/EmitterConfig.h"

#include <ShlObj.h>

#include <utility>


namespace rock_emitters
{
    namespace
    {
        constexpr std::uintmax_t kMaximumFileBytes = 64 * 1024;
    }

    std::filesystem::path EmitterConfig::resolveDirectory() noexcept
    {
        PWSTR documents = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &documents)) || !documents) {
            if (documents) {
                CoTaskMemFree(documents);
            }
            return {};
        }
        std::filesystem::path path{ documents };
        CoTaskMemFree(documents);
        return path / "My Games" / "Fallout4VR" / "Mods_Config" / "ROCK_Emitters";
    }

    std::optional<EmitterConfig::FileStamp> EmitterConfig::captureStamp(const std::filesystem::path& path) noexcept
    {
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error || size > kMaximumFileBytes) {
            return std::nullopt;
        }
        const auto writeTime = std::filesystem::last_write_time(path, error);
        if (error) {
            return std::nullopt;
        }
        return FileStamp{ writeTime, size };
    }

    EmitterSettings EmitterConfig::snapshot() const noexcept
    {
        for (;;) {
            const auto before =
                _settingsRevision.load(std::memory_order_acquire);
            if ((before & 1u) != 0) {
                continue;
            }

            const EmitterSettings settings{
                .enabled =
                    _enabled.load(std::memory_order_relaxed),
                .laserEnabled =
                    _laserEnabled.load(std::memory_order_relaxed),
                .weaponEmitterControl = _weaponEmitterControl.load(std::memory_order_relaxed),
                .flashlightEnabled = _flashlightEnabled.load(std::memory_order_relaxed),
                .flashlightIntensity = _flashlightIntensity.load(std::memory_order_relaxed),
                .dotEnabled =
                    _dotEnabled.load(std::memory_order_relaxed),
                .hitLightEnabled =
                    _hitLightEnabled.load(
                        std::memory_order_relaxed),
                .debugVisualizer =
                    _debugVisualizer.load(
                        std::memory_order_relaxed),
                .stereoDiagnostics = _stereoDiagnostics.load(std::memory_order_relaxed),
                .renderPassTrace = _renderPassTrace.load(std::memory_order_relaxed),
                .correctedReticles = _correctedReticles.load(std::memory_order_relaxed),
                .reticleVisibilityAssist = _reticleVisibilityAssist.load(std::memory_order_relaxed),
                .reticleBrightness = _reticleBrightness.load(std::memory_order_relaxed),
                .dotRadiusGame =
                    _dotRadiusGame.load(std::memory_order_relaxed),
                .dotEmissionScale =
                    _dotEmissionScale.load(
                        std::memory_order_relaxed),
                .dotNearEmissionScale =
                    _dotNearEmissionScale.load(
                        std::memory_order_relaxed),
                .dotSurfaceOffsetGame =
                    _dotSurfaceOffsetGame.load(
                        std::memory_order_relaxed),
                .hitLightIntensity =
                    _hitLightIntensity.load(
                        std::memory_order_relaxed),
                .hitLightRadiusGame = _hitLightRadiusGame.load(std::memory_order_relaxed),
                .laserColor = _laserColor.load(std::memory_order_relaxed),
                .hitLightSurfaceOffsetGame =
                    _hitLightSurfaceOffsetGame.load(
                        std::memory_order_relaxed),
            };
            const auto after =
                _settingsRevision.load(std::memory_order_acquire);
            if (before == after) {
                return settings;
            }
        }
    }

    void EmitterConfig::publish(
        const EmitterSettings& settings) noexcept
    {
        _settingsRevision.fetch_add(1, std::memory_order_acq_rel);
        _enabled.store(settings.enabled, std::memory_order_relaxed);
        _laserEnabled.store(settings.laserEnabled, std::memory_order_relaxed);
        _weaponEmitterControl.store(settings.weaponEmitterControl,std::memory_order_relaxed);
        _flashlightEnabled.store(settings.flashlightEnabled,std::memory_order_relaxed);
        _flashlightIntensity.store(settings.flashlightIntensity,std::memory_order_relaxed);
        _dotEnabled.store(
            settings.dotEnabled,
            std::memory_order_relaxed);
        _hitLightEnabled.store(
            settings.hitLightEnabled,
            std::memory_order_relaxed);
        _debugVisualizer.store(
            settings.debugVisualizer,
            std::memory_order_relaxed);
        _stereoDiagnostics.store(settings.stereoDiagnostics,std::memory_order_relaxed);
        _renderPassTrace.store(settings.renderPassTrace, std::memory_order_relaxed);
        _correctedReticles.store(settings.correctedReticles, std::memory_order_relaxed);
        _reticleVisibilityAssist.store(settings.reticleVisibilityAssist, std::memory_order_relaxed);
        _reticleBrightness.store(settings.reticleBrightness, std::memory_order_relaxed);
        _dotRadiusGame.store(
            settings.dotRadiusGame,
            std::memory_order_relaxed);
        _dotEmissionScale.store(
            settings.dotEmissionScale,
            std::memory_order_relaxed);
        _dotNearEmissionScale.store(
            settings.dotNearEmissionScale,
            std::memory_order_relaxed);
        _dotSurfaceOffsetGame.store(
            settings.dotSurfaceOffsetGame,
            std::memory_order_relaxed);
        _hitLightRadiusGame.store(settings.hitLightRadiusGame,std::memory_order_relaxed);
        _laserColor.store(settings.laserColor,std::memory_order_relaxed);
        _hitLightIntensity.store(
            settings.hitLightIntensity,
            std::memory_order_relaxed);
        _hitLightSurfaceOffsetGame.store(
            settings.hitLightSurfaceOffsetGame,
            std::memory_order_relaxed);
        _settingsRevision.fetch_add(1, std::memory_order_release);
    }

    void EmitterConfig::publishActive() noexcept
    {
        if (_previews.empty() || !_store) {
            publish(_fileSettings.value_or(EmitterSettings{}));
            return;
        }
        std::string error;
        const auto previewed = fromStore(*_store, _previews, error);
        if (!previewed) {
            logger::warn("ROCK Emitters preview rejected; keeping the values in use ({}).", error);
            return;
        }
        publish(*previewed);
    }

    bool EmitterConfig::takePendingWork(bool& reloadRequested) noexcept
    {
        try {
            const auto before = _previews.size();
            {
                // The log below stays outside the lock, which the main thread takes.
                std::scoped_lock lock(_previewMutex);
                reloadRequested = std::exchange(_pending.reloadRequested, false);
                if (!_pending.previewsChanged) {
                    return false;
                }
                _pending.previewsChanged = false;
                _previews = _pending.previews;
            }
            if (before == 0 && !_previews.empty()) {
                logger::info("ROCK Emitters config: previewing unsaved values from Mods Config.");
            } else if (before != 0 && _previews.empty()) {
                logger::info("ROCK Emitters config: previews ended.");
            }
            return true;
        } catch (const std::exception& error) {
            logger::warn("ROCK Emitters could not take the Mods Config previews: {}.", error.what());
            return false;
        }
    }

    bool EmitterConfig::setPreviewValue(const std::string_view key, const std::string_view value)
    {
        if (!isOption(key)) {
            return false;
        }
        {
            std::scoped_lock lock(_previewMutex);
            _pending.previews.insert_or_assign(std::string(key), std::string(value));
            _pending.previewsChanged = true;
        }
        _wake.notify_one();
        return true;
    }

    void EmitterConfig::discardPreviewValue(const std::string_view key)
    {
        {
            std::scoped_lock lock(_previewMutex);
            const auto found = _pending.previews.find(key);
            if (found == _pending.previews.end()) {
                return;
            }
            _pending.previews.erase(found);
            _pending.previewsChanged = true;
        }
        _wake.notify_one();
    }

    void EmitterConfig::clearPreviewValues()
    {
        {
            std::scoped_lock lock(_previewMutex);
            if (_pending.previews.empty()) {
                return;
            }
            _pending.previews.clear();
            _pending.previewsChanged = true;
        }
        _wake.notify_one();
    }

    void EmitterConfig::requestImmediateReload()
    {
        {
            std::scoped_lock lock(_previewMutex);
            _pending.reloadRequested = true;
        }
        _wake.notify_one();
    }

    bool EmitterConfig::reload(const bool initialLoad, const FileStamp& stamp) noexcept
    {
        _observedStamp = stamp;
        std::string error;
        std::optional<EmitterSettings> parsed;
        try {
            _store->load(initialLoad);
            for (const auto& notice : _store->notices()) {
                logger::info("ROCK Emitters config: {}", notice);
            }
            for (const auto& message : _store->messages()) {
                logger::warn("ROCK Emitters config: {}", message);
            }
            parsed = fromStore(*_store, error);
            // A startup load can rewrite the file; watch from what it left.
            if (initialLoad) {
                if (const auto current = captureStamp(_path)) {
                    _observedStamp = *current;
                }
            }
        } catch (const std::exception& exception) {
            error = exception.what();
        }
        if (!parsed) {
            logger::warn("ROCK Emitters config {} rejected; retaining the last valid setting ({}).",
                initialLoad ? "load" : "reload", error);
            return false;
        }

        _fileSettings = parsed;
        publishActive();
        logger::info("Laser appearance color={} spillRadius={:.2f} intensity={:.2f} emissionNear={:.2f} emissionFar={:.2f}",
            laser_appearance::name(parsed->laserColor), parsed->hitLightRadiusGame, parsed->hitLightIntensity,
            parsed->dotNearEmissionScale, parsed->dotEmissionScale);
        logger::info("Weapon emitter control={} flashlight={} intensity={:.2f}", parsed->weaponEmitterControl,
            parsed->flashlightEnabled, parsed->flashlightIntensity);
        _missingFileLogged = false;
        logger::info(
            "ROCK Emitters config {}: enabled={}, laser={}, dot={}, hitLight={}, debugVisualizer={}, correctedReticles={}, "
            "visibilityAssist={}, reticleBrightness={:.3f}, radius={:.3f}, dotEmissionScale={:.3f}, "
            "dotNearEmissionScale={:.3f}, dotSurfaceOffset={:.3f}, lightIntensity={:.3f}, lightSurfaceOffset={:.3f}.",
            initialLoad ? "loaded" : "reloaded", parsed->enabled, parsed->laserEnabled, parsed->dotEnabled,
            parsed->hitLightEnabled, parsed->debugVisualizer, parsed->correctedReticles, parsed->reticleVisibilityAssist,
            parsed->reticleBrightness, parsed->dotRadiusGame, parsed->dotEmissionScale, parsed->dotNearEmissionScale,
            parsed->dotSurfaceOffsetGame, parsed->hitLightIntensity, parsed->hitLightSurfaceOffsetGame);
        return true;
    }

    void EmitterConfig::initialize() noexcept
    {
        if (_initialized) {
            return;
        }
        _initialized = true;
        const auto directory = resolveDirectory();
        try {
            if (!directory.empty()) {
                std::filesystem::create_directories(directory);
                _store = makeStore(directory);
                _path = _store->path(RPS::Settings::Group::Player);
            }
        } catch (const std::exception& error) {
            logger::error("ROCK Emitters settings unavailable: {}", error.what());
            _store.reset();
        }
        if (!_store) {
            logger::error("ROCK Emitters could not resolve ROCK_Emitters.toml; the compiled defaults remain active.");
            _path.clear();
            return;
        }
        // The startup load creates the file when missing and migrates the INI.
        (void)reload(true, captureStamp(_path).value_or(FileStamp{}));
    }

    void EmitterConfig::poll() noexcept
    {
        if (!_initialized) {
            initialize();
        }
        if (!_store) {
            return;
        }

        bool reloadRequested = false;
        const bool previewsChanged = takePendingWork(reloadRequested);
        const auto stamp = captureStamp(_path);
        if (!stamp) {
            _observedStamp.reset();
            if (!_missingFileLogged) {
                logger::warn("ROCK Emitters cannot stat ROCK_Emitters.toml; retaining the last valid setting.");
                _missingFileLogged = true;
            }
        } else if (reloadRequested || !_observedStamp || *stamp != *_observedStamp) {
            // A reload that is taken publishes with the current previews over the new values.
            if (reload(false, *stamp)) {
                return;
            }
        }
        if (previewsChanged) {
            publishActive();
        }
    }

    void EmitterConfig::run(const std::stop_token stopToken)
    {
        initialize();
        while (!stopToken.stop_requested()) {
            poll();
            std::unique_lock lock(_previewMutex);
            (void)_wake.wait_for(lock, stopToken, 250ms,
                [this] { return _pending.previewsChanged || _pending.reloadRequested; });
        }
    }
}
