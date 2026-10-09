#include "runtime/LaserDotPolicy.h"
#include "runtime/LaserAppearance.h"

#include <algorithm>
#include <cmath>

namespace rock_emitters::laser_dot_policy
{
    namespace
    {
        constexpr float kStableFootprintDistanceGame = 300.0f;
        constexpr float kNearEmissionDistanceGame = 150.0f;
        constexpr float kFarEmissionDistanceGame = 650.0f;
        constexpr float kMinimumEmissionScale = 1.0f;
        constexpr float kMaximumEmissionScale = laser_appearance::maximumEmission;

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
             * into unstable subpixel coverage. Marker footprint remains
             * independent of HDR emission and the environmental light radius.
             */
            const float distanceScale = std::max(
                1.0f,
                hitDistanceGame /
                    kStableFootprintDistanceGame);
            return radiusGame * distanceScale;
        }
    }

    bool resolveDistanceEmissionScale(
        const float hitDistanceGame,
        const float farEmissionScale,
        const float nearEmissionScale,
        float& outEmissionScale) noexcept
    {
        outEmissionScale = 0.0f;
        if (!std::isfinite(hitDistanceGame) ||
            !std::isfinite(farEmissionScale) ||
            !std::isfinite(nearEmissionScale) ||
            hitDistanceGame < 0.0f ||
            farEmissionScale < kMinimumEmissionScale ||
            farEmissionScale > kMaximumEmissionScale ||
            nearEmissionScale < farEmissionScale ||
            nearEmissionScale > kMaximumEmissionScale) {
            return false;
        }

        /*
         * The stable geometry already supplies the correct long-range
         * footprint. Only add HDR energy below 650 game units: the squared
         * progress keeps most of the boost through medium range, reaches the
         * configured near value by 150 units, and returns exactly to the
         * existing far value before the long-range presentation begins.
         */
        const float distanceProgress = std::clamp(
            (hitDistanceGame - kNearEmissionDistanceGame) /
                (kFarEmissionDistanceGame -
                    kNearEmissionDistanceGame),
            0.0f,
            1.0f);
        const float farWeight =
            distanceProgress * distanceProgress;
        outEmissionScale = std::clamp(
            nearEmissionScale +
                (farEmissionScale - nearEmissionScale) *
                    farWeight,
            farEmissionScale,
            nearEmissionScale);
        return std::isfinite(outEmissionScale);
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

        // A surface marker has no depth. Build a stable orthonormal plane
        // from the hit normal, including vertical and near-vertical surfaces.
        const Vec3 helper = std::abs(normal.z) < 0.9f ? Vec3{0,0,1} : Vec3{0,1,0};
        Vec3 tangentX{};
        if (!normalize({helper.y*normal.z-helper.z*normal.y,
                helper.z*normal.x-helper.x*normal.z,
                helper.x*normal.y-helper.y*normal.x},tangentX)) return false;
        const Vec3 tangentY{normal.y*tangentX.z-normal.z*tangentX.y,
            normal.z*tangentX.x-normal.x*tangentX.z,
            normal.x*tangentX.y-normal.y*tangentX.x};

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
            .tangentX = tangentX,
            .tangentY = tangentY,
            .configuredRadiusGame = radiusGame,
            .renderRadiusGame = renderRadiusGame,
        };
        return true;
    }
}
