#pragma once

#include "runtime/ReticlePolicy.h"
#include "runtime/ReticleFramePublication.h"

#include <cstdint>

namespace RE { class NiNode; class BSGeometry; }

namespace rock_emitters
{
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
        static void publish(ReticleFramePublication& frame, std::uint64_t weaponGeneration,
            const reticle_policy::Target& target, const reticle_policy::Vec3& boreDirection,
            bool visibilityAssist, float brightness, bool stereoDiagnostics) noexcept;
        static void clear() noexcept;
        static void report() noexcept;
    };
}
