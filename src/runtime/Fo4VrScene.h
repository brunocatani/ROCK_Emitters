#pragma once

#include "RE/Bethesda/PlayerCharacter.h"
#include "RE/NetImmerse/NiAVObject.h"
#include "RE/NetImmerse/NiNode.h"
#include "REL/Relocation.h"

#include <cmath>
#include <cstddef>

namespace rock_emitters::fo4vr_scene
{
    [[nodiscard]] inline bool finitePoint(
        const RE::NiPoint3& point) noexcept
    {
        return std::isfinite(point.x) &&
               std::isfinite(point.y) &&
               std::isfinite(point.z);
    }

    [[nodiscard]] inline bool finiteTransform(
        const RE::NiTransform& transform) noexcept
    {
        if (!finitePoint(transform.translate) ||
            !std::isfinite(transform.scale) ||
            std::abs(transform.scale) <= 1.0e-5f) {
            return false;
        }
        for (std::size_t row = 0; row < 3; ++row) {
            for (std::size_t column = 0;
                 column < 3;
                 ++column) {
                if (!std::isfinite(
                        transform.rotate.entry[row][column])) {
                    return false;
                }
            }
        }
        return true;
    }

    inline void setAppCulled(
        RE::NiAVObject* object,
        const bool appCulled) noexcept
    {
        using SetAppCulled =
            void (RE::NiAVObject::*)(bool);
        REL::RelocateVirtual<SetAppCulled>(
            0x2D,
            0x30,
            object,
            appCulled);
    }

    inline void updateWorldBound(RE::NiAVObject* object) noexcept
    {
        using UpdateWorldBound =
            void (RE::NiAVObject::*)();
        REL::RelocateVirtual<UpdateWorldBound>(
            0x33,
            0x36,
            object);
    }

    [[nodiscard]] inline RE::NiNode*
        currentPlayerWorldRoot() noexcept
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player ||
            !player->loadedData ||
            !player->loadedData->data3D) {
            return nullptr;
        }
        return player->loadedData->data3D->IsNode();
    }

    [[nodiscard]] inline RE::NiTransform worldToParentLocal(
        const RE::NiTransform& parentWorld,
        const RE::NiTransform& desiredWorld) noexcept
    {
        RE::NiTransform local{};
        const float inverseScale = 1.0f / parentWorld.scale;
        const RE::NiPoint3 offset{
            desiredWorld.translate.x -
                parentWorld.translate.x,
            desiredWorld.translate.y -
                parentWorld.translate.y,
            desiredWorld.translate.z -
                parentWorld.translate.z,
        };
        local.translate = {
            (parentWorld.rotate.entry[0][0] * offset.x +
                parentWorld.rotate.entry[0][1] * offset.y +
                parentWorld.rotate.entry[0][2] * offset.z) *
                inverseScale,
            (parentWorld.rotate.entry[1][0] * offset.x +
                parentWorld.rotate.entry[1][1] * offset.y +
                parentWorld.rotate.entry[1][2] * offset.z) *
                inverseScale,
            (parentWorld.rotate.entry[2][0] * offset.x +
                parentWorld.rotate.entry[2][1] * offset.y +
                parentWorld.rotate.entry[2][2] * offset.z) *
                inverseScale,
        };
        for (std::size_t row = 0; row < 3; ++row) {
            for (std::size_t column = 0;
                 column < 3;
                 ++column) {
                local.rotate.entry[row][column] =
                    desiredWorld.rotate.entry[row][0] *
                        parentWorld.rotate.entry[column][0] +
                    desiredWorld.rotate.entry[row][1] *
                        parentWorld.rotate.entry[column][1] +
                    desiredWorld.rotate.entry[row][2] *
                        parentWorld.rotate.entry[column][2];
            }
        }
        local.scale = desiredWorld.scale * inverseScale;
        return local;
    }
}
