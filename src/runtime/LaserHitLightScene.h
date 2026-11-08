#pragma once

#include "runtime/LaserDotPolicy.h"
#include "runtime/LaserAppearance.h"

#include "RE/NetImmerse/NiAVObject.h"
#include "RE/NetImmerse/NiNode.h"
#include "RE/NetImmerse/NiRefObject.h"
#include "RE/NetImmerse/NiSmartPointer.h"
#include "RE/NetImmerse/NiTexture.h"

namespace rock_emitters
{
    inline constexpr std::string_view kFlashlightNodeName{"ROCK_WeaponFlashlight"};

    class LaserHitLightScene final
    {
    public:
        [[nodiscard]] bool show(
            const laser_dot_policy::LaserDotPose& pose,
            float intensity,
            float surfaceOffsetGame,
            float radiusGame,
            laser_appearance::Color color) noexcept;
        void hide() noexcept;
        void reset() noexcept;
        // mount: the first-person weapon node the light hangs from.
        [[nodiscard]] bool showFlashlight(const RE::NiTransform& world, float intensity, RE::NiNode* mount) noexcept;
        void preloadFlashlightTexture() noexcept;
        // Only native NiPointLight objects are accepted. Used for restoring
        // authored weapon lights while replacement owns their illumination.
        static bool readNativeDimmer(RE::NiAVObject*, float&) noexcept;
        static bool writeNativeDimmer(RE::NiAVObject*, float) noexcept;

    private:
        [[nodiscard]] bool ensureLight(float intensity, bool directional = false, float impactRadiusGame = 96.0f) noexcept;
        [[nodiscard]] bool ensureAttached(RE::NiNode* parent) noexcept;

        RE::NiPointer<RE::NiAVObject> _light;
        RE::NiPointer<RE::NiRefObject> _rendererProxy;
        RE::NiPointer<RE::NiNode> _parent;
        RE::NiPointer<RE::NiTexture> _gobo;

        // Non-owning while _rendererProxy is registered in this persistent
        // scene graph. reset() unregisters before releasing either owner.
        void* _sceneGraph{ nullptr };
        bool _factoryFailureLogged{ false };
        bool _directional{ false };
    };
}
