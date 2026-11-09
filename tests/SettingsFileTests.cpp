// ROCK_Emitters.toml contracts: the example is what the mod writes, documented
// defaults are the compiled defaults, out-of-range values reject the file, and
// ROCK_Emitters.ini of earlier versions migrates once and is deleted.
#include "runtime/EmitterConfig.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace
{
    namespace fs = std::filesystem;
    using rock_emitters::EmitterConfig;

    std::string read(const fs::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        assert(input.good());
        return { std::istreambuf_iterator<char>(input), {} };
    }
    void write(const fs::path& path, std::string_view text)
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << text;
        assert(output.good());
    }
    std::string body(std::string text)
    {
        std::erase(text, '\r');
        const auto start = text.find("\n## === ");
        assert(start != std::string::npos);
        return text.substr(start);
    }
    constexpr std::string_view kExampleHeader =
        "## ROCK_Emitters_example.toml - every option with its default and help\n"
        "## Reference only: ROCK Emitters never reads this file. The first time it starts it writes this same text as\n"
        "## ROCK_Emitters.toml in Documents\\My Games\\Fallout4VR\\Mods_Config\\ROCK_Emitters.\n";
}

int main(int argc, char** argv)
{
    assert(argc == 2 || argc == 3);
    const fs::path root(ROCK_EMITTERS_SETTINGS_TEST_DIR);
    std::error_code ignored;
    fs::remove_all(root, ignored);

    const auto fresh = root / "fresh";
    fs::create_directories(fresh);
    auto store = EmitterConfig::makeStore(fresh);
    store->load(true);
    assert(store->messages().empty());
    const auto file = fresh / "ROCK_Emitters.toml";
    const auto examples = fs::path(argv[argc - 1]);
    if (argc == 3 && std::string_view(argv[1]) == "--write-examples") {
        write(examples / "ROCK_Emitters_example.toml", std::string(kExampleHeader) + body(read(file)));
        fs::remove_all(root, ignored);
        return 0;
    }
    assert(body(read(examples / "ROCK_Emitters_example.toml")) == body(read(file)));
    std::string error;
    const auto defaults = EmitterConfig::fromStore(*store, error);
    const rock_emitters::EmitterSettings compiled{};
    assert(defaults && defaults->enabled == compiled.enabled && defaults->flashlightIntensity == compiled.flashlightIntensity &&
           defaults->dotRadiusGame == compiled.dotRadiusGame && defaults->hitLightRadiusGame == compiled.hitLightRadiusGame &&
           defaults->laserColor == compiled.laserColor && defaults->debugVisualizer == compiled.debugVisualizer);

    // A value outside its range, or near emission below far emission, rejects the file.
    write(file, "[Main]\nDotRadius = 9.0\n");
    store->load(false);
    assert(!EmitterConfig::fromStore(*store, error) && error.find("DotRadius") != std::string::npos);
    write(file, "[Main]\nDotEmissionScale = 64.0\nDotNearEmissionScale = 32.0\n");
    store->load(false);
    assert(!EmitterConfig::fromStore(*store, error));
    write(file, "[Main]\nLaserColor = 'Green'\nEnabled = false\n");
    store->load(false);
    const auto green = EmitterConfig::fromStore(*store, error);
    assert(green && !green->enabled && green->laserColor == rock_emitters::laser_appearance::Color::Green);

    // An upgrade from the INI keeps what the player changed and deletes the INI.
    const auto upgrade = root / "upgrade";
    fs::create_directories(upgrade);
    write(upgrade / "ROCK_Emitters.ini", "; ROCK Emitters laser and sight correction.\r\n[Main]\r\nbEnabled = true\r\n"
        "bLaserEnabled = false\r\nfDotRadius = 1.25\r\nsLaserColor = Purple\r\nfHitLightRadius = 96.0\r\n");
    store = EmitterConfig::makeStore(upgrade);
    store->load(true);
    assert(!fs::exists(upgrade / "ROCK_Emitters.ini"));
    const auto migrated = EmitterConfig::fromStore(*store, error);
    assert(migrated && migrated->enabled && !migrated->laserEnabled && migrated->dotRadiusGame == 1.25f &&
           migrated->laserColor == rock_emitters::laser_appearance::Color::Purple);

    fs::remove_all(root, ignored);
    return 0;
}
