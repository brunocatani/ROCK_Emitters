#include "runtime/LaserPolicy.h"

#include <cmath>

namespace rock_emitters::laser_policy
{
    std::uint64_t hashSourceName(
        const std::string_view sourceName) noexcept
    {
        constexpr std::uint64_t offsetBasis = 14695981039346656037ull;
        constexpr std::uint64_t prime = 1099511628211ull;
        std::uint64_t hash = offsetBasis;
        for (const char character : sourceName) {
            auto value = static_cast<unsigned char>(character);
            if (value >= static_cast<unsigned char>('A') &&
                value <= static_cast<unsigned char>('Z')) {
                value = static_cast<unsigned char>(
                    value - static_cast<unsigned char>('A') +
                    static_cast<unsigned char>('a'));
            }
            hash ^= value;
            hash *= prime;
        }
        return sourceName.empty() ? 0 : hash;
    }

    ModuleKey makeModuleKey(const EmitterIdentity& identity) noexcept
    {
        if (identity.omodFormId != 0) {
            return {
                IdentityKind::Omod,
                identity.omodFormId,
            };
        }
        if (identity.attachPointFormId != 0) {
            return {
                IdentityKind::AttachPoint,
                identity.attachPointFormId,
            };
        }
        if (identity.addOnNodeValue != 0) {
            return {
                IdentityKind::AddOnNode,
                identity.addOnNodeValue,
            };
        }
        if (const auto sourceNameHash =
                hashSourceName(identity.sourceName);
            sourceNameHash != 0) {
            return {
                IdentityKind::SourceName,
                sourceNameHash,
            };
        }
        return {
            IdentityKind::StableRow,
            static_cast<std::uint64_t>(identity.stableRow) + 1,
        };
    }

    int selectModuleForGrip(
        const std::span<const ModuleIdentity> modules,
        const std::uint32_t gripOmodFormId,
        const std::uint32_t gripAttachPointFormId) noexcept
    {
        const auto findUnique = [&modules](auto predicate) {
            int match = -1;
            for (std::size_t index = 0; index < modules.size(); ++index) {
                if (!predicate(modules[index])) {
                    continue;
                }
                if (match >= 0) {
                    return -1;
                }
                match = static_cast<int>(index);
            }
            return match;
        };

        if (gripOmodFormId != 0) {
            const int omodMatch = findUnique(
                [gripOmodFormId](const ModuleIdentity& module) {
                    return module.omodFormId == gripOmodFormId;
                });
            if (omodMatch >= 0) {
                return omodMatch;
            }
        }
        if (gripAttachPointFormId != 0) {
            const int attachMatch = findUnique(
                [gripAttachPointFormId](
                    const ModuleIdentity& module) {
                    return module.attachPointFormId ==
                           gripAttachPointFormId;
                });
            if (attachMatch >= 0) {
                return attachMatch;
            }
        }
        return modules.size() == 1 ? 0 : -1;
    }

    Vec3 transformPoint(
        const Transform& parentWorld,
        const Vec3& parentLocalPoint) noexcept
    {
        const float scale = parentWorld.scale;
        return {
            parentWorld.translate[0] +
                (parentWorld.rotate[0] * parentLocalPoint.x +
                    parentWorld.rotate[3] * parentLocalPoint.y +
                    parentWorld.rotate[6] * parentLocalPoint.z) *
                    scale,
            parentWorld.translate[1] +
                (parentWorld.rotate[1] * parentLocalPoint.x +
                    parentWorld.rotate[4] * parentLocalPoint.y +
                    parentWorld.rotate[7] * parentLocalPoint.z) *
                    scale,
            parentWorld.translate[2] +
                (parentWorld.rotate[2] * parentLocalPoint.x +
                    parentWorld.rotate[5] * parentLocalPoint.y +
                    parentWorld.rotate[8] * parentLocalPoint.z) *
                    scale,
        };
    }

    bool transformDirection(
        const Transform& parentWorld,
        const Vec3& parentLocalDirection,
        Vec3& outWorldDirection) noexcept
    {
        const Vec3 rotated{
            parentWorld.rotate[0] * parentLocalDirection.x +
                parentWorld.rotate[3] * parentLocalDirection.y +
                parentWorld.rotate[6] * parentLocalDirection.z,
            parentWorld.rotate[1] * parentLocalDirection.x +
                parentWorld.rotate[4] * parentLocalDirection.y +
                parentWorld.rotate[7] * parentLocalDirection.z,
            parentWorld.rotate[2] * parentLocalDirection.x +
                parentWorld.rotate[5] * parentLocalDirection.y +
                parentWorld.rotate[8] * parentLocalDirection.z,
        };
        return tryNormalize(rotated, outWorldDirection);
    }

    bool tryNormalize(
        const Vec3& input,
        Vec3& output) noexcept
    {
        const float lengthSquared =
            input.x * input.x +
            input.y * input.y +
            input.z * input.z;
        if (!std::isfinite(input.x) ||
            !std::isfinite(input.y) ||
            !std::isfinite(input.z) ||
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
        return true;
    }

    bool TriggerLatch::update(
        const bool eligible,
        const bool available,
        const bool held) noexcept
    {
        if (!eligible || !available) {
            reset();
            return false;
        }
        if (!held) {
            _wasHeld = false;
            _armed = true;
            return false;
        }

        const bool risingEdge = !_wasHeld;
        _wasHeld = true;
        if (!risingEdge || !_armed) {
            return false;
        }
        _armed = false;
        return true;
    }

    void TriggerLatch::reset() noexcept
    {
        _armed = false;
        _wasHeld = false;
    }
}
