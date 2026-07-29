#include "PCH.h"

#include "runtime/LaserHitLightScene.h"

#include "runtime/Fo4VrScene.h"

#include "RE/NetImmerse/NiBound.h"
#include "RE/NetImmerse/NiColor.h"

#include <array>
#include <cstddef>

namespace rock_emitters
{
    namespace
    {
        constexpr std::uintptr_t kCreatePointLightRva = 0x1C27DB0;
        constexpr std::uintptr_t
            kRegisterRendererLightRva = 0x27E9C30;
        constexpr std::uintptr_t
            kUnregisterRendererLightRva = 0x27EA6F0;
        constexpr std::uintptr_t
            kSceneGraphSingletonRva = 0x6879520;

        constexpr REL::ID kPointLightVtableId{ 496353 };
        constexpr REL::ID kRegisterRendererLightId{ 1029787 };
        constexpr REL::ID kUnregisterRendererLightId{ 1158402 };
        constexpr REL::ID kSceneGraphSingletonId{ 1327069 };

        using CreatePointLight = RE::NiAVObject* (*)();
        using RegisterRendererLight =
            RE::NiRefObject* (*)(void*, RE::NiAVObject*, bool);
        using UnregisterRendererLight =
            void (*)(void*, RE::NiAVObject*);

        /*
         * FO4VR 1.2.72's NiAVObject is 0x40 bytes larger than the flat
         * CommonLib declaration. Three independent blind disassembly passes
         * verified this complete 0x1D0 NiPointLight layout and every field
         * written below with at least two constructor/accessor witnesses.
         */
        struct alignas(16) Fo4VrPointLightLayout final
        {
            std::array<std::byte, 0x160> avObject;
            RE::NiColor ambient;
            RE::NiColor diffuse;
            RE::NiColor specular;
            float dimmer;
            std::array<std::byte, 0x08> pad188;
            RE::NiBound modelBound;
            void* rendererData;
            std::array<std::byte, 0x08> pad1A8;
            float constantAttenuation;
            float linearAttenuation;
            float quadraticAttenuation;
            std::array<std::byte, 0x14> tail;
        };

        static_assert(
            offsetof(Fo4VrPointLightLayout, ambient) == 0x160);
        static_assert(
            offsetof(Fo4VrPointLightLayout, diffuse) == 0x16C);
        static_assert(
            offsetof(Fo4VrPointLightLayout, specular) == 0x178);
        static_assert(
            offsetof(Fo4VrPointLightLayout, dimmer) == 0x184);
        static_assert(
            offsetof(Fo4VrPointLightLayout, modelBound) == 0x190);
        static_assert(
            offsetof(Fo4VrPointLightLayout, rendererData) == 0x1A0);
        static_assert(
            offsetof(
                Fo4VrPointLightLayout,
                constantAttenuation) == 0x1B0);
        static_assert(
            offsetof(
                Fo4VrPointLightLayout,
                linearAttenuation) == 0x1B4);
        static_assert(
            offsetof(
                Fo4VrPointLightLayout,
                quadraticAttenuation) == 0x1B8);
        static_assert(sizeof(Fo4VrPointLightLayout) == 0x1D0);

        struct LightBindings final
        {
            CreatePointLight createPointLight{ nullptr };
            RegisterRendererLight registerRendererLight{ nullptr };
            UnregisterRendererLight unregisterRendererLight{ nullptr };
            void* sceneGraph{ nullptr };
            std::uintptr_t pointLightVtable{ 0 };
        };

        [[nodiscard]] bool resolveLightBindings(
            LightBindings& bindings) noexcept
        {
            static REL::Relocation<CreatePointLight>
                createPointLight{
                    REL::Offset(kCreatePointLightRva)
                };
            static REL::Relocation<RegisterRendererLight>
                registerRendererLight{
                    kRegisterRendererLightId
                };
            static REL::Relocation<UnregisterRendererLight>
                unregisterRendererLight{
                    kUnregisterRendererLightId
                };
            static REL::Relocation<void**> sceneGraphSingleton{
                kSceneGraphSingletonId
            };
            static REL::Relocation<std::uintptr_t>
                pointLightVtable{
                    kPointLightVtableId
                };

            if (createPointLight.address() !=
                    REL::Offset(kCreatePointLightRva).address() ||
                registerRendererLight.address() !=
                    REL::Offset(
                        kRegisterRendererLightRva).address() ||
                unregisterRendererLight.address() !=
                    REL::Offset(
                        kUnregisterRendererLightRva).address() ||
                sceneGraphSingleton.address() !=
                    REL::Offset(
                        kSceneGraphSingletonRva).address()) {
                return false;
            }

            auto* sceneGraph = *sceneGraphSingleton;
            if (!sceneGraph ||
                !*reinterpret_cast<void***>(sceneGraph)) {
                return false;
            }

            bindings = {
                .createPointLight = createPointLight.get(),
                .registerRendererLight =
                    registerRendererLight.get(),
                .unregisterRendererLight =
                    unregisterRendererLight.get(),
                .sceneGraph = sceneGraph,
                .pointLightVtable =
                    pointLightVtable.address(),
            };
            return bindings.createPointLight &&
                   bindings.registerRendererLight &&
                   bindings.unregisterRendererLight &&
                   bindings.pointLightVtable != 0;
        }

        [[nodiscard]] Fo4VrPointLightLayout* pointLightLayout(
            RE::NiAVObject* light) noexcept
        {
            return reinterpret_cast<Fo4VrPointLightLayout*>(light);
        }

        void configurePointLight(
            RE::NiAVObject* light,
            const float intensity) noexcept
        {
            auto* layout = pointLightLayout(light);
            layout->ambient = { 0.0f, 0.0f, 0.0f };
            layout->diffuse = { 1.0f, 0.012f, 0.0f };
            layout->specular = { 1.0f, 0.04f, 0.005f };
            layout->dimmer = intensity;

            // Match the native NiPointLight and the inspected weapon-light
            // NIF defaults: steady inverse-square-like attenuation.
            layout->constantAttenuation = 0.0f;
            layout->linearAttenuation = 1.0f;
            layout->quadraticAttenuation = 2.0f;
        }

        void setPointLightDimmer(
            RE::NiAVObject* light,
            const float intensity) noexcept
        {
            pointLightLayout(light)->dimmer = intensity;
        }
    }

    bool LaserHitLightScene::ensureLight(
        const float intensity) noexcept
    {
        if (_light && _rendererProxy && _sceneGraph) {
            return true;
        }
        if (_light || _rendererProxy || _parent || _sceneGraph) {
            const bool failureAlreadyLogged =
                _factoryFailureLogged;
            reset();
            _factoryFailureLogged = failureAlreadyLogged;
        }

        LightBindings bindings{};
        if (!resolveLightBindings(bindings)) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "Laser hit-light bindings failed their FO4VR "
                    "1.2.72 address and scene-graph validation.");
                _factoryFailureLogged = true;
            }
            return false;
        }

        RE::NiPointer<RE::NiAVObject> light{
            bindings.createPointLight()
        };
        if (!light ||
            *reinterpret_cast<std::uintptr_t*>(light.get()) !=
                bindings.pointLightVtable) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "FO4VR rejected the native NiPointLight factory "
                    "or returned an unexpected vtable.");
                _factoryFailureLogged = true;
            }
            return false;
        }

        configurePointLight(light.get(), intensity);
        light->name = RE::BSFixedString("ROCK_LaserHitLight");
        light->fadeAmount = 1.0f;
        fo4vr_scene::setAppCulled(light.get(), true);

        /*
         * 0x1427E9C30 always creates the basic non-shadow BSLight proxy.
         * The third argument populates a separate descriptor flag; its
         * shadow-selector byte is hard-coded to zero by the wrapper.
         */
        RE::NiPointer<RE::NiRefObject> rendererProxy{
            bindings.registerRendererLight(
                bindings.sceneGraph,
                light.get(),
                true)
        };
        if (!rendererProxy) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "FO4VR rejected the non-shadow renderer proxy for "
                    "the laser hit light.");
                _factoryFailureLogged = true;
            }
            return false;
        }

        _sceneGraph = bindings.sceneGraph;
        _light = std::move(light);
        _rendererProxy = std::move(rendererProxy);
        _factoryFailureLogged = false;
        logger::info(
            "Created one persistent native non-shadow laser hit light "
            "(NiPointLight + BSLight proxy).");
        return true;
    }

    bool LaserHitLightScene::ensureAttached() noexcept
    {
        auto* currentParent =
            fo4vr_scene::currentPlayerWorldRoot();
        if (!currentParent ||
            !fo4vr_scene::finiteTransform(
                currentParent->world)) {
            return false;
        }
        if (_parent.get() == currentParent &&
            _light &&
            _light->parent == currentParent) {
            return true;
        }

        if (_parent &&
            _light &&
            _light->parent == _parent.get()) {
            _parent->DetachChild(_light.get());
        }
        _parent.reset();
        if (_light && _light->parent) {
            return false;
        }

        currentParent->AttachChild(_light.get(), true);
        if (_light->parent != currentParent) {
            return false;
        }
        _parent.reset(currentParent);
        return true;
    }

    bool LaserHitLightScene::show(
        const laser_dot_policy::LaserDotPose& pose,
        const float intensity,
        const float surfaceOffsetGame) noexcept
    {
        if (!std::isfinite(intensity) ||
            intensity <= 0.0f ||
            !std::isfinite(surfaceOffsetGame) ||
            surfaceOffsetGame < 0.0f ||
            !ensureLight(intensity) ||
            !ensureAttached()) {
            hide();
            return false;
        }

        RE::NiTransform desiredWorld{};
        desiredWorld.translate = {
            pose.centerGame.x +
                pose.normal.x * surfaceOffsetGame,
            pose.centerGame.y +
                pose.normal.y * surfaceOffsetGame,
            pose.centerGame.z +
                pose.normal.z * surfaceOffsetGame,
        };
        desiredWorld.rotate.entry[0][0] = 1.0f;
        desiredWorld.rotate.entry[1][1] = 1.0f;
        desiredWorld.rotate.entry[2][2] = 1.0f;
        desiredWorld.scale = 1.0f;
        if (!fo4vr_scene::finiteTransform(desiredWorld) ||
            !_parent ||
            !fo4vr_scene::finiteTransform(_parent->world)) {
            hide();
            return false;
        }

        const auto local =
            fo4vr_scene::worldToParentLocal(
                _parent->world,
                desiredWorld);
        if (!fo4vr_scene::finiteTransform(local)) {
            hide();
            return false;
        }

        setPointLightDimmer(_light.get(), intensity);
        _light->local = local;
        RE::NiUpdateData updateData{};
        _light->UpdateWorldData(std::addressof(updateData));
        fo4vr_scene::updateWorldBound(_light.get());
        _light->previousWorld = _light->world;
        _light->fadeAmount = 1.0f;
        fo4vr_scene::setAppCulled(_light.get(), false);
        return true;
    }

    void LaserHitLightScene::hide() noexcept
    {
        if (_light) {
            setPointLightDimmer(_light.get(), 0.0f);
            fo4vr_scene::setAppCulled(_light.get(), true);
        }
    }

    void LaserHitLightScene::reset() noexcept
    {
        hide();
        if (_sceneGraph && _light && _rendererProxy) {
            LightBindings bindings{};
            if (resolveLightBindings(bindings) &&
                bindings.sceneGraph == _sceneGraph) {
                bindings.unregisterRendererLight(
                    _sceneGraph,
                    _light.get());
            }
        }
        if (_parent &&
            _light &&
            _light->parent == _parent.get()) {
            _parent->DetachChild(_light.get());
        }
        _parent.reset();
        _rendererProxy.reset();
        _light.reset();
        _sceneGraph = nullptr;
        _factoryFailureLogged = false;
    }
}
