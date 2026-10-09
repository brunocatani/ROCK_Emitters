#pragma once

#include "runtime/LaserDotPolicy.h"
#include "runtime/LaserAppearance.h"

#include "RE/Bethesda/BSGeometry.h"
#include "RE/NetImmerse/NiNode.h"
#include "RE/NetImmerse/NiSmartPointer.h"

namespace rock_emitters
{
    class LaserDotScene final
    {
    public:
        [[nodiscard]] bool show(
            const laser_dot_policy::LaserDotPose& pose,
            float emissionScale, laser_appearance::Color color) noexcept;
        void hide() noexcept;
        void reset() noexcept;

    private:
        [[nodiscard]] bool ensureShape(float emissionScale, laser_appearance::Color color) noexcept;
        [[nodiscard]] bool updateMaterialEmissionScale(
            float emissionScale) noexcept;
        [[nodiscard]] bool ensureAttached() noexcept;

        RE::NiPointer<RE::BSTriShape> _shape;
        RE::NiPointer<RE::NiNode> _parent;
        float _emissionScale{ 0.0f };
        laser_appearance::Color _color{laser_appearance::Color::Red};
        bool _factoryFailureLogged{ false };
    };
}
