#include "runtime/LaserDotPolicy.h"

#include <algorithm>
#include <cmath>

namespace rock_emitters::laser_dot_policy
{
    namespace
    {
        constexpr float kReferenceDotRadiusGame = 0.55f;
        constexpr float kNearEmissionDistanceGame = 150.0f;
        constexpr float kFullEmissionDistanceGame = 650.0f;
        constexpr float kMinimumEmissionScale = 1.0f;
        constexpr float kMaximumEmissionScale = 50.0f;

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

        [[nodiscard]] Vec3 cross(
            const Vec3& left,
            const Vec3& right) noexcept
        {
            return {
                left.y * right.z - left.z * right.y,
                left.z * right.x - left.x * right.z,
                left.x * right.y - left.y * right.x,
            };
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

        [[nodiscard]] float emissionScaleFor(
            const float hitDistanceGame,
            const float radiusGame) noexcept
        {
            const float radiusAdjustedDistance =
                hitDistanceGame *
                (kReferenceDotRadiusGame / radiusGame);
            if (!std::isfinite(radiusAdjustedDistance)) {
                return kMaximumEmissionScale;
            }

            const float normalizedDistance = std::clamp(
                (radiusAdjustedDistance -
                    kNearEmissionDistanceGame) /
                    (kFullEmissionDistanceGame -
                        kNearEmissionDistanceGame),
                0.0f,
                1.0f);
            return kMinimumEmissionScale +
                   (kMaximumEmissionScale -
                       kMinimumEmissionScale) *
                       normalizedDistance *
                       normalizedDistance;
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

        const Vec3 reference =
            std::abs(normal.z) < 0.9f ?
                Vec3{ 0.0f, 0.0f, 1.0f } :
                Vec3{ 0.0f, 1.0f, 0.0f };
        Vec3 tangentX{};
        if (!normalize(cross(reference, normal), tangentX)) {
            return false;
        }
        Vec3 tangentY{};
        if (!normalize(cross(normal, tangentX), tangentY)) {
            return false;
        }

        const Vec3 center{
            hitPointGame.x + normal.x * surfaceOffsetGame,
            hitPointGame.y + normal.y * surfaceOffsetGame,
            hitPointGame.z + normal.z * surfaceOffsetGame,
        };
        if (!finiteVector(center)) {
            return false;
        }

        outPose = {
            .centerGame = center,
            .tangentX = tangentX,
            .tangentY = tangentY,
            .normal = normal,
            .radiusGame = radiusGame,
            .emissionScale = emissionScaleFor(
                hitDistanceGame,
                radiusGame),
        };
        return true;
    }
}
