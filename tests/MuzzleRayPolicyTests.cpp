#include "runtime/MuzzleRayPolicy.h"

#include <cmath>
#include <iostream>
#include <limits>

namespace
{
    [[nodiscard]] bool near(
        const float left,
        const float right,
        const float epsilon = 1.0e-5f)
    {
        return std::abs(left - right) <= epsilon;
    }

    void expect(
        const bool condition,
        const char* message,
        bool& ok)
    {
        if (!condition) {
            std::cerr << message << '\n';
            ok = false;
        }
    }
}

int main()
{
    using namespace rock_emitters::muzzle_ray_policy;

    bool ok = true;
    MuzzleRay ray{};
    expect(
        buildMuzzleRay(
            { 10.0f, 20.0f, 30.0f },
            { 0.0f, 3.0f, 4.0f },
            4096.0f,
            ray),
        "A finite muzzle and nonzero direction must build a ray.",
        ok);
    expect(
        near(ray.visualOrigin.x, 10.0f) &&
            near(ray.visualOrigin.y, 20.0f) &&
            near(ray.visualOrigin.z, 30.0f),
        "The ray must retain the exact projectile-node origin.",
        ok);
    expect(
        near(ray.direction.x, 0.0f) &&
            near(ray.direction.y, 0.6f) &&
            near(ray.direction.z, 0.8f),
        "The muzzle direction must be normalized defensively.",
        ok);
    expect(
        near(ray.maximumEnd.x, 10.0f) &&
            near(ray.maximumEnd.y, 2477.6f, 0.001f) &&
            near(ray.maximumEnd.z, 3306.8f, 0.001f) &&
            near(ray.maximumDistanceGame, 4096.0f),
        "The maximum endpoint must remain exactly 4096 game units from the muzzle.",
        ok);

    expect(
        !buildMuzzleRay(
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f },
            4096.0f,
            ray),
        "A zero firing direction must fail closed.",
        ok);
    expect(
        !buildMuzzleRay(
            {
                std::numeric_limits<float>::quiet_NaN(),
                0.0f,
                0.0f,
            },
            { 0.0f, 1.0f, 0.0f },
            4096.0f,
            ray),
        "A non-finite muzzle origin must fail closed.",
        ok);
    expect(
        !buildMuzzleRay(
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f },
            0.0f,
            ray),
        "A non-positive ray distance must fail closed.",
        ok);

    return ok ? 0 : 1;
}
