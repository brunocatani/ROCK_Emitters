// ROCK_Emitters.toml's [Main] options: keys, help, defaults, ranges and the INI
// keys of earlier versions, and the conversion of loaded values. No F4SE here,
// so the tests use it as the plugin does.
#include "runtime/EmitterConfig.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <stdexcept>

namespace rock_emitters
{
    namespace
    {
        namespace settings = RPS::Settings;
        constexpr std::string_view kTable = EmitterConfig::kTable;

        enum class Kind
        {
            Toggle,
            Number,
            Color,
        };
        // One [Main] option: its TOML key, the INI key of earlier versions,
        // its member, the range the loader enforces and its help.
        struct Option
        {
            const char* key;
            const char* oldKey;
            Kind kind;
            bool EmitterSettings::* toggle{};
            float EmitterSettings::* number{};
            float minimum{}, maximum{};
            const char* help{};
        };
        using S = EmitterSettings;
        constexpr Option toggle(const char* key, const char* oldKey, bool S::* member, const char* help)
        {
            return { key, oldKey, Kind::Toggle, member, nullptr, 0, 0, help };
        }
        constexpr Option number(const char* key, const char* oldKey, float S::* member, float minimum, float maximum,
            const char* help)
        {
            return { key, oldKey, Kind::Number, nullptr, member, minimum, maximum, help };
        }
        constexpr std::array kOptions{
            toggle("Enabled", "bEnabled", &S::enabled, "Turns ROCK Emitters on; every option below needs it."),
            toggle("LaserEnabled", "bLaserEnabled", &S::laserEnabled,
                "The laser, including its dot, hit light and debug visualizer."),
            toggle("WeaponEmitterControl", "bWeaponEmitterControl", &S::weaponEmitterControl,
                "Only installed emitters; the support hand's trigger cycles Off, Laser and Flashlight. false keeps the\n"
                "always-on laser test."),
            toggle("FlashlightEnabled", "bFlashlightEnabled", &S::flashlightEnabled, "The weapon flashlight."),
            number("FlashlightIntensity", "fFlashlightIntensity", &S::flashlightIntensity, 0.1f, 20.0f,
                "Weapon flashlight intensity."),
            toggle("CorrectedReticles", "bCorrectedReticles", &S::correctedReticles,
                "Corrects sight aiming and parallax; false restores the original sight reticle."),
            toggle("ReticleVisibilityAssist", "bReticleVisibilityAssist", &S::reticleVisibilityAssist,
                "Illuminates weak sight artwork and recovers missing or tiny aim marks."),
            number("ReticleBrightness", "fReticleBrightness", &S::reticleBrightness, 0.25f, 16.0f,
                "Brightness of all corrected artwork while ReticleVisibilityAssist is on."),
            toggle("DotEnabled", "bDotEnabled", &S::dotEnabled, "Shows the laser's impact dot."),
            toggle("HitLightEnabled", "bHitLightEnabled", &S::hitLightEnabled, "Lights the surroundings of the laser's impact."),
            toggle("DebugVisualizer", "bDebugVisualizer", &S::debugVisualizer, "Draws the laser's debug ray (needs RPS UI Framework)."),
            toggle("StereoDiagnostics", "bStereoDiagnostics", &S::stereoDiagnostics, "Logs stereo sight diagnostics."),
            toggle("RenderPassTrace", "bRenderPassTrace", &S::renderPassTrace,
                "Crash research: logs which code frees a render pass while the render thread still draws the frame."),
            number("DotRadius", "fDotRadius", &S::dotRadiusGame, 0.05f, 4.0f, "Laser dot radius in game units."),
            number("DotEmissionScale", "fDotEmissionScale", &S::dotEmissionScale, 1.0f, laser_appearance::maximumEmission,
                "Laser dot emission at distance."),
            number("DotNearEmissionScale", "fDotNearEmissionScale", &S::dotNearEmissionScale, 1.0f,
                laser_appearance::maximumEmission, "Laser dot emission nearby; never less than DotEmissionScale."),
            number("DotSurfaceOffset", "fDotSurfaceOffset", &S::dotSurfaceOffsetGame, 0.001f, 0.5f,
                "How far the dot stands off the surface, in game units."),
            number("HitLightIntensity", "fHitLightIntensity", &S::hitLightIntensity, 0.05f, 10.0f, "Laser spill light intensity."),
            number("HitLightRadius", "fHitLightRadius", &S::hitLightRadiusGame, 1.0f, 512.0f,
                "Laser spill light radius in game units."),
            Option{ "LaserColor", "sLaserColor", Kind::Color, nullptr, nullptr, 0, 0, "Laser color: Red, Green or Purple." },
            number("HitLightSurfaceOffset", "fHitLightSurfaceOffset", &S::hitLightSurfaceOffsetGame, 0.05f, 4.0f,
                "How far the spill light stands off the surface, in game units."),
        };

        std::string numberText(float value)
        {
            std::array<char, 32> buffer{};
            const auto written = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
            return std::string(buffer.data(), static_cast<std::size_t>(written.ptr - buffer.data()));
        }
        std::string canonical(float value)
        {
            return settings::normalizeValue(settings::ValueType::Float, numberText(value)).value_or("0.0");
        }
        std::string defaultText(const Option& option)
        {
            const EmitterSettings defaults{};
            switch (option.kind) {
            case Kind::Toggle:
                return defaults.*option.toggle ? "true" : "false";
            case Kind::Number:
                return canonical(defaults.*option.number);
            case Kind::Color:
                return std::string(laser_appearance::name(defaults.laserColor));
            }
            return {};
        }
        settings::ValueType typeOf(Kind kind)
        {
            return kind == Kind::Toggle ? settings::ValueType::Boolean
                 : kind == Kind::Number ? settings::ValueType::Float
                                        : settings::ValueType::String;
        }
    }

    std::vector<RPS::Settings::Definition> EmitterConfig::definitions()
    {
        std::vector<settings::Definition> result;
        for (const auto& option : kOptions) {
            auto help = std::string(option.help);
            if (option.kind == Kind::Number)
                help += std::format(" Range: {} to {}.", numberText(option.minimum), numberText(option.maximum));
            result.push_back({ std::string(kTable), option.key, "01. Emitters", std::move(help), settings::Group::Player,
                typeOf(option.kind), defaultText(option) });
        }
        return result;
    }

    std::unique_ptr<RPS::Settings::Store> EmitterConfig::makeStore(const std::filesystem::path& directory)
    {
        // The INI of earlier versions held the same defaults under these keys.
        static const auto legacy = [] {
            struct Table
            {
                std::vector<std::string> defaults;
                std::vector<settings::LegacyKey> keys;
            } table;
            table.defaults.reserve(kOptions.size());
            for (const auto& option : kOptions) {
                settings::LegacyKey key{};
                key.oldKey = option.oldKey;
                key.table = kTable;
                key.key = option.key;
                key.oldDefault = table.defaults.emplace_back(defaultText(option));
                key.oldSection = kTable;
                table.keys.push_back(key);
            }
            return table;
        }();
        return std::make_unique<settings::Store>(
            settings::Files{ directory, "ROCK Emitters", std::string(kFileName), {},
                "## ROCK_Emitters.toml - ROCK Emitters laser, flashlight and sight correction\n"
                "## This file is watched live; changes apply within about 250 ms. A value out of its range keeps every\n"
                "## setting at its last valid value until it is fixed. Each option has its help above it.\n"
                "## Your own notes are kept when they start with a single # on the lines above an option.\n",
                {} },
            definitions(), settings::LegacyIni{ { directory / "ROCK_Emitters.ini" }, legacy.keys });
    }

    bool EmitterConfig::isOption(const std::string_view key) noexcept
    {
        return std::ranges::any_of(kOptions, [key](const Option& option) { return key == option.key; });
    }

    std::optional<EmitterSettings> EmitterConfig::fromStore(const RPS::Settings::Store& store, std::string& error) noexcept
    {
        static const PreviewValues none;
        return fromStore(store, none, error);
    }

    std::optional<EmitterSettings> EmitterConfig::fromStore(const RPS::Settings::Store& store, const PreviewValues& previews,
        std::string& error) noexcept
    {
        try {
            EmitterSettings result{};
            for (const auto& option : kOptions) {
                const auto* setting = store.find(kTable, option.key);
                if (!setting) {
                    error = std::format("{} is not declared", option.key);
                    return std::nullopt;
                }
                const auto preview = previews.find(std::string_view(option.key));
                const std::string_view value = preview != previews.end() ? preview->second : setting->value;
                switch (option.kind) {
                case Kind::Toggle:
                    result.*option.toggle = value == "true";
                    break;
                case Kind::Number: {
                    float parsed{};
                    const auto read = std::from_chars(value.data(), value.data() + value.size(), parsed);
                    if (read.ec != std::errc{} || !std::isfinite(parsed) || parsed < option.minimum || parsed > option.maximum) {
                        error = std::format("{} = {} is outside {} to {}", option.key, value, numberText(option.minimum),
                            numberText(option.maximum));
                        return std::nullopt;
                    }
                    result.*option.number = parsed;
                    break;
                }
                case Kind::Color: {
                    const auto color = laser_appearance::parse(value);
                    if (!color) {
                        error = std::format("LaserColor = {} is not Red, Green or Purple", value);
                        return std::nullopt;
                    }
                    result.laserColor = *color;
                    break;
                }
                }
            }
            if (result.dotNearEmissionScale < result.dotEmissionScale) {
                error = "DotNearEmissionScale must be greater than or equal to DotEmissionScale";
                return std::nullopt;
            }
            return result;
        } catch (const std::exception& exception) {
            error = exception.what();
            return std::nullopt;
        }
    }

}
