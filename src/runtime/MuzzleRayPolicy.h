#pragma once

namespace rock_emitters::muzzle_ray_policy
{
    struct Vec3
    {
        float x{ 0.0f };
        float y{ 0.0f };
        float z{ 0.0f };
    };

    struct MuzzleRay
    {
        Vec3 visualOrigin{};
        Vec3 direction{};
        Vec3 maximumEnd{};
        float maximumDistanceGame{ 0.0f };
    };

    [[nodiscard]] bool tryNormalize(
        const Vec3& input,
        Vec3& output) noexcept;

    [[nodiscard]] bool buildMuzzleRay(
        const Vec3& origin,
        const Vec3& direction,
        float maximumDistanceGame,
        MuzzleRay& output) noexcept;
}
