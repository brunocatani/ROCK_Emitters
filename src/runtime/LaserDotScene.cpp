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
        constexpr std::size_t kSphereSegments = 16;
        constexpr std::size_t kSphereStacks = 8;
        constexpr std::size_t kSphereLayerCount = 3;
        constexpr std::size_t kSphereVerticesPerLayer =
            2 + (kSphereStacks - 1) * kSphereSegments;
        constexpr std::size_t kSphereTrianglesPerLayer =
            2 * kSphereSegments +
            (kSphereStacks - 2) * kSphereSegments * 2;
        constexpr std::size_t kSphereVertexCount =
            kSphereVerticesPerLayer * kSphereLayerCount;
        constexpr std::size_t kSphereTriangleCount =
            kSphereTrianglesPerLayer * kSphereLayerCount;
        constexpr std::size_t kSphereIndexCount =
            kSphereTriangleCount * 3;

        static_assert(
            kSphereVertexCount <=
            std::numeric_limits<std::uint16_t>::max());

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

        struct SphereLayer
        {
            float radius;
            float alpha;
            float whiten;
        };

        /*
         * These concentric shells intentionally accumulate under additive
         * blending. kTwoSided renders both faces of each closed shell, so the
         * per-face alpha is half the former planar target: the outer shell
         * remains compact at the default configured scale, while only the
         * inner shells concentrate enough energy to bloom.
         */
        constexpr std::array<SphereLayer, kSphereLayerCount> kSphereLayers{
            SphereLayer{1.0f, 0.075f, 0.0f},
            SphereLayer{0.42f, 0.275f, 0.10f},
            SphereLayer{0.14f, 0.50f, 0.85f},
        };

        struct SphereMesh
        {
            std::array<RE::NiPoint3, kSphereVertexCount> positions{};
            std::array<RE::NiPoint2, kSphereVertexCount>
                textureCoordinates{};
            std::array<RE::NiColorA, kSphereVertexCount> colors{};
            std::array<std::uint16_t, kSphereIndexCount> indices{};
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

        [[nodiscard]] SphereMesh buildSphereMesh(laser_appearance::Color color) noexcept
        {
            SphereMesh mesh{};
            std::size_t output = 0;
            for (std::size_t layerIndex = 0;
                 layerIndex < kSphereLayers.size();
                 ++layerIndex) {
                const auto& layer = kSphereLayers[layerIndex];
                const auto rgb=laser_appearance::rgb(color,layer.whiten);
                const RE::NiColorA layerColor{rgb[0],rgb[1],rgb[2],layer.alpha};
                const std::size_t base =
                    layerIndex * kSphereVerticesPerLayer;
                const std::size_t top = base;
                const std::size_t bottom =
                    base + kSphereVerticesPerLayer - 1;
                mesh.positions[top] = {
                    0.0f,
                    0.0f,
                    layer.radius,
                };
                mesh.textureCoordinates[top] = { 0.5f, 0.0f };
                mesh.colors[top] = layerColor;

                for (std::size_t stack = 1;
                     stack < kSphereStacks;
                     ++stack) {
                    const float polar =
                        std::numbers::pi_v<float> *
                        static_cast<float>(stack) /
                        static_cast<float>(kSphereStacks);
                    const float ringRadius =
                        std::sin(polar) * layer.radius;
                    const float z =
                        std::cos(polar) * layer.radius;
                    for (std::size_t segment = 0;
                         segment < kSphereSegments;
                         ++segment) {
                        const float azimuth =
                            2.0f *
                            std::numbers::pi_v<float> *
                            static_cast<float>(segment) /
                            static_cast<float>(
                                kSphereSegments);
                        const std::size_t vertex =
                            base + 1 +
                            (stack - 1) * kSphereSegments +
                            segment;
                        mesh.positions[vertex] = {
                            std::cos(azimuth) * ringRadius,
                            std::sin(azimuth) * ringRadius,
                            z,
                        };
                        mesh.textureCoordinates[vertex] = {
                            static_cast<float>(segment) /
                                static_cast<float>(
                                    kSphereSegments),
                            static_cast<float>(stack) /
                                static_cast<float>(
                                    kSphereStacks),
                        };
                        mesh.colors[vertex] = layerColor;
                    }
                }

                mesh.positions[bottom] = {
                    0.0f,
                    0.0f,
                    -layer.radius,
                };
                mesh.textureCoordinates[bottom] = { 0.5f, 1.0f };
                mesh.colors[bottom] = layerColor;

                const std::size_t firstRing = base + 1;
                for (std::size_t segment = 0;
                     segment < kSphereSegments;
                     ++segment) {
                    const std::size_t next =
                        (segment + 1) % kSphereSegments;
                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(top);
                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(
                            firstRing + segment);
                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(
                            firstRing + next);
                }

                for (std::size_t stack = 0;
                     stack < kSphereStacks - 2;
                     ++stack) {
                    const std::size_t upper =
                        firstRing + stack * kSphereSegments;
                    const std::size_t lower =
                        upper + kSphereSegments;
                    for (std::size_t segment = 0;
                         segment < kSphereSegments;
                         ++segment) {
                        const std::size_t next =
                            (segment + 1) % kSphereSegments;
                        mesh.indices[output++] =
                            static_cast<std::uint16_t>(
                                upper + segment);
                        mesh.indices[output++] =
                            static_cast<std::uint16_t>(
                                lower + segment);
                        mesh.indices[output++] =
                            static_cast<std::uint16_t>(
                                lower + next);
                        mesh.indices[output++] =
                            static_cast<std::uint16_t>(
                                upper + segment);
                        mesh.indices[output++] =
                            static_cast<std::uint16_t>(
                                lower + next);
                        mesh.indices[output++] =
                            static_cast<std::uint16_t>(
                                upper + next);
                    }
                }

                const std::size_t lastRing =
                    firstRing +
                    (kSphereStacks - 2) * kSphereSegments;
                for (std::size_t segment = 0;
                     segment < kSphereSegments;
                     ++segment) {
                    const std::size_t next =
                        (segment + 1) % kSphereSegments;
                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(bottom);
                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(
                            lastRing + next);
                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(
                            lastRing + segment);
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

        auto mesh = buildSphereMesh(color);
        RE::NiPointer<RE::BSTriShape> shape{
            createTriShape(
                manager,
                static_cast<std::uint32_t>(
                    kSphereTriangleCount),
                static_cast<std::uint32_t>(
                    kSphereVertexCount),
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
        shape->name = RE::BSFixedString("ROCK_LaserDotSphere");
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
            "Created persistent angle-independent laser-dot sphere "
            "at {:.3f}x emission ({} shells, {} vertices, {} "
            "triangles).",
            _emissionScale,
            kSphereLayerCount,
            kSphereVertexCount,
            kSphereTriangleCount);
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
        desiredWorld.translate = {
            pose.centerGame.x +
                pose.normal.x *
                    pose.configuredRadiusGame,
            pose.centerGame.y +
                pose.normal.y *
                    pose.configuredRadiusGame,
            pose.centerGame.z +
                pose.normal.z *
                    pose.configuredRadiusGame,
        };
        desiredWorld.rotate.entry[0][0] = 1.0f;
        desiredWorld.rotate.entry[1][1] = 1.0f;
        desiredWorld.rotate.entry[2][2] = 1.0f;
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
