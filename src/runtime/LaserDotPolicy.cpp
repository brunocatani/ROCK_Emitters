#include "runtime/LaserDotPolicy.h"

#include <algorithm>
#include <cmath>

namespace rock_emitters::laser_dot_policy
{
    namespace
    {
        constexpr float kStableFootprintDistanceGame = 300.0f;

        [[nodiscard]] bool finiteVector(const Vec3& value) noexcept
        {
            return std::isfinite(value.x) &&
                   std::isfinite(value.y) &&
                   std::isfinite(value.z);
        }

        [[nodiscard]] float dot(
            const Vec3& left,
            const Vec3& right) noexcept
        {
            return left.x * right.x +
                   left.y * right.y +
                   left.z * right.z;
        }

        [[nodiscard]] bool normalize(
            const Vec3& value,
            Vec3& out) noexcept
        {
            if (!finiteVector(value)) {
                return false;
            }
            const float lengthSquared = dot(value, value);
            if (!std::isfinite(lengthSquared) ||
                lengthSquared <= 1.0e-8f) {
                return false;
            }
            const float inverseLength =
                1.0f / std::sqrt(lengthSquared);
            out = {
                value.x * inverseLength,
                value.y * inverseLength,
                value.z * inverseLength,
            };
            return finiteVector(out);
        }

        [[nodiscard]] float renderRadiusFor(
            const float hitDistanceGame,
            const float radiusGame) noexcept
        {
            /*
             * Below three hundred game units the INI radius remains the
             * literal world-space radius. Beyond that point, linear
             * distance scaling prevents the projected marker from collapsing
             * into unstable subpixel coverage. Unlike HDR amplification, this
             * preserves a small angular footprint without feeding a large
             * halo into the bloom pass.
             */
            const float distanceScale = std::max(
                1.0f,
                hitDistanceGame /
                    kStableFootprintDistanceGame);
            return radiusGame * distanceScale;
        }
    }

    bool buildLaserDotPose(
        const Vec3& hitPointGame,
        const Vec3& hitNormalGame,
        const Vec3& incomingDirectionGame,
        const float hitDistanceGame,
        const float radiusGame,
        const float surfaceOffsetGame,
        LaserDotPose& outPose) noexcept
    {
        outPose = {};
        if (!finiteVector(hitPointGame) ||
            !std::isfinite(hitDistanceGame) ||
            !std::isfinite(radiusGame) ||
            !std::isfinite(surfaceOffsetGame) ||
            hitDistanceGame < 0.0f ||
            radiusGame <= 0.0f ||
            surfaceOffsetGame < 0.0f) {
            return false;
        }

        Vec3 incoming{};
        if (!normalize(incomingDirectionGame, incoming)) {
            return false;
        }

        Vec3 normal{};
        if (!normalize(hitNormalGame, normal)) {
            normal = {
                -incoming.x,
                -incoming.y,
                -incoming.z,
            };
        }
        if (dot(normal, incoming) > 0.0f) {
            normal = {
                -normal.x,
                -normal.y,
                -normal.z,
            };
        }

        const Vec3 center{
            hitPointGame.x + normal.x * surfaceOffsetGame,
            hitPointGame.y + normal.y * surfaceOffsetGame,
            hitPointGame.z + normal.z * surfaceOffsetGame,
        };
        if (!finiteVector(center)) {
            return false;
        }

        const float renderRadiusGame =
            renderRadiusFor(hitDistanceGame, radiusGame);
        if (!std::isfinite(renderRadiusGame) ||
            renderRadiusGame <= 0.0f) {
            return false;
        }

        outPose = {
            .centerGame = center,
            .normal = normal,
            .configuredRadiusGame = radiusGame,
            .renderRadiusGame = renderRadiusGame,
        };
        return true;
    }
}
