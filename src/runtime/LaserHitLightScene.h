#pragma once

#include "runtime/LaserDotPolicy.h"

#include "RE/NetImmerse/NiAVObject.h"
#include "RE/NetImmerse/NiNode.h"
#include "RE/NetImmerse/NiRefObject.h"
#include "RE/NetImmerse/NiSmartPointer.h"

namespace rock_emitters
{
    class LaserHitLightScene final
    {
    public:
        [[nodiscard]] bool show(
            const laser_dot_policy::LaserDotPose& pose,
            float intensity,
            float surfaceOffsetGame) noexcept;
        void hide() noexcept;
        void reset() noexcept;

    private:
        [[nodiscard]] bool ensureLight(float intensity) noexcept;
        [[nodiscard]] bool ensureAttached() noexcept;

        RE::NiPointer<RE::NiAVObject> _light;
        RE::NiPointer<RE::NiRefObject> _rendererProxy;
        RE::NiPointer<RE::NiNode> _parent;

        // Non-owning while _rendererProxy is registered in this persistent
        // scene graph. reset() unregisters before releasing either owner.
        void* _sceneGraph{ nullptr };
        bool _factoryFailureLogged{ false };
    };
}
