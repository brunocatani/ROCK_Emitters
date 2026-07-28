#include "runtime/LaserPolicy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <span>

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
    using namespace rock_emitters::laser_policy;

    bool ok = true;

    const auto omodKey = makeModuleKey({
        .omodFormId = 0x123,
        .attachPointFormId = 0x456,
        .addOnNodeValue = 7,
        .sourceName = "LaserBeam",
        .stableRow = 3,
    });
    expect(
        omodKey.kind == IdentityKind::Omod &&
            omodKey.value == 0x123,
        "OMOD must be the strongest module identity.",
        ok);

    const auto attachKey = makeModuleKey({
        .attachPointFormId = 0x456,
        .addOnNodeValue = 7,
        .sourceName = "LaserBeam",
        .stableRow = 3,
    });
    expect(
        attachKey.kind == IdentityKind::AttachPoint &&
            attachKey.value == 0x456,
        "Attach point must precede marker/name fallback.",
        ok);
    expect(
        hashSourceName("LaserBeam") ==
            hashSourceName("laserbeam"),
        "Source-name fallback must be ASCII case-insensitive.",
        ok);
    const auto rowKey = makeModuleKey({
        .stableRow = 3,
    });
    expect(
        rowKey.kind == IdentityKind::StableRow &&
            rowKey.value == 4,
        "Anonymous emitters must receive a nonzero stable-row key.",
        ok);

    const std::array modules{
        ModuleIdentity{
            .key = { IdentityKind::Omod, 0x100 },
            .omodFormId = 0x100,
            .attachPointFormId = 0x10,
        },
        ModuleIdentity{
            .key = { IdentityKind::Omod, 0x200 },
            .omodFormId = 0x200,
            .attachPointFormId = 0x20,
        },
    };
    expect(
        selectModuleForGrip(modules, 0x200, 0) == 1,
        "Grip matching must prefer exact OMOD identity.",
        ok);
    expect(
        selectModuleForGrip(modules, 0, 0x10) == 0,
        "Grip matching must fall back to exact attach-point identity.",
        ok);
    expect(
        selectModuleForGrip(modules, 0, 0) == -1,
        "Ambiguous lasers must not use the unique-module fallback.",
        ok);
    expect(
        selectModuleForGrip(
            std::span<const ModuleIdentity>(
                modules.data(),
                1),
            0,
            0) == 0,
        "Exactly one laser may use the bounded unique fallback.",
        ok);

    Transform transform{};
    const std::array rotation{
        1.0f, 2.0f, 3.0f,
        4.0f, 5.0f, 6.0f,
        7.0f, 8.0f, 9.0f,
    };
    std::copy(
        rotation.begin(),
        rotation.end(),
        std::begin(transform.rotate));
    transform.translate[0] = 1.0f;
    transform.translate[1] = 2.0f;
    transform.translate[2] = 3.0f;
    transform.scale = 2.0f;
    const auto transformed =
        transformPoint(transform, { 1.0f, 2.0f, 3.0f });
    expect(
        near(transformed.x, 61.0f) &&
            near(transformed.y, 74.0f) &&
            near(transformed.z, 87.0f),
        "Provider transforms must use ROCK's transpose-basis convention.",
        ok);

    Transform identity{};
    identity.rotate[0] = 1.0f;
    identity.rotate[4] = 1.0f;
    identity.rotate[8] = 1.0f;
    Vec3 normalized{};
    expect(
        transformDirection(
            identity,
            { 0.0f, 3.0f, 4.0f },
            normalized) &&
            near(normalized.x, 0.0f) &&
            near(normalized.y, 0.6f) &&
            near(normalized.z, 0.8f),
        "Emitter direction must be normalized after world rotation.",
        ok);
    expect(
        !tryNormalize(
            {
                std::numeric_limits<float>::quiet_NaN(),
                0.0f,
                0.0f,
            },
            normalized),
        "Non-finite directions must fail closed.",
        ok);

    TriggerLatch trigger{};
    expect(
        !trigger.update(true, true, true) &&
            !trigger.armed(),
        "A trigger already held when the part is grabbed must not toggle.",
        ok);
    expect(
        !trigger.update(true, true, false) &&
            trigger.armed(),
        "An observed release must arm the trigger.",
        ok);
    expect(
        trigger.update(true, true, true),
        "The first armed rising edge must toggle.",
        ok);
    expect(
        !trigger.update(true, true, true),
        "A held trigger must not repeatedly toggle.",
        ok);
    expect(
        !trigger.update(true, true, false) &&
            trigger.update(true, true, true),
        "A new release/press cycle must toggle again.",
        ok);
    expect(
        !trigger.update(false, true, true) &&
            !trigger.armed(),
        "Losing the eligible grip must disarm input.",
        ok);

    return ok ? 0 : 1;
}
