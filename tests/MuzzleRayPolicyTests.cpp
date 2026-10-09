#include "runtime/LaserDotPolicy.h"
#include "runtime/LaserAppearance.h"
#include "runtime/MuzzleRayPolicy.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <utility>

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

    using rock_emitters::laser_dot_policy::LaserDotPose;
    using rock_emitters::laser_dot_policy::buildLaserDotPose;
    using rock_emitters::laser_dot_policy::
        resolveDistanceEmissionScale;

    float emissionScale = 0.0f;
    expect(
        resolveDistanceEmissionScale(
            150.0f,
            8.0f,
            16.0f,
            emissionScale) &&
            near(emissionScale, 16.0f),
        "The close dot must receive the configured near emission.",
        ok);
    expect(
        resolveDistanceEmissionScale(
            400.0f,
            8.0f,
            16.0f,
            emissionScale) &&
            near(emissionScale, 14.0f),
        "The medium dot must retain most of the bounded near boost.",
        ok);
    expect(
        resolveDistanceEmissionScale(
            650.0f,
            8.0f,
            16.0f,
            emissionScale) &&
            near(emissionScale, 8.0f) &&
            resolveDistanceEmissionScale(
                1000.0f,
                8.0f,
                16.0f,
                emissionScale) &&
            near(emissionScale, 8.0f),
        "The long-range dot must retain the existing emission exactly.",
        ok);
    expect(
        !resolveDistanceEmissionScale(
            -1.0f,
            8.0f,
            16.0f,
            emissionScale) &&
            !resolveDistanceEmissionScale(
                200.0f,
                12.0f,
                8.0f,
                emissionScale) &&
            !resolveDistanceEmissionScale(
                200.0f,
                8.0f,
                std::numeric_limits<float>::max(),
                emissionScale),
        "Invalid distance or emission bounds must fail closed.",
        ok);

    // HDR tuning must remain finite, continuous and nonincreasing with
    // distance, including values above the old 16x presentation ceiling.
    for (const auto limits : {std::pair{8.0f,16.0f},std::pair{32.0f,64.0f},std::pair{42.0f,120.0f}}) {
        float previous=limits.second;
        for(float distance=0;distance<=4096;distance+=17) {
            expect(resolveDistanceEmissionScale(distance,limits.first,limits.second,emissionScale) &&
                std::isfinite(emissionScale) && emissionScale>=limits.first && emissionScale<=previous+1e-5f,
                "Distance emission must stay bounded and continuous across near/far transitions.",ok);
            previous=emissionScale;
        }
    }
    using namespace rock_emitters::laser_appearance;
    expect(parse("Green")==Color::Green && parse("rEd")==Color::Red && parse("PURPLE")==Color::Purple &&
        !parse("gren") && !parse(""),"Live color names must accept documented values and reject typos.",ok);
    for(const auto color : {Color::Red,Color::Green,Color::Purple}) {
        const auto halo=rgb(color),core=rgb(color,0.85f);
        for(std::size_t channel=0;channel<3;++channel)
            expect(halo[channel]>=0 && core[channel]>=halo[channel] && core[channel]<=1,
                "Core whitening must preserve a finite palette without darkening a channel.",ok);
    }

    LaserDotPose dotPose{};
    expect(
        buildLaserDotPose(
            { 10.0f, 20.0f, 30.0f },
            { 0.0f, 0.0f, 2.0f },
            { 0.0f, 0.0f, -4.0f },
            150.0f,
            0.55f,
            0.05f,
            dotPose),
        "A finite hit must build a validated laser-hit marker pose.",
        ok);
    expect(
        near(dotPose.centerGame.x, 10.0f) &&
            near(dotPose.centerGame.y, 20.0f) &&
            near(dotPose.centerGame.z, 30.05f) &&
            near(dotPose.configuredRadiusGame, 0.55f) &&
            near(dotPose.renderRadiusGame, 0.55f),
        "The dot must retain its configured world radius at close range.",
        ok);
    expect(
        near(
            dotPose.normal.x * dotPose.normal.x +
                dotPose.normal.y * dotPose.normal.y +
                dotPose.normal.z * dotPose.normal.z,
            1.0f),
        "The hit normal must remain finite and normalized.",
        ok);

    expect(
        buildLaserDotPose(
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, -1.0f },
            { 0.0f, 0.0f, -1.0f },
            150.0f,
            1.0f,
            0.1f,
            dotPose) &&
            near(dotPose.normal.z, 1.0f) &&
            near(dotPose.centerGame.z, 0.1f),
        "A back-facing reported normal must flip against the incoming ray.",
        ok);
    expect(
        buildLaserDotPose(
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, -1.0f },
            150.0f,
            1.0f,
            0.1f,
            dotPose) &&
            near(dotPose.normal.z, 1.0f),
        "A missing hit normal must fall back to the reverse ray direction.",
        ok);
    expect(
        !buildLaserDotPose(
            {
                std::numeric_limits<float>::quiet_NaN(),
                0.0f,
                0.0f,
            },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, -1.0f },
            150.0f,
            1.0f,
            0.1f,
            dotPose),
        "A non-finite hit point must fail closed.",
        ok);
    expect(
        !buildLaserDotPose(
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, -1.0f },
            150.0f,
            0.0f,
            0.1f,
            dotPose) &&
            !buildLaserDotPose(
                { 0.0f, 0.0f, 0.0f },
                { 0.0f, 0.0f, 1.0f },
                { 0.0f, 0.0f, -1.0f },
                150.0f,
                1.0f,
                -0.1f,
                dotPose),
        "Non-positive radius and negative surface offset must fail closed.",
        ok);

    expect(
        buildLaserDotPose(
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, -1.0f },
            400.0f,
            0.55f,
            0.1f,
            dotPose) &&
            near(
                dotPose.renderRadiusGame,
                0.733333f,
                0.001f),
        "The dot must grow geometrically once its footprint reaches the stable-distance floor.",
        ok);
    expect(
        buildLaserDotPose(
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, -1.0f },
            650.0f,
            0.55f,
            0.1f,
            dotPose) &&
            near(
                dotPose.renderRadiusGame,
                1.191667f,
                0.001f) &&
            buildLaserDotPose(
                { 0.0f, 0.0f, 0.0f },
                { 0.0f, 0.0f, 1.0f },
                { 0.0f, 0.0f, -1.0f },
                1000.0f,
                0.55f,
                0.1f,
                dotPose) &&
            near(
                dotPose.renderRadiusGame,
                1.833333f,
                0.001f),
        "The far dot must preserve a constant angular footprint without HDR distance amplification.",
        ok);
    expect(
        !buildLaserDotPose(
            { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, -1.0f },
            std::numeric_limits<float>::quiet_NaN(),
            0.55f,
            0.1f,
            dotPose) &&
            !buildLaserDotPose(
                { 0.0f, 0.0f, 0.0f },
                { 0.0f, 0.0f, 1.0f },
                { 0.0f, 0.0f, -1.0f },
                -1.0f,
                0.55f,
                0.1f,
                dotPose),
        "Invalid hit distances must fail closed.",
        ok);

    return ok ? 0 : 1;
}
