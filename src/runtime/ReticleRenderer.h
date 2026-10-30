#pragma once

#include "runtime/ReticlePolicy.h"
#include "runtime/ReticleFramePublication.h"

#include <array>
#include <cstdint>

namespace RE { class NiNode; class BSGeometry; }

namespace rock_emitters
{
    // One weapon slot's aim this frame. Each corrected sight takes the aim of
    // the slot whose attachment holds it. generation names the slot's weapon
    // (0 without one); a sight whose slot is not aimed this frame stays native.
    struct ReticleAim
    {
        std::uint64_t generation{};
        bool aimed{};
        reticle_policy::Target target{};
        reticle_policy::Vec3 boreDirection{};
    };
    using ReticleAims = std::array<ReticleAim, 2>;


    // One process-lifetime service. Startup compiles shaders and installs the
    // guarded native draw call hooks. The ROCK callback publishes values only;
    // rendering borrows scene objects solely within their engine draw call.
    class ReticleRenderer final
    {
    public:
        static bool start() noexcept;
        static RE::NiNode* firstPersonRoot() noexcept;
        static bool isEffectShape(RE::BSGeometry*) noexcept;
        static void setStereoDiagnostics(bool enabled) noexcept;
        [[nodiscard]] static ReticleFramePublication beginFrame() noexcept;
        static void publish(ReticleFramePublication& frame, const ReticleAims& aims,
            bool visibilityAssist, float brightness, bool stereoDiagnostics) noexcept;
        static void clear() noexcept;
        static void report() noexcept;
    };
}
