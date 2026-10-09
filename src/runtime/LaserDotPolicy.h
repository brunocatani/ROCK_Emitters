#pragma once

#include "runtime/MuzzleRayPolicy.h"

namespace rock_emitters::laser_dot_policy
{
    using muzzle_ray_policy::Vec3;

    struct LaserDotPose
    {
        Vec3 centerGame{};
        Vec3 normal{};
        Vec3 tangentX{};
        Vec3 tangentY{};
        float configuredRadiusGame{ 0.0f };
        float renderRadiusGame{ 0.0f };
    };

    [[nodiscard]] bool resolveDistanceEmissionScale(
        float hitDistanceGame,
        float farEmissionScale,
        float nearEmissionScale,
        float& outEmissionScale) noexcept;

    [[nodiscard]] bool buildLaserDotPose(
        const Vec3& hitPointGame,
        const Vec3& hitNormalGame,
        const Vec3& incomingDirectionGame,
        float hitDistanceGame,
        float radiusGame,
        float surfaceOffsetGame,
        LaserDotPose& outPose) noexcept;
}
