#pragma once

#include <cstdint>
#include <span>

namespace rock_emitters::reticle_batch
{
    inline constexpr std::uint32_t maximumPackets = 4096;

    // Preserve native shader/technique group boundaries and draw order. A
    // selected pass gets its own immediate range; every other range retains
    // the native cached/uncached route. No packet or engine array is mutated.
    // Rejected input/no match emits nothing, so the caller can run the native
    // batch unchanged. Predicates must be stable for the borrowed batch.
    template<class Matches, class Emit>
    [[nodiscard]] bool route(std::span<const std::uint32_t> ends,
        std::uint32_t packetCount, Matches matches, Emit emit)
    {
        if (!packetCount || packetCount > maximumPackets || ends.empty() ||
            ends.size() > packetCount || ends.back() != packetCount) return false;
        std::uint32_t previous = 0;
        for (const auto end : ends) {
            if (end <= previous || end > packetCount) return false;
            previous = end;
        }
        bool found = false;
        for (std::uint32_t i = 0; i < packetCount; ++i) found = matches(i) || found;
        if (!found) return false;
        std::uint32_t begin = 0;
        for (const auto end : ends) {
            auto run = begin;
            for (auto i = begin; i < end; ++i) {
                if (!matches(i)) continue;
                if (run != i) emit(run, i, false);
                emit(i, i + 1, true);
                run = i + 1;
            }
            if (run != end) emit(run, end, false);
            begin = end;
        }
        return true;
    }
}
