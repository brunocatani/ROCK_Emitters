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
        constexpr std::uintptr_t kRegisterShadowLightRva = 0x27E9CD0;
        constexpr std::uintptr_t
            kUnregisterRendererLightRva = 0x27EA6F0;
        constexpr std::uintptr_t
            kSceneGraphSingletonRva = 0x6879520;

        constexpr REL::ID kPointLightVtableId{ 496353 };
        constexpr REL::ID kUnregisterRendererLightId{ 1158402 };
        constexpr REL::ID kSceneGraphSingletonId{ 1327069 };

        using CreatePointLight = RE::NiAVObject* (*)();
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
            RE::NiPoint3 radiusGame;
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
            offsetof(Fo4VrPointLightLayout, radiusGame) == 0x178);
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
                .unregisterRendererLight =
                    unregisterRendererLight.get(),
                .sceneGraph = sceneGraph,
                .pointLightVtable =
                    pointLightVtable.address(),
            };
            return bindings.createPointLight &&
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
            layout->radiusGame = {96.0f,96.0f,96.0f};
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
        const float intensity, const bool directional, const float impactRadiusGame) noexcept
    {
        if (directional && !_gobo) {
            if (!_factoryFailureLogged) logger::error("Weapon flashlight gobo unavailable; data-ready preload did not produce a texture.");
            _factoryFailureLogged=true;return false;
        }
        if (_light && _directional != directional) reset();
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
        if (directional) {
            auto* layout = pointLightLayout(light.get());
            layout->diffuse = {1.0f, 1.0f, 1.0f};
            // Native LIGH creation and renderer agree: +0x178 is radius.
            layout->radiusGame = {3500.0f, 3500.0f, 3500.0f};
            layout->constantAttenuation = 1.0f;
            layout->linearAttenuation = 2.0f;
            layout->quadraticAttenuation = 0.0f;
        }
        light->name = RE::BSFixedString(directional ? "ROCK_WeaponFlashlight" : "ROCK_LaserHitLight");
        light->fadeAmount = 1.0f;
        fo4vr_scene::setAppCulled(light.get(), true);

        // Both owned lights use the native shadow factory. Impact illumination
        // must be occluded by walls even though its footprint is very small.
        RE::NiPointer<RE::NiRefObject> rendererProxy;
        {
            // FO4VR 0x27E9CD0 descriptor, independently witnessed by native
            // LIGH creation at 0x306A50 and cone registration at 0xC866A0.
            // Use the engine cone proxy, not NiSpotLight (which it rejects).
            struct Descriptor {
                std::uint8_t dynamic{1}, shadows{1}, flag2{}, flag3{1}, flag4{1}, flag5{1};
                std::uint16_t padding{};
                float angle{0.785398163f}, falloff{1.0f}, nearDistance{20.0f}, shadowBias{0.05f}, range{3500.0f};
                std::uint32_t pad1{};
                std::uint64_t room{};
                std::uint32_t flags{1};
                std::uint32_t unknown28{};
                float lodDimmer{1.0f};
                std::uint32_t unknown30{}, unknown34{};
                float unknown38{};
                void* lensFlare{};
                std::uint32_t geometryType{6}, pad3{};
                void* gobo{};
                std::array<std::byte,0x48> unused{};
            } descriptor;
            static_assert(offsetof(Descriptor,angle)==8 && offsetof(Descriptor,range)==0x18);
            static_assert(offsetof(Descriptor,geometryType)==0x48 && offsetof(Descriptor,gobo)==0x50);
            static_assert(sizeof(Descriptor)==0xA0);
            const auto address=REL::Offset(kRegisterShadowLightRva).address();
            constexpr std::array<std::uint8_t,10> signature{0x48,0x89,0x6C,0x24,0x18,0x48,0x89,0x74,0x24,0x20};
            if (std::memcmp(reinterpret_cast<const void*>(address),signature.data(),signature.size()) != 0) {
                if (!_factoryFailureLogged) logger::error("Native shadow-light registration signature rejected.");
                _factoryFailureLogged=true;return false;
            }
            descriptor.gobo=directional ? _gobo.get() : nullptr;
            if (directional) descriptor.shadows=0;
            if (!directional) {
                // The native omni LIGH path copies this same engine threshold
                // (0x3071DF), then the factory selects two shadow hemispheres
                // at 0x27E9DC4..0x27E9DFA. No guessed angle or shadow layout.
                const auto readInstruction=REL::Offset(0x27E9DC4).address();
                constexpr std::array<std::uint8_t,3> comparePrefix{0x0F,0x2F,0x05};
                if(std::memcmp(reinterpret_cast<const void*>(readInstruction),comparePrefix.data(),comparePrefix.size())!=0) {
                    if(!_factoryFailureLogged) logger::error("Impact shadow-angle read signature rejected.");
                    _factoryFailureLogged=true;return false;
                }
                std::int32_t displacement{};
                std::memcpy(&displacement,reinterpret_cast<const void*>(readInstruction+3),sizeof(displacement));
                const auto angleAddress=readInstruction+7+displacement;
                if(angleAddress!=REL::Offset(0x6878B74).address()) {
                    if(!_factoryFailureLogged) logger::error("Impact shadow-angle address rejected.");
                    _factoryFailureLogged=true;return false;
                }
                const auto angle=*reinterpret_cast<const float*>(angleAddress);
                if(!std::isfinite(angle) || angle<=0) {
                    if(!_factoryFailureLogged) logger::error("Impact shadow-angle unavailable: {}",angle);
                    _factoryFailureLogged=true;return false;
                }
                descriptor.angle=angle;descriptor.geometryType=2;
                descriptor.nearDistance=0.05f;descriptor.range=impactRadiusGame;
                descriptor.shadowBias=0.005f;
                pointLightLayout(light.get())->radiusGame={impactRadiusGame,impactRadiusGame,impactRadiusGame};
            }
            using RegisterShadow = RE::NiRefObject* (*)(void*,RE::NiAVObject*,const Descriptor*);
            rendererProxy.reset(reinterpret_cast<RegisterShadow>(address)(bindings.sceneGraph,light.get(),&descriptor));
        }
        if (!rendererProxy) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "FO4VR rejected the shadow renderer proxy for "
                    "the laser hit light.");
                _factoryFailureLogged = true;
            }
            return false;
        }

        _directional = directional;
        _sceneGraph = bindings.sceneGraph;
        _light = std::move(light);
        _rendererProxy = std::move(rendererProxy);
        _factoryFailureLogged = false;
        logger::info("Registered native {} light.",directional ? "weapon flashlight cone" : "laser impact/omni-shadow");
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
        const float surfaceOffsetGame, const float radiusGame,
        const laser_appearance::Color color) noexcept
    {
        if (!std::isfinite(radiusGame) || radiusGame<1.0f || radiusGame>512.0f ||
            !std::isfinite(intensity) ||
            intensity <= 0.0f ||
            !std::isfinite(surfaceOffsetGame) ||
            surfaceOffsetGame < 0.0f ||
            !ensureLight(intensity,false,radiusGame) ||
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

        // +0x178 is the native attenuation extent, not an RGB/specular tint.
        // Keep it isotropic and independent of the angular marker footprint.
        const auto rgb=laser_appearance::rgb(color);
        const auto radius=laser_appearance::radii(radiusGame);
        auto* layout=pointLightLayout(_light.get());
        layout->diffuse={rgb[0],rgb[1],rgb[2]};
        layout->radiusGame={radius[0],radius[1],radius[2]};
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

    void LaserHitLightScene::preloadFlashlightTexture() noexcept
    {
        if (_gobo) return;
        // Same preload boundary and loader as the user-selected Immersive
        // Flashlight Utils::loadGoboTexture. Never load assets from a frame.
        const auto address=REL::Offset(0x27F5520).address();
        constexpr std::array<std::uint8_t,8> signature{0x48,0x89,0x5C,0x24,0x10,0x55,0x56,0x57};
        if(std::memcmp(reinterpret_cast<const void*>(address),signature.data(),signature.size())!=0) {
            logger::error("Weapon flashlight texture loader signature rejected.");return;
        }
        using LoadTexture=void(*)(const char*,bool,RE::NiTexture*&,bool,std::uint32_t,bool);
        RE::NiTexture* loaded=nullptr;
        reinterpret_cast<LoadTexture>(address)("data\\Textures\\ROCK_Emitters\\WeaponFlashlight.dds",true,loaded,false,0,false);
        // The loader transfers one reference through its output. The renderer
        // takes its own reference at registration (0x27E9F1E..0x27E9F55).
        if(loaded) {
            _gobo.reset(loaded);loaded->DecRefCount();
            _gobo->flags &= ~0x40u;
        }
        logger::info("Weapon flashlight reference gobo preloaded={}",bool(_gobo));
    }

    bool LaserHitLightScene::readNativeDimmer(RE::NiAVObject* light, float& out) noexcept
    {
        if (!light || *reinterpret_cast<std::uintptr_t*>(light) != REL::Relocation<std::uintptr_t>{kPointLightVtableId}.address()) return false;
        out=pointLightLayout(light)->dimmer;
        return std::isfinite(out);
    }

    bool LaserHitLightScene::writeNativeDimmer(RE::NiAVObject* light, float value) noexcept
    {
        float current{};
        if (!std::isfinite(value) || !readNativeDimmer(light,current)) return false;
        pointLightLayout(light)->dimmer=value;return true;
    }

    bool LaserHitLightScene::showFlashlight(const RE::NiTransform& world, float intensity) noexcept
    {
        if (!std::isfinite(intensity) || intensity<=0 || !fo4vr_scene::finiteTransform(world) ||
            !ensureLight(intensity,true) || !ensureAttached()) { hide();return false; }
        const auto local=fo4vr_scene::worldToParentLocal(_parent->world,world);
        if (!fo4vr_scene::finiteTransform(local)) { hide();return false; }
        _light->local=local;
        setPointLightDimmer(_light.get(),intensity);
        RE::NiUpdateData update{};
        _light->UpdateWorldData(&update);
        fo4vr_scene::updateWorldBound(_light.get());
        _light->previousWorld=_light->world;_light->fadeAmount=1.0f;
        fo4vr_scene::setAppCulled(_light.get(),false);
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
