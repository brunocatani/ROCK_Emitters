#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace rock_emitters::reticle_run_pass
{
    // FO4VR 1.2.72, 0x2891040. This is a CALLEE, not one of our patch sites.
    // APFLEX/MinHook replaces only the first five-byte instruction with E9.
    // Retain the native tail witness and call the entry so its hook still runs.
    inline constexpr std::array<std::uint8_t, 22> entrySignature{
        0x48,0x89,0x74,0x24,0x20, 0x88,0x54,0x24,0x10,
        0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x83,0xEC,0x20
    };
    inline constexpr std::size_t detourBytes = 5;

    struct Entry
    {
        bool valid{};
        std::uintptr_t detour{}; // diagnostic only; never substitute for the entry
    };

    template<class Read, class Executable>
    [[nodiscard]] Entry inspect(std::uintptr_t address, Read read, Executable executable) noexcept
    {
        std::array<std::uint8_t, entrySignature.size()> bytes{};
        if (!read(address, bytes.data(), bytes.size()) || !executable(address)) return {};
        if (bytes == entrySignature) return { true, 0 };
        if (bytes[0] != 0xE9 || !std::equal(bytes.begin() + detourBytes, bytes.end(),
                entrySignature.begin() + detourBytes)) return {};
        std::int32_t displacement{};
        std::memcpy(&displacement, bytes.data() + 1, sizeof(displacement));
        const auto target = address + detourBytes + displacement;
        if ((target >= address && target < address + bytes.size()) || !executable(target)) return {};
        return { true, target };
    }
}
