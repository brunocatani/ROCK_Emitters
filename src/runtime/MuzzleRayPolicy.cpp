#include "runtime/MuzzleRayPolicy.h"

#include <cmath>

namespace rock_emitters::muzzle_ray_policy
{
    namespace
    {
        [[nodiscard]] bool finiteVector(const Vec3& value) noexcept
        {
            return std::isfinite(value.x) &&
                   std::isfinite(value.y) &&
                   std::isfinite(value.z);
        }
    }

    bool tryNormalize(
        const Vec3& input,
        Vec3& output) noexcept
    {
        const float lengthSquared =
            input.x * input.x +
            input.y * input.y +
            input.z * input.z;
        if (!finiteVector(input) ||
            !std::isfinite(lengthSquared) ||
            lengthSquared <= 1.0e-8f) {
            output = {};
            return false;
        }

        const float inverseLength = 1.0f / std::sqrt(lengthSquared);
        output = {
            input.x * inverseLength,
            input.y * inverseLength,
            input.z * inverseLength,
        };
        return finiteVector(output);
    }

    bool buildMuzzleRay(
        const Vec3& origin,
        const Vec3& direction,
        const float maximumDistanceGame,
        MuzzleRay& output) noexcept
    {
        output = {};
        if (!finiteVector(origin) ||
            !std::isfinite(maximumDistanceGame) ||
            maximumDistanceGame <= 0.0f) {
            return false;
        }

        Vec3 normalizedDirection{};
        if (!tryNormalize(direction, normalizedDirection)) {
            return false;
        }

        output.visualOrigin = origin;
        output.direction = normalizedDirection;
        output.maximumDistanceGame = maximumDistanceGame;
        output.maximumEnd = {
            origin.x + normalizedDirection.x * maximumDistanceGame,
            origin.y + normalizedDirection.y * maximumDistanceGame,
            origin.z + normalizedDirection.z * maximumDistanceGame,
        };
        return finiteVector(output.maximumEnd);
    }
}
