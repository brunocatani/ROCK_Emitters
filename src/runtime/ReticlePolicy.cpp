#include "runtime/ReticlePolicy.h"

#include <cmath>

namespace rock_emitters::reticle_policy
{
    namespace
    {
        Vec3 subtract(const Vec3& a, const Vec3& b) noexcept
        {
            return { a.x - b.x, a.y - b.y, a.z - b.z };
        }

        float dot(const Vec3& a, const Vec3& b) noexcept
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        Vec3 cross(const Vec3& a, const Vec3& b) noexcept
        {
            return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x };
        }
    }

    bool buildEyeAim(const Vec3& eye, const Vec3& lensCenter,
        const Vec3& lensForward, const Vec3& lensRight,
        const Target& target, EyeAim& out) noexcept
    {
        out = {};
        Vec3 forward{}, right{}, normal{};
        if (!muzzle_ray_policy::tryNormalize(lensForward, normal) ||
            !muzzle_ray_policy::tryNormalize(lensRight, right) ||
            !muzzle_ray_policy::tryNormalize(target.hit ?
                subtract(target.pointOrDirection, eye) : target.pointOrDirection,
                forward)) {
            return false;
        }
        const float lensDistance = dot(subtract(lensCenter, eye), normal);
        const float facing = dot(forward, normal);
        if (!std::isfinite(lensDistance) || lensDistance <= 1.0e-4f ||
            !std::isfinite(facing) || facing <= 1.0e-4f) {
            return false;
        }
        if (target.hit && dot(subtract(target.pointOrDirection, lensCenter), normal) <= 1.0e-4f) {
            return false;
        }
        const float along = dot(right, forward);
        if (!muzzle_ray_policy::tryNormalize({ right.x - along * forward.x,
                right.y - along * forward.y, right.z - along * forward.z }, right)) {
            return false;
        }
        Vec3 up{};
        if (!muzzle_ray_policy::tryNormalize(cross(right, forward), up)) {
            return false;
        }
        out = { eye, forward, right, up };
        return true;
    }

    bool projectUv(const EyeAim& aim, const Vec3& surface,
        const float halfAngleTangent, float& u, float& v) noexcept
    {
        u = v = 0.0f;
        if (!std::isfinite(halfAngleTangent) || halfAngleTangent <= 0.0f) {
            return false;
        }
        const auto ray = subtract(surface, aim.eye);
        const float denominator = dot(ray, aim.forward) * (2.0f * halfAngleTangent);
        if (!std::isfinite(denominator) || denominator <= 1.0e-6f) {
            return false;
        }
        u = 0.5f + dot(ray, aim.right) / denominator;
        v = 0.5f - dot(ray, aim.up) / denominator;
        return std::isfinite(u) && std::isfinite(v) &&
            u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f;
    }
}
