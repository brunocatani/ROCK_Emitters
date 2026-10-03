#pragma once

#include "runtime/MuzzleRayPolicy.h"

namespace rock_emitters::reticle_policy
{
    using Vec3 = muzzle_ray_policy::Vec3;

    struct Target
    {
        Vec3 pointOrDirection{};
        bool hit{ false };
    };

    struct EyeAim
    {
        Vec3 eye{};
        Vec3 forward{};
        Vec3 right{};
        Vec3 up{};
    };

    // A hit before the lens has no through-lens solution. A successful miss
    // uses parallel bore-direction rays, rather than inventing a target range.
    [[nodiscard]] bool buildEyeAim(const Vec3& eye, const Vec3& lensCenter,
        const Vec3& lensForward, const Vec3& lensRight,
        const Target& target, EyeAim& out) noexcept;

    // CPU counterpart of the angular texture projection in ReticleShaders.h.
    // The actual glass triangles and the native scene depth clip the footprint.
    [[nodiscard]] bool projectUv(const EyeAim& aim, const Vec3& surface,
        float halfAngleTangent, float& u, float& v) noexcept;
}
