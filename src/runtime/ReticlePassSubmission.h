#pragma once

#include <cstddef>
#include <cstdint>

namespace rock_emitters::reticle_pass
{
    // FO4VR's 0x58-byte pass: constructor 0x2890350, allocation callers
    // 0x278E555/0x2890683, and dispatch 0x2891040 agree on these fields.
    // Borrowed pointers are used only during this native batch invocation.
    struct Record
    {
        std::byte prefix[8];
        void* shader;
        void* property;
        void* geometry;
        std::byte payload[0x28];
        std::uint32_t technique;
        std::byte drawState[0xC];
    };
    static_assert(sizeof(Record) == 0x58);
    static_assert(offsetof(Record, shader) == 8);
    static_assert(offsetof(Record, geometry) == 0x18);
    static_assert(offsetof(Record, technique) == 0x48);

    // The native effect technique builder uses bit 2 for a source texture.
    // Our own stereo shaders do not need its falloff/lighting permutations.
    inline constexpr std::uint32_t texturedTechnique = 4;
    enum class Result { Native, Corrected, OriginalPacket };

    template<class Native, class Correct, class KeepOriginal>
    Result submit(Record& original, Native native, Correct correct, KeepOriginal keepOriginal)
    {
        // Native returns false only before material/geometry setup and draw.
        if (native(&original)) return Result::Native;
        if (original.technique != texturedTechnique) {
            auto replacement = original;
            replacement.technique = texturedTechnique;
            // The correction-only callback must never draw this simplified
            // pass natively. A pending/failed correction keeps the old packet.
            if (correct(&replacement)) return Result::Corrected;
        }
        keepOriginal();
        return Result::OriginalPacket;
    }
}
