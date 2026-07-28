#include "PCH.h"

#include "runtime/EmitterConfig.h"

#include <ShlObj.h>

#include <cctype>
#include <fstream>

namespace rock_emitters
{
    namespace
    {
        constexpr std::string_view kMainSection = "Main";
        constexpr std::uintmax_t kMaximumIniBytes = 64 * 1024;
        constexpr std::string_view kDefaultIni =
            "; ROCK Emitters universal muzzle-ray test.\n"
            "; This file is polled live; changes apply within about 250 ms.\n"
            "[Main]\n"
            "bEnabled = true\n";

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
        path /= "ROCK_Emitters_Config";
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

    std::optional<bool> EmitterConfig::parseEnabled(
        const std::filesystem::path& path,
        std::string& error) noexcept
    {
        try {
            std::ifstream input(path, std::ios::binary);
            if (!input) {
                error = "file is not readable";
                return std::nullopt;
            }

            bool enabled = true;
            bool inMain = false;
            bool mainSeen = false;
            bool enabledSeen = false;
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
                if (!equalsIgnoreCase(key, "bEnabled")) {
                    continue;
                }
                if (enabledSeen) {
                    error = "duplicate [Main] bEnabled entry";
                    return std::nullopt;
                }
                const auto value = trim(
                    std::string_view(normalized).substr(separator + 1));
                if (!parseBool(value, enabled)) {
                    error = "invalid [Main] bEnabled value";
                    return std::nullopt;
                }
                enabledSeen = true;
            }

            if (!input.eof()) {
                error = "read failed";
                return std::nullopt;
            }
            if (!mainSeen || !enabledSeen) {
                error = "[Main] must contain bEnabled exactly once";
                return std::nullopt;
            }
            return enabled;
        } catch (const std::exception& exception) {
            error = exception.what();
            return std::nullopt;
        } catch (...) {
            error = "unknown parse failure";
            return std::nullopt;
        }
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
        const auto parsed = parseEnabled(_path, error);
        if (!parsed) {
            logger::warn(
                "ROCK Emitters config {} rejected; retaining the last valid "
                "setting ({}).",
                initialLoad ? "load" : "reload",
                error);
            return;
        }

        _enabled.store(*parsed, std::memory_order_release);
        _missingFileLogged = false;
        logger::info(
            "ROCK Emitters config {}: universal muzzle ray {}.",
            initialLoad ? "loaded" : "reloaded",
            *parsed ? "enabled" : "disabled");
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
