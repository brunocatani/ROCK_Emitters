#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace rock_emitters
{
    // The service thread owns all filesystem access. ROCK's frame callback
    // reads only the published atomic flag.
    class EmitterConfig final
    {
    public:
        void initialize() noexcept;
        void poll() noexcept;

        [[nodiscard]] bool enabled() const noexcept
        {
            return _enabled.load(std::memory_order_acquire);
        }

    private:
        struct FileStamp
        {
            std::filesystem::file_time_type writeTime{};
            std::uintmax_t size{ 0 };

            [[nodiscard]] bool operator==(const FileStamp&) const = default;
        };

        [[nodiscard]] static std::filesystem::path resolvePath() noexcept;
        [[nodiscard]] static std::optional<FileStamp> captureStamp(
            const std::filesystem::path& path) noexcept;
        [[nodiscard]] static std::optional<bool> parseEnabled(
            const std::filesystem::path& path,
            std::string& error) noexcept;
        [[nodiscard]] bool ensureDefaultFile() noexcept;
        void reload(bool initialLoad, const FileStamp& stamp) noexcept;

        std::filesystem::path _path;
        std::optional<FileStamp> _observedStamp;
        std::atomic_bool _enabled{ true };
        bool _initialized{ false };
        bool _missingFileLogged{ false };
    };
}
