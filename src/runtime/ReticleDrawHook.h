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
