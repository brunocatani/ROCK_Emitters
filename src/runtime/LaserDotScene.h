#pragma once

#include "runtime/LaserDotPolicy.h"

#include "RE/Bethesda/BSGeometry.h"
#include "RE/NetImmerse/NiNode.h"
#include "RE/NetImmerse/NiSmartPointer.h"

namespace rock_emitters
{
    class LaserDotScene final
    {
    public:
        [[nodiscard]] bool show(
            const laser_dot_policy::LaserDotPose& pose) noexcept;
        void hide() noexcept;
        void reset() noexcept;

    private:
        [[nodiscard]] bool ensureShape() noexcept;
        [[nodiscard]] bool ensureAttached() noexcept;

        RE::NiPointer<RE::BSTriShape> _shape;
        RE::NiPointer<RE::NiNode> _parent;
        bool _factoryFailureLogged{ false };
    };
}
