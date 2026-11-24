// The Mods Config FO4 VR page (data/mod/ModsConfigFO4/Config/ROCK_Emitters/spec.json)
// against ROCK_Emitters.toml's loader: every [Main] option is on the page once
// (or deliberately left out), with the loader's type and compiled default; each
// slider's ends are what the loader accepts, one step past them it refuses; the
// laser color offers exactly the colors the loader reads. Slider values go
// through the preview overlay, as Mods Config's live preview sends them.
#include "runtime/EmitterConfig.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace settings = RPS::Settings;
    using nlohmann::json;
    using rock_emitters::EmitterConfig;

    // [Main] options the page does not show.
    constexpr std::array<std::string_view, 0> kLeftOut{};

    void require(bool condition, const std::string& message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    bool nearlyEqual(double left, double right)
    {
        return std::abs(left - right) <= 1e-6 * (std::max)({ 1.0, std::abs(left), std::abs(right) });
    }

    void collectSettings(const json& node, std::vector<const json*>& rows)
    {
        if (node.is_array()) {
            for (const auto& item : node)
                collectSettings(item, rows);
            return;
        }
        if (!node.is_object())
            return;
        if (node.contains("storage"))
            rows.push_back(&node);
        for (const char* child : { "content", "pages" }) {
            if (node.contains(child))
                collectSettings(node.at(child), rows);
        }
    }

    std::string_view specType(settings::ValueType type)
    {
        switch (type) {
        case settings::ValueType::Boolean: return "bool";
        case settings::ValueType::Float: return "float";
        case settings::ValueType::String: return "string";
        default: return "";
        }
    }

    /**
     * Whether the loader takes a value of one option, as a preview over the defaults; the emission option it does
     * not test is moved out of the way of "near is never below far".
     */
    bool accepts(const settings::Store& store, const std::string& key, float value)
    {
        EmitterConfig::PreviewValues previews{ { key, std::format("{}", value) } };
        if (key == "DotEmissionScale")
            previews["DotNearEmissionScale"] = "128";
        else if (key == "DotNearEmissionScale")
            previews["DotEmissionScale"] = "1";
        std::string error;
        return EmitterConfig::fromStore(store, previews, error).has_value();
    }
}

int main()
{
    try {
        const fs::path root(ROCK_EMITTERS_MODS_CONFIG_TEST_DIR);
        std::error_code ignored;
        fs::remove_all(root, ignored);
        fs::create_directories(root);
        auto store = EmitterConfig::makeStore(root);
        store->load(true);

        std::ifstream input(ROCK_EMITTERS_MODS_CONFIG_SPEC, std::ios::binary);
        require(input.good(), "cannot read the spec");
        const json spec = json::parse(std::string(std::istreambuf_iterator<char>(input), {}));
        require(spec.value("modName", "") == "ROCK_Emitters", "the spec's modName is not ROCK_Emitters");
        const auto& plugins = spec.at("f4sePluginRequirements");
        require(std::find(plugins.begin(), plugins.end(), json("ROCK_Emitters")) != plugins.end(),
            "f4sePluginRequirements does not name ROCK_Emitters");
        const auto& file = spec.at("files").at(spec.value("defaultFile", ""));
        require(file.value("format", "") == "toml" && file.value("root", "") == "myGames" &&
                    file.value("path", "") == std::format("Mods_Config/ROCK_Emitters/{}", EmitterConfig::kFileName),
            "the spec's default file is not ROCK_Emitters.toml under My Games");

        std::vector<const json*> rows;
        collectSettings(spec.at("content"), rows);
        collectSettings(spec.at("pages"), rows);

        const auto definitions = EmitterConfig::definitions();
        std::set<std::string> shown;
        for (const auto* row : rows) {
            const auto& path = row->at("storage").at("path");
            require(path.is_array() && path.size() == 2 && path[0].get<std::string>() == EmitterConfig::kTable,
                std::format("a setting is not a [Main] key: {}", row->at("storage").dump()));
            const auto key = path[1].get<std::string>();
            require(shown.insert(key).second, std::format("{} is on the page twice", key));
            const auto definition = std::ranges::find(definitions, key, &settings::Definition::key);
            require(definition != definitions.end(), std::format("{} is not an option ROCK Emitters reads", key));

            const auto type = specType(definition->type);
            require(row->value("valueType", "") == type, std::format("{} is not valueType {}", key, type));
            const auto& value = row->at("default");
            const bool sameDefault = type == "bool" ? value.is_boolean() && value.get<bool>() == (definition->defaultValue == "true")
                                   : type == "float" ? value.is_number() && nearlyEqual(value.get<double>(), std::stod(definition->defaultValue))
                                                     : value.is_string() && value.get<std::string>() == definition->defaultValue;
            require(sameDefault, std::format("{} defaults to {} on the page, {} in ROCK Emitters", key, value.dump(),
                                     definition->defaultValue));

            if (row->value("type", "") == "slider") {
                const auto& options = row->at("valueOptions");
                const auto minimum = options.at("min").get<float>();
                const auto maximum = options.at("max").get<float>();
                const auto step = options.at("step").get<float>();
                require(accepts(*store, key, minimum) && accepts(*store, key, maximum),
                    std::format("{}'s slider ends are not both accepted", key));
                require(!accepts(*store, key, minimum - step) && !accepts(*store, key, maximum + step),
                    std::format("{}'s slider is narrower than the loader's range", key));
            }
            if (key == "LaserColor") {
                std::set<std::string> offered;
                for (const auto& option : row->at("valueOptions").at("options"))
                    offered.insert(option.at("value").get<std::string>());
                using rock_emitters::laser_appearance::Color;
                using rock_emitters::laser_appearance::name;
                const std::set<std::string> colors{ std::string(name(Color::Red)), std::string(name(Color::Green)),
                    std::string(name(Color::Purple)) };
                require(offered == colors, "Laser Color does not offer exactly Red, Green and Purple");
            }
        }

        for (const auto& definition : definitions) {
            require(shown.contains(definition.key) ||
                        std::ranges::find(kLeftOut, std::string_view(definition.key)) != kLeftOut.end(),
                std::format("{} is a new option: add it to the Mods Config page or to kLeftOut", definition.key));
        }
        fs::remove_all(root, ignored);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
