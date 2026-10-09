#include "PCH.h"

#include "runtime/LaserDotScene.h"

#include "runtime/Fo4VrScene.h"

#include "RE/Bethesda/BSShaderProperty.h"
#include "RE/NetImmerse/NiAlphaProperty.h"

#include <cmath>
#include <limits>
#include <numbers>

namespace rock_emitters
{
    namespace
    {
        constexpr std::size_t kCreateTriShapeSlot = 2;
        constexpr std::size_t kCreateDefaultEffectPropertySlot = 42;
        constexpr std::uintptr_t kCreateTriShapeRva = 0x29389E0;
        constexpr std::uintptr_t
            kCreateDefaultEffectPropertyRva = 0x2939800;
        constexpr std::size_t
            kEffectMaterialBaseColorScaleOffset = 0x74;
        constexpr std::size_t kSpotSegments = 32;
        constexpr std::size_t kSpotRings = 3;
        constexpr std::size_t kSpotVertexCount = 1 + kSpotSegments*kSpotRings;
        constexpr std::size_t kSpotTriangleCount = kSpotSegments*(1+2*(kSpotRings-1));
        constexpr std::size_t kSpotIndexCount = kSpotTriangleCount*3;
        static_assert(kSpotVertexCount<=std::numeric_limits<std::uint16_t>::max());

        using CreateTriShape = RE::BSTriShape* (*)(
            void*,
            std::uint32_t,
            std::uint32_t,
            RE::NiPoint3*,
            RE::NiPoint2*,
            RE::NiColorA*,
            std::uint16_t*);
        using CreateDefaultEffectProperty =
            RE::NiShadeProperty* (*)(void*, bool, bool);

        struct SpotRing {float radius,alpha,whiten;};
        constexpr std::array<SpotRing,kSpotRings> kSpotProfile{
            SpotRing{0.14f,1.0f,0.85f},SpotRing{0.42f,0.35f,0.10f},SpotRing{1.0f,0.0f,0.0f}};
        struct SpotMesh {
            std::array<RE::NiPoint3,kSpotVertexCount> positions{};
            std::array<RE::NiPoint2,kSpotVertexCount> textureCoordinates{};
            std::array<RE::NiColorA,kSpotVertexCount> colors{};
            std::array<std::uint16_t,kSpotIndexCount> indices{};
        };

        void setMaterialNeedsUpdate(
            RE::NiAVObject* object,
            const bool needsUpdate) noexcept
        {
            using SetMaterialNeedsUpdate =
                void (RE::NiAVObject::*)(bool);
            REL::RelocateVirtual<SetMaterialNeedsUpdate>(
                0x2B,
                0x2E,
                object,
                needsUpdate);
        }

        [[nodiscard]] bool writeLaserDotEmissionScale(
            RE::BSShaderProperty* shaderProperty,
            const float emissionScale) noexcept
        {
            if (!shaderProperty ||
                !shaderProperty->material ||
                !std::isfinite(emissionScale) ||
                emissionScale < 1.0f ||
                emissionScale > laser_appearance::maximumEmission) {
                return false;
            }
            auto* materialBytes =
                reinterpret_cast<std::uint8_t*>(
                    shaderProperty->material);
            std::memcpy(
                materialBytes +
                    kEffectMaterialBaseColorScaleOffset,
                std::addressof(emissionScale),
                sizeof(emissionScale));
            return true;
        }

        [[nodiscard]] bool configureLaserDotMaterial(
            RE::BSShaderProperty* shaderProperty,
            const float emissionScale) noexcept
        {
            if (!shaderProperty ||
                !shaderProperty->material) {
                return false;
            }

            /*
             * FO4VR 1.2.72 evidence:
             * - 0x14289455C initializes BSEffectShaderMaterial +0x74 to 1.0.
             * - 0x1428CF0E1..0x1428CF108 multiplies RGB at +0x38,
             *   +0x3C, and +0x40 by the +0x74 scale before gamma encoding.
             * - BSShaderProperty::SetMaterial(material, true) reaches the
             *   unique-clone path at 0x142874767.
             *
             * The factory installs a shared default material. Clone it before
             * setting the validated configured scale so no unrelated effect
             * geometry can inherit ROCK's laser-dot intensity.
             */
            auto* sharedMaterial = shaderProperty->material;
            shaderProperty->SetMaterial(sharedMaterial, true);
            auto* uniqueMaterial = shaderProperty->material;
            if (!uniqueMaterial ||
                uniqueMaterial == sharedMaterial) {
                return false;
            }

            return writeLaserDotEmissionScale(
                shaderProperty,
                emissionScale);
        }

        [[nodiscard]] SpotMesh buildSpotMesh(laser_appearance::Color color) noexcept
        {
            SpotMesh mesh{};
            const auto core=laser_appearance::rgb(color,0.85f);
            mesh.colors[0]={core[0],core[1],core[2],1.0f};
            mesh.textureCoordinates[0]={0.5f,0.5f};
            for(std::size_t ring=0;ring<kSpotRings;++ring) {
                const auto profile=kSpotProfile[ring];const auto rgb=laser_appearance::rgb(color,profile.whiten);
                for(std::size_t segment=0;segment<kSpotSegments;++segment) {
                    const auto angle=2*std::numbers::pi_v<float>*float(segment)/float(kSpotSegments);
                    const float x=std::cos(angle)*profile.radius,y=std::sin(angle)*profile.radius;
                    const auto i=1+ring*kSpotSegments+segment;
                    mesh.positions[i]={x,y,0};mesh.textureCoordinates[i]={0.5f+x*0.5f,0.5f+y*0.5f};
                    mesh.colors[i]={rgb[0],rgb[1],rgb[2],profile.alpha};
                }
            }
            std::size_t index=0;
            for(std::size_t segment=0;segment<kSpotSegments;++segment) {
                const auto next=(segment+1)%kSpotSegments;
                mesh.indices[index++]=0;mesh.indices[index++]=std::uint16_t(1+segment);mesh.indices[index++]=std::uint16_t(1+next);
            }
            for(std::size_t ring=1;ring<kSpotRings;++ring) {
                const auto inner=1+(ring-1)*kSpotSegments,outer=1+ring*kSpotSegments;
                for(std::size_t segment=0;segment<kSpotSegments;++segment) {
                    const auto next=(segment+1)%kSpotSegments;
                    mesh.indices[index++]=std::uint16_t(inner+segment);mesh.indices[index++]=std::uint16_t(outer+segment);mesh.indices[index++]=std::uint16_t(outer+next);
                    mesh.indices[index++]=std::uint16_t(inner+segment);mesh.indices[index++]=std::uint16_t(outer+next);mesh.indices[index++]=std::uint16_t(inner+next);
                }
            }
            return mesh;
        }

        [[nodiscard]] bool resolveGeometryFactories(
            void*& manager,
            CreateTriShape& createTriShape,
            CreateDefaultEffectProperty&
                createDefaultEffectProperty) noexcept
        {
            static REL::Relocation<void**> managerSingleton{
                REL::ID(583240)
            };
            static REL::Relocation<std::uintptr_t> expectedVtable{
                REL::ID(187043)
            };

            manager = *managerSingleton;
            if (!manager) {
                return false;
            }
            auto** vtable =
                *reinterpret_cast<void***>(manager);
            if (!vtable ||
                reinterpret_cast<std::uintptr_t>(vtable) !=
                    expectedVtable.address()) {
                return false;
            }

            createTriShape =
                reinterpret_cast<CreateTriShape>(
                    vtable[kCreateTriShapeSlot]);
            createDefaultEffectProperty =
                reinterpret_cast<CreateDefaultEffectProperty>(
                    vtable[kCreateDefaultEffectPropertySlot]);
            return createTriShape &&
                   createDefaultEffectProperty &&
                   reinterpret_cast<std::uintptr_t>(createTriShape) ==
                       REL::Offset(kCreateTriShapeRva).address() &&
                   reinterpret_cast<std::uintptr_t>(
                       createDefaultEffectProperty) ==
                       REL::Offset(
                           kCreateDefaultEffectPropertyRva)
                           .address();
        }

    }

    bool LaserDotScene::ensureShape(
        const float emissionScale, const laser_appearance::Color color) noexcept
    {
        if (_shape && _color==color) {
            return true;
        }

        void* manager = nullptr;
        CreateTriShape createTriShape = nullptr;
        CreateDefaultEffectProperty
            createDefaultEffectProperty = nullptr;
        if (!resolveGeometryFactories(
                manager,
                createTriShape,
                createDefaultEffectProperty)) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "Laser dot geometry factories failed their "
                    "FO4VR 1.2.72 vtable validation.");
                _factoryFailureLogged = true;
            }
            return false;
        }

        auto mesh = buildSpotMesh(color);
        RE::NiPointer<RE::BSTriShape> shape{
            createTriShape(
                manager,
                static_cast<std::uint32_t>(
                    kSpotTriangleCount),
                static_cast<std::uint32_t>(
                    kSpotVertexCount),
                mesh.positions.data(),
                mesh.textureCoordinates.data(),
                mesh.colors.data(),
                mesh.indices.data())
        };
        if (!shape) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "FO4VR rejected the procedural laser-dot mesh.");
                _factoryFailureLogged = true;
            }
            return false;
        }

        RE::NiPointer<RE::NiShadeProperty> effectProperty{
            createDefaultEffectProperty(manager, true, false)
        };
        if (!effectProperty) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "FO4VR rejected the laser-dot effect shader.");
                _factoryFailureLogged = true;
            }
            return false;
        }
        auto* shaderProperty =
            static_cast<RE::BSShaderProperty*>(
                effectProperty.get());
        shaderProperty->alpha = 1.0f;
        shaderProperty->flags.set(
            RE::BSShaderProperty::EShaderPropertyFlag::
                kVertexAlpha,
            RE::BSShaderProperty::EShaderPropertyFlag::
                kVertexColors,
            RE::BSShaderProperty::EShaderPropertyFlag::
                kOwnEmit,
            RE::BSShaderProperty::EShaderPropertyFlag::
                kNoFade,
            RE::BSShaderProperty::EShaderPropertyFlag::
                kTwoSided,
            RE::BSShaderProperty::EShaderPropertyFlag::
                kZBufferTest);
        shaderProperty->flags.reset(
            RE::BSShaderProperty::EShaderPropertyFlag::
                kZBufferWrite);
        if (!configureLaserDotMaterial(
                shaderProperty,
                emissionScale)) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "FO4VR rejected the unique laser-dot "
                    "effect material.");
                _factoryFailureLogged = true;
            }
            return false;
        }

        auto alphaProperty =
            RE::make_nismart<RE::NiAlphaProperty>();
        if (!alphaProperty) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "FO4VR rejected the laser-dot alpha property.");
                _factoryFailureLogged = true;
            }
            return false;
        }
        alphaProperty->SetAlphaBlending(true);
        alphaProperty->SetSrcBlendMode(
            RE::NiAlphaProperty::AlphaFunction::kSrcAlpha);
        alphaProperty->SetDestBlendMode(
            RE::NiAlphaProperty::AlphaFunction::kOne);
        alphaProperty->SetAlphaTesting(false);

        auto& runtimeData = shape->GetRuntimeData();
        runtimeData.properties[0] = std::move(alphaProperty);
        runtimeData.properties[1] = std::move(effectProperty);
        shape->name = RE::BSFixedString("ROCK_LaserSurfaceSpot");
        shape->fadeAmount = 1.0f;
        setMaterialNeedsUpdate(shape.get(), true);
        fo4vr_scene::setAppCulled(shape.get(), true);
        // Rebuild only on an explicit color change. Keep the current scene
        // intact until its replacement mesh/material has been constructed.
        reset();
        _shape = std::move(shape);
        _color = color;
        _emissionScale = emissionScale;
        _factoryFailureLogged = false;
        logger::info(
            "Created persistent surface-aligned laser spot "
            "at {:.3f}x emission ({} rings, {} vertices, {} "
            "triangles).",
            _emissionScale,
            kSpotRings,
            kSpotVertexCount,
            kSpotTriangleCount);
        return true;
    }

    bool LaserDotScene::updateMaterialEmissionScale(
        const float emissionScale) noexcept
    {
        if (!_shape ||
            !std::isfinite(emissionScale) ||
            emissionScale < 1.0f ||
            emissionScale > laser_appearance::maximumEmission) {
            return false;
        }
        if (_emissionScale == emissionScale) {
            return true;
        }

        auto& runtimeData = _shape->GetRuntimeData();
        auto* shaderProperty =
            static_cast<RE::BSShaderProperty*>(
                runtimeData.properties[1].get());
        if (!writeLaserDotEmissionScale(
                shaderProperty,
                emissionScale)) {
            if (!_factoryFailureLogged) {
                logger::error(
                    "FO4VR rejected the live laser-dot emission "
                    "scale update.");
                _factoryFailureLogged = true;
            }
            return false;
        }

        /*
         * Raw FO4VR 1.2.72 draw disassembly at
         * 0x1428CF0E1..0x1428CF108 loads material +0x74 for each RGB
         * constant submission. The persistent shape therefore needs only
         * this four-byte unique-material write as distance changes; marking
         * the material dirty every frame would add renderer rebuild work
         * without changing the submitted value.
         */
        _emissionScale = emissionScale;
        _factoryFailureLogged = false;
        return true;
    }

    bool LaserDotScene::ensureAttached() noexcept
    {
        auto* currentParent =
            fo4vr_scene::currentPlayerWorldRoot();
        if (!currentParent ||
            !fo4vr_scene::finiteTransform(
                currentParent->world)) {
            return false;
        }
        if (_parent.get() == currentParent &&
            _shape &&
            _shape->parent == currentParent) {
            return true;
        }

        if (_parent &&
            _shape &&
            _shape->parent == _parent.get()) {
            _parent->DetachChild(_shape.get());
        }
        _parent.reset();
        if (_shape && _shape->parent) {
            return false;
        }

        currentParent->AttachChild(_shape.get(), true);
        if (_shape->parent != currentParent) {
            return false;
        }
        _parent.reset(currentParent);
        return true;
    }

    bool LaserDotScene::show(
        const laser_dot_policy::LaserDotPose& pose,
        const float emissionScale, const laser_appearance::Color color) noexcept
    {
        if (!ensureShape(emissionScale,color) ||
            !updateMaterialEmissionScale(emissionScale) ||
            !ensureAttached()) {
            hide();
            return false;
        }

        RE::NiTransform desiredWorld{};
        desiredWorld.translate={pose.centerGame.x,pose.centerGame.y,pose.centerGame.z};
        desiredWorld.rotate.entry[0][0]=pose.tangentX.x;desiredWorld.rotate.entry[0][1]=pose.tangentX.y;desiredWorld.rotate.entry[0][2]=pose.tangentX.z;
        desiredWorld.rotate.entry[1][0]=pose.tangentY.x;desiredWorld.rotate.entry[1][1]=pose.tangentY.y;desiredWorld.rotate.entry[1][2]=pose.tangentY.z;
        desiredWorld.rotate.entry[2][0]=pose.normal.x;desiredWorld.rotate.entry[2][1]=pose.normal.y;desiredWorld.rotate.entry[2][2]=pose.normal.z;
        desiredWorld.scale = pose.renderRadiusGame;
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
        _shape->local = local;
        /*
         * FO4VR's NiAVObject update path reads NiUpdateData::flags
         * unconditionally. A null update pointer faults before the shape can
         * enter the world scene and causes ROCK to unregister this consumer's
         * protected frame callback.
         */
        RE::NiUpdateData updateData{};
        _shape->UpdateWorldData(std::addressof(updateData));
        fo4vr_scene::updateWorldBound(_shape.get());
        _shape->previousWorld = _shape->world;
        _shape->fadeAmount = 1.0f;
        fo4vr_scene::setAppCulled(_shape.get(), false);
        return true;
    }

    void LaserDotScene::hide() noexcept
    {
        if (_shape) {
            fo4vr_scene::setAppCulled(_shape.get(), true);
        }
    }

    void LaserDotScene::reset() noexcept
    {
        hide();
        if (_parent &&
            _shape &&
            _shape->parent == _parent.get()) {
            _parent->DetachChild(_shape.get());
        }
        _parent.reset();
        _shape.reset();
        _emissionScale = 0.0f;
        _factoryFailureLogged = false;
    }
}
