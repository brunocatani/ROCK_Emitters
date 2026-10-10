#include "PCH.h"

#include "runtime/EmitterConfig.h"

#include <ShlObj.h>

#include <charconv>
#include <cctype>
#include <fstream>

namespace rock_emitters
{
    namespace
    {
        constexpr std::string_view kMainSection = "Main";
        constexpr std::uintmax_t kMaximumIniBytes = 64 * 1024;
        constexpr std::string_view kDefaultIni =
            "; ROCK Emitters laser and sight correction.\n"
            "; This file is polled live; changes apply within about 250 ms.\n"
            "[Main]\n"
            "bEnabled = true\n"
            "; Independent feature switches; bEnabled remains the global switch.\n"
            "; Laser includes the dot, hit light, and optional debug visualizer.\n"
            "bLaserEnabled = true\n"
            "; Only installed emitters; support-hand trigger cycles Off / Laser / Flashlight.\n"
            "bWeaponEmitterControl = true\n"
            "bFlashlightEnabled = true\n"
            "fFlashlightIntensity = 1.8\n"
            "; False restores the original sight reticle.\n"
            "bCorrectedReticles = true\n"
            "; Illuminate weak sight artwork and recover missing/tiny aim marks.\n"
            "bReticleVisibilityAssist = true\n"
            "; Brightness for all corrected artwork while assistance is enabled, from 0.25 to 16.\n"
            "fReticleBrightness = 2.0\n"
            "bDotEnabled = true\n"
            "bHitLightEnabled = true\n"
            "bDebugVisualizer = false\n"
            "bStereoDiagnostics = false\n"
            "fDotRadius = 0.55\n"
            "fDotEmissionScale = 32.0\n"
            "fDotNearEmissionScale = 64.0\n"
            "fDotSurfaceOffset = 0.05\n"
            "fHitLightIntensity = 6.0\n"
            "; Spill radius in game units; color: Red, Green or Purple.\n"
            "fHitLightRadius = 96.0\n"
            "sLaserColor = Red\n"
            "fHitLightSurfaceOffset = 0.75\n";

        [[nodiscard]] std::string trim(const std::string_view value)
        {
            std::size_t begin = 0;
            while (begin < value.size() &&
                   std::isspace(
                       static_cast<unsigned char>(value[begin])) != 0) {
                ++begin;
            }
            std::size_t end = value.size();
            while (end > begin &&
                   std::isspace(
                       static_cast<unsigned char>(value[end - 1])) != 0) {
                --end;
            }
            return std::string(value.substr(begin, end - begin));
        }

        [[nodiscard]] bool equalsIgnoreCase(
            const std::string_view left,
            const std::string_view right) noexcept
        {
            if (left.size() != right.size()) {
                return false;
            }
            for (std::size_t index = 0;
                 index < left.size();
                 ++index) {
                if (std::tolower(
                        static_cast<unsigned char>(left[index])) !=
                    std::tolower(
                        static_cast<unsigned char>(right[index]))) {
                    return false;
                }
            }
            return true;
        }

        [[nodiscard]] bool parseBool(
            const std::string_view raw,
            bool& value) noexcept
        {
            if (equalsIgnoreCase(raw, "true") || raw == "1") {
                value = true;
                return true;
            }
            if (equalsIgnoreCase(raw, "false") || raw == "0") {
                value = false;
                return true;
            }
            return false;
        }

        [[nodiscard]] bool parseFloat(
            const std::string_view raw,
            float& value) noexcept
        {
            const auto* begin = raw.data();
            const auto* end = raw.data() + raw.size();
            const auto result = std::from_chars(
                begin,
                end,
                value,
                std::chars_format::general);
            return result.ec == std::errc{} &&
                   result.ptr == end &&
                   std::isfinite(value);
        }
    }

    std::filesystem::path EmitterConfig::resolvePath() noexcept
    {
        PWSTR documents = nullptr;
        if (FAILED(SHGetKnownFolderPath(
                FOLDERID_Documents,
                KF_FLAG_DEFAULT,
                nullptr,
                &documents)) ||
            !documents) {
            if (documents) {
                CoTaskMemFree(documents);
            }
            return {};
        }

        std::filesystem::path path{ documents };
        CoTaskMemFree(documents);
        path /= "My Games";
        path /= "Fallout4VR";
        path /= "Mods_Config";
        path /= "ROCK_Emitters";
        path /= "ROCK_Emitters.ini";
        return path;
    }

    std::optional<EmitterConfig::FileStamp> EmitterConfig::captureStamp(
        const std::filesystem::path& path) noexcept
    {
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        if (error || size > kMaximumIniBytes) {
            return std::nullopt;
        }
        const auto writeTime =
            std::filesystem::last_write_time(path, error);
        if (error) {
            return std::nullopt;
        }
        return FileStamp{ writeTime, size };
    }

    std::optional<EmitterSettings> EmitterConfig::parseSettings(
        const std::filesystem::path& path,
        std::string& error) noexcept
    {
        try {
            std::ifstream input(path, std::ios::binary);
            if (!input) {
                error = "file is not readable";
                return std::nullopt;
            }

            EmitterSettings settings{};
            bool inMain = false;
            bool mainSeen = false;
            bool enabledSeen = false;
            bool laserEnabledSeen = false;
            bool weaponEmitterControlSeen=false, flashlightEnabledSeen=false, flashlightIntensitySeen=false;
            bool dotEnabledSeen = false;
            bool hitLightEnabledSeen = false;
            bool debugVisualizerSeen = false;
            bool stereoDiagnosticsSeen = false;
            bool correctedReticlesSeen = false;
            bool reticleVisibilityAssistSeen = false;
            bool reticleBrightnessSeen = false;
            bool dotRadiusSeen = false;
            bool dotEmissionScaleSeen = false;
            bool dotNearEmissionScaleSeen = false;
            bool dotSurfaceOffsetSeen = false;
            bool hitLightIntensitySeen = false;
            bool hitLightRadiusSeen = false, laserColorSeen = false;
            bool hitLightSurfaceOffsetSeen = false;
            std::string line;
            std::size_t lineNumber = 0;
            while (std::getline(input, line)) {
                ++lineNumber;
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                const auto normalized = trim(line);
                if (normalized.empty() ||
                    normalized.front() == ';' ||
                    normalized.front() == '#') {
                    continue;
                }
                if (normalized.front() == '[' &&
                    normalized.back() == ']') {
                    inMain = equalsIgnoreCase(
                        trim(std::string_view(normalized).substr(
                            1,
                            normalized.size() - 2)),
                        kMainSection);
                    if (inMain) {
                        if (mainSeen) {
                            error = "duplicate [Main] section";
                            return std::nullopt;
                        }
                        mainSeen = true;
                    }
                    continue;
                }
                if (!inMain) {
                    continue;
                }

                const auto separator = normalized.find('=');
                if (separator == std::string::npos) {
                    error =
                        "line " + std::to_string(lineNumber) +
                        " is not key=value";
                    return std::nullopt;
                }
                const auto key = trim(
                    std::string_view(normalized).substr(0, separator));
                const auto value = trim(
                    std::string_view(normalized).substr(separator + 1));

                if (equalsIgnoreCase(key, "bReticleVisibilityAssist")) {
                    if (reticleVisibilityAssistSeen || !parseBool(value, settings.reticleVisibilityAssist)) {
                        error = "duplicate or invalid [Main] bReticleVisibilityAssist entry";
                        return std::nullopt;
                    }
                    reticleVisibilityAssistSeen = true;
                } else if (equalsIgnoreCase(key, "fReticleBrightness")) {
                    if (reticleBrightnessSeen || !parseFloat(value, settings.reticleBrightness) ||
                        settings.reticleBrightness < 0.25f || settings.reticleBrightness > 16.0f) {
                        error = "[Main] fReticleBrightness must occur once and be within [0.25, 16]";
                        return std::nullopt;
                    }
                    reticleBrightnessSeen = true;
                } else if (equalsIgnoreCase(key, "bCorrectedReticles")) {
                    if (correctedReticlesSeen || !parseBool(value, settings.correctedReticles)) {
                        error = "duplicate or invalid [Main] bCorrectedReticles entry";
                        return std::nullopt;
                    }
                    correctedReticlesSeen = true;
                } else if (equalsIgnoreCase(key, "bEnabled")) {
                    if (enabledSeen) {
                        error = "duplicate [Main] bEnabled entry";
                        return std::nullopt;
                    }
                    if (!parseBool(value, settings.enabled)) {
                        error = "invalid [Main] bEnabled value";
                        return std::nullopt;
                    }
                    enabledSeen = true;
                } else if (equalsIgnoreCase(key,"bStereoDiagnostics")) {
                    if(stereoDiagnosticsSeen || !parseBool(value,settings.stereoDiagnostics)) {error="duplicate or invalid bStereoDiagnostics";return std::nullopt;}
                    stereoDiagnosticsSeen=true;
                } else if (equalsIgnoreCase(key,"fHitLightRadius")) {
                    if(hitLightRadiusSeen || !parseFloat(value,settings.hitLightRadiusGame) || settings.hitLightRadiusGame<1.0f || settings.hitLightRadiusGame>512.0f) {
                        error="duplicate or invalid [Main] fHitLightRadius (1..512)";return std::nullopt;
                    }
                    hitLightRadiusSeen=true;
                } else if (equalsIgnoreCase(key,"sLaserColor")) {
                    const auto color=laser_appearance::parse(value);
                    if(laserColorSeen || !color) {error="duplicate or invalid [Main] sLaserColor (Red, Green or Purple)";return std::nullopt;}
                    settings.laserColor=*color;laserColorSeen=true;
                } else if (equalsIgnoreCase(key,"bWeaponEmitterControl")) {
                    if(weaponEmitterControlSeen || !parseBool(value,settings.weaponEmitterControl)) {error="duplicate or invalid bWeaponEmitterControl";return std::nullopt;}
                    weaponEmitterControlSeen=true;
                } else if (equalsIgnoreCase(key,"bFlashlightEnabled")) {
                    if(flashlightEnabledSeen || !parseBool(value,settings.flashlightEnabled)) {error="duplicate or invalid bFlashlightEnabled";return std::nullopt;}
                    flashlightEnabledSeen=true;
                } else if (equalsIgnoreCase(key,"fFlashlightIntensity")) {
                    if(flashlightIntensitySeen || !parseFloat(value,settings.flashlightIntensity) || settings.flashlightIntensity<0.1f || settings.flashlightIntensity>20.0f) {error="invalid fFlashlightIntensity (0.1..20)";return std::nullopt;}
                    flashlightIntensitySeen=true;
                } else if (equalsIgnoreCase(key, "bLaserEnabled")) {
                    if (laserEnabledSeen || !parseBool(value, settings.laserEnabled)) {
                        error = "duplicate or invalid [Main] bLaserEnabled entry";
                        return std::nullopt;
                    }
                    laserEnabledSeen = true;
                } else if (equalsIgnoreCase(key, "bDotEnabled")) {
                    if (dotEnabledSeen) {
                        error =
                            "duplicate [Main] bDotEnabled entry";
                        return std::nullopt;
                    }
                    if (!parseBool(value, settings.dotEnabled)) {
                        error =
                            "invalid [Main] bDotEnabled value";
                        return std::nullopt;
                    }
                    dotEnabledSeen = true;
                } else if (equalsIgnoreCase(
                               key,
                               "bHitLightEnabled")) {
                    if (hitLightEnabledSeen) {
                        error =
                            "duplicate [Main] "
                            "bHitLightEnabled entry";
                        return std::nullopt;
                    }
                    if (!parseBool(
                            value,
                            settings.hitLightEnabled)) {
                        error =
                            "invalid [Main] "
                            "bHitLightEnabled value";
                        return std::nullopt;
                    }
                    hitLightEnabledSeen = true;
                } else if (equalsIgnoreCase(
                               key,
                               "bDebugVisualizer")) {
                    if (debugVisualizerSeen) {
                        error =
                            "duplicate [Main] "
                            "bDebugVisualizer entry";
                        return std::nullopt;
                    }
                    if (!parseBool(
                            value,
                            settings.debugVisualizer)) {
                        error =
                            "invalid [Main] "
                            "bDebugVisualizer value";
                        return std::nullopt;
                    }
                    debugVisualizerSeen = true;
                } else if (equalsIgnoreCase(key, "fDotRadius")) {
                    if (dotRadiusSeen) {
                        error =
                            "duplicate [Main] fDotRadius entry";
                        return std::nullopt;
                    }
                    if (!parseFloat(
                            value,
                            settings.dotRadiusGame) ||
                        settings.dotRadiusGame < 0.05f ||
                        settings.dotRadiusGame > 4.0f) {
                        error =
                            "[Main] fDotRadius must be finite and "
                            "within [0.05, 4.0]";
                        return std::nullopt;
                    }
                    dotRadiusSeen = true;
                } else if (equalsIgnoreCase(
                               key,
                               "fDotEmissionScale")) {
                    if (dotEmissionScaleSeen) {
                        error =
                            "duplicate [Main] "
                            "fDotEmissionScale entry";
                        return std::nullopt;
                    }
                    if (!parseFloat(
                            value,
                            settings.dotEmissionScale) ||
                        settings.dotEmissionScale < 1.0f ||
                        settings.dotEmissionScale > laser_appearance::maximumEmission) {
                        error =
                            "[Main] fDotEmissionScale must be "
                            "finite and within [1.0, 128.0]";
                        return std::nullopt;
                    }
                    dotEmissionScaleSeen = true;
                } else if (equalsIgnoreCase(
                               key,
                               "fDotNearEmissionScale")) {
                    if (dotNearEmissionScaleSeen) {
                        error =
                            "duplicate [Main] "
                            "fDotNearEmissionScale entry";
                        return std::nullopt;
                    }
                    if (!parseFloat(
                            value,
                            settings.dotNearEmissionScale) ||
                        settings.dotNearEmissionScale < 1.0f ||
                        settings.dotNearEmissionScale > laser_appearance::maximumEmission) {
                        error =
                            "[Main] fDotNearEmissionScale must be "
                            "finite and within [1.0, 128.0]";
                        return std::nullopt;
                    }
                    dotNearEmissionScaleSeen = true;
                } else if (equalsIgnoreCase(
                               key,
                               "fDotSurfaceOffset")) {
                    if (dotSurfaceOffsetSeen) {
                        error =
                            "duplicate [Main] "
                            "fDotSurfaceOffset entry";
                        return std::nullopt;
                    }
                    if (!parseFloat(
                            value,
                            settings.dotSurfaceOffsetGame) ||
                        settings.dotSurfaceOffsetGame < 0.001f ||
                        settings.dotSurfaceOffsetGame > 0.5f) {
                        error =
                            "[Main] fDotSurfaceOffset must be "
                            "finite and within [0.001, 0.5]";
                        return std::nullopt;
                    }
                    dotSurfaceOffsetSeen = true;
                } else if (equalsIgnoreCase(
                               key,
                               "fHitLightIntensity")) {
                    if (hitLightIntensitySeen) {
                        error =
                            "duplicate [Main] "
                            "fHitLightIntensity entry";
                        return std::nullopt;
                    }
                    if (!parseFloat(
                            value,
                            settings.hitLightIntensity) ||
                        settings.hitLightIntensity < 0.05f ||
                        settings.hitLightIntensity > 10.0f) {
                        error =
                            "[Main] fHitLightIntensity must be "
                            "finite and within [0.05, 10.0]";
                        return std::nullopt;
                    }
                    hitLightIntensitySeen = true;
                } else if (equalsIgnoreCase(
                               key,
                               "fHitLightSurfaceOffset")) {
                    if (hitLightSurfaceOffsetSeen) {
                        error =
                            "duplicate [Main] "
                            "fHitLightSurfaceOffset entry";
                        return std::nullopt;
                    }
                    if (!parseFloat(
                            value,
                            settings
                                .hitLightSurfaceOffsetGame) ||
                        settings.hitLightSurfaceOffsetGame <
                            0.05f ||
                        settings.hitLightSurfaceOffsetGame >
                            4.0f) {
                        error =
                            "[Main] fHitLightSurfaceOffset must "
                            "be finite and within [0.05, 4.0]";
                        return std::nullopt;
                    }
                    hitLightSurfaceOffsetSeen = true;
                }
            }

            if (!input.eof()) {
                error = "read failed";
                return std::nullopt;
            }
            if (!mainSeen || !enabledSeen) {
                error = "[Main] must contain bEnabled exactly once";
                return std::nullopt;
            }
            if (settings.dotNearEmissionScale <
                settings.dotEmissionScale) {
                error =
                    "[Main] fDotNearEmissionScale must be greater "
                    "than or equal to fDotEmissionScale";
                return std::nullopt;
            }
            return settings;
        } catch (const std::exception& exception) {
            error = exception.what();
            return std::nullopt;
        } catch (...) {
            error = "unknown parse failure";
            return std::nullopt;
        }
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

    bool EmitterConfig::ensureDefaultFile() noexcept
    {
        try {
            std::error_code error;
            if (std::filesystem::exists(_path, error)) {
                return !error;
            }
            std::filesystem::create_directories(
                _path.parent_path(),
                error);
            if (error) {
                return false;
            }
            std::ofstream output(
                _path,
                std::ios::binary | std::ios::trunc);
            output.write(
                kDefaultIni.data(),
                static_cast<std::streamsize>(kDefaultIni.size()));
            output.flush();
            return output.good();
        } catch (...) {
            return false;
        }
    }

    void EmitterConfig::reload(
        const bool initialLoad,
        const FileStamp& stamp) noexcept
    {
        _observedStamp = stamp;
        std::string error;
        const auto parsed = parseSettings(_path, error);
        if (!parsed) {
            logger::warn(
                "ROCK Emitters config {} rejected; retaining the last valid "
                "setting ({}).",
                initialLoad ? "load" : "reload",
                error);
            return;
        }

        publish(*parsed);
        logger::info("Laser appearance color={} spillRadius={:.2f} intensity={:.2f} emissionNear={:.2f} emissionFar={:.2f}",
            laser_appearance::name(parsed->laserColor),parsed->hitLightRadiusGame,parsed->hitLightIntensity,parsed->dotNearEmissionScale,parsed->dotEmissionScale);
        logger::info("Weapon emitter control={} flashlight={} intensity={:.2f}",parsed->weaponEmitterControl,parsed->flashlightEnabled,parsed->flashlightIntensity);
        _missingFileLogged = false;
        logger::info(
            "ROCK Emitters config {}: enabled={}, laser={}, dot={}, "
            "hitLight={}, debugVisualizer={}, correctedReticles={}, visibilityAssist={}, reticleBrightness={:.3f}, radius={:.3f}, "
            "dotEmissionScale={:.3f}, "
            "dotNearEmissionScale={:.3f}, "
            "dotSurfaceOffset={:.3f}, "
            "lightIntensity={:.3f}, lightSurfaceOffset={:.3f}.",
            initialLoad ? "loaded" : "reloaded",
            parsed->enabled,
            parsed->laserEnabled,
            parsed->dotEnabled,
            parsed->hitLightEnabled,
            parsed->debugVisualizer,
            parsed->correctedReticles,
            parsed->reticleVisibilityAssist,
            parsed->reticleBrightness,
            parsed->dotRadiusGame,
            parsed->dotEmissionScale,
            parsed->dotNearEmissionScale,
            parsed->dotSurfaceOffsetGame,
            parsed->hitLightIntensity,
            parsed->hitLightSurfaceOffsetGame);
    }

    void EmitterConfig::initialize() noexcept
    {
        if (_initialized) {
            return;
        }
        _initialized = true;
        _path = resolvePath();
        if (_path.empty() || !ensureDefaultFile()) {
            logger::error(
                "ROCK Emitters could not create or resolve "
                "ROCK_Emitters.ini; the compiled enabled default remains "
                "active.");
            return;
        }

        const auto stamp = captureStamp(_path);
        if (!stamp) {
            logger::warn(
                "ROCK Emitters could not stat ROCK_Emitters.ini; the "
                "compiled enabled default remains active.");
            return;
        }
        reload(true, *stamp);
    }

    void EmitterConfig::poll() noexcept
    {
        if (!_initialized) {
            initialize();
        }
        if (_path.empty()) {
            return;
        }

        const auto stamp = captureStamp(_path);
        if (!stamp) {
            _observedStamp.reset();
            if (!_missingFileLogged) {
                logger::warn(
                    "ROCK Emitters cannot stat ROCK_Emitters.ini; "
                    "retaining the last valid setting.");
                _missingFileLogged = true;
            }
            return;
        }
        if (_observedStamp && *stamp == *_observedStamp) {
            return;
        }
        reload(false, *stamp);
    }
}
