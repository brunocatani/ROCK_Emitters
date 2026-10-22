#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace rock_emitters::reticle_draw_hook
{
    // 1.2.72 native shared draw entry, verified from the unpacked executable
    // and raw disassembly: four whole pushes occupy SIX bytes (REX prefix on
    // push rbp). Resume before lea rbp,[rsp-0x3f]; no RIP-relative instruction
    // is relocated. A five-byte overwrite would split push r14.
    inline constexpr std::array<std::uint8_t, 18> entrySignature{
        0x40, 0x55, 0x56, 0x57, 0x41, 0x56,
        0x48, 0x8D, 0x6C, 0x24, 0xC1,
        0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00
    };
    inline constexpr std::size_t displacedBytes = 6;

    struct Entry
    {
        bool valid{};
        std::uintptr_t detour{}; // existing hook to chain through, or 0 for the native prologue
    };

    // DynamicBottleLiquids' MinHook detour replaces the six-byte prologue with
    // E9 rel32; byte 5 keeps its native value or a NOP, and the foreign
    // trampoline resumes at +6. Chaining through that target keeps the foreign
    // hook running, and our six-byte branch then replaces only bytes it already
    // owns. The native tail from +6 proves nothing else was overwritten.
    template<class Read, class Executable>
    [[nodiscard]] Entry inspect(std::uintptr_t address, Read read, Executable executable) noexcept
    {
        std::array<std::uint8_t, entrySignature.size()> bytes{};
        if (!read(address, bytes.data(), bytes.size()) || !executable(address)) return {};
        if (bytes == entrySignature) return { true, 0 };
        if (bytes[0] != 0xE9 || (bytes[5] != entrySignature[5] && bytes[5] != 0x90) ||
            !std::equal(bytes.begin() + displacedBytes, bytes.end(), entrySignature.begin() + displacedBytes)) return {};
        std::int32_t displacement{};
        std::memcpy(&displacement, bytes.data() + 1, sizeof(displacement));
        const auto target = address + 5 + displacement;
        if ((target >= address && target < address + bytes.size()) || !executable(target)) return {};
        return { true, target };
    }

    // Cached-batch dispatch starts with one complete five-byte shadow-space
    // save. The native body resumes at push rbp; no relative operand moves.
    inline constexpr std::array<std::uint8_t, 18> batchEntrySignature{
        0x48,0x89,0x5C,0x24,0x20, 0x55,0x41,0x54,0x41,0x55,
        0x41,0x56,0x41,0x57,0x48,0x83,0xEC,0x30
    };
    inline constexpr std::size_t batchDisplacedBytes = 5;

    [[nodiscard]] inline std::array<std::uint8_t, 19> batchOriginalThunk(
        const std::uintptr_t resume) noexcept
    {
        std::array<std::uint8_t, 19> bytes{};
        std::copy_n(batchEntrySignature.begin(), batchDisplacedBytes, bytes.begin());
        bytes[5] = 0xFF;
        bytes[6] = 0x25;
        std::memcpy(bytes.data() + 11, &resume, sizeof(resume));
        return bytes;
    }

    [[nodiscard]] inline std::array<std::uint8_t, 20> originalThunk(
        const std::uintptr_t resume) noexcept
    {
        std::array<std::uint8_t, 20> bytes{};
        std::copy_n(entrySignature.begin(), displacedBytes, bytes.begin());
        bytes[6] = 0xFF;
        bytes[7] = 0x25; // jmp qword ptr [rip+0], preserving every register
        std::memcpy(bytes.data() + 12, &resume, sizeof(resume));
        return bytes;
    }
}
