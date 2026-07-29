#include "PCH.h"

#include "runtime/LaserDotScene.h"

#include "RE/Bethesda/BSShaderProperty.h"
#include "RE/Bethesda/PlayerCharacter.h"
#include "RE/NetImmerse/NiAlphaProperty.h"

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
        constexpr std::size_t kDiscSegments = 16;
        constexpr std::size_t kDiscLayerCount = 3;
        constexpr std::size_t kDiscVertexCount =
            (1 + kDiscSegments) * kDiscLayerCount;
        constexpr std::size_t kDiscTriangleCount =
            kDiscSegments * kDiscLayerCount;
        constexpr std::size_t kDiscIndexCount =
            kDiscTriangleCount * 3;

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

        struct DiscLayer
        {
            float radius;
            RE::NiColorA centerColor;
            RE::NiColorA edgeColor;
        };

        /*
         * These overlapping fans intentionally accumulate under additive
         * blending. The full-radius fan supplies the red halo, while the
         * smaller fans saturate a compact core without increasing the
         * configured footprint or adding another scene object.
         */
        constexpr std::array<DiscLayer, kDiscLayerCount> kDiscLayers{
            DiscLayer{
                1.0f,
                { 1.0f, 0.015f, 0.0f, 0.65f },
                { 1.0f, 0.0f, 0.0f, 0.0f },
            },
            DiscLayer{
                0.42f,
                { 1.0f, 0.16f, 0.02f, 1.0f },
                { 1.0f, 0.005f, 0.0f, 0.0f },
            },
            DiscLayer{
                0.14f,
                { 1.0f, 0.92f, 0.72f, 1.0f },
                { 1.0f, 0.06f, 0.01f, 0.0f },
            },
        };

        struct DiscMesh
        {
            std::array<RE::NiPoint3, kDiscVertexCount> positions{};
            std::array<RE::NiPoint2, kDiscVertexCount> textureCoordinates{};
            std::array<RE::NiColorA, kDiscVertexCount> colors{};
            std::array<std::uint16_t, kDiscIndexCount> indices{};
        };

        [[nodiscard]] bool finitePoint(
            const RE::NiPoint3& point) noexcept
        {
            return std::isfinite(point.x) &&
                   std::isfinite(point.y) &&
                   std::isfinite(point.z);
        }

        [[nodiscard]] bool finiteTransform(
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

        void setAppCulled(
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

        void updateWorldBound(RE::NiAVObject* object) noexcept
        {
            using UpdateWorldBound =
                void (RE::NiAVObject::*)();
            REL::RelocateVirtual<UpdateWorldBound>(
                0x33,
                0x36,
                object);
        }

        [[nodiscard]] bool configureLaserDotMaterial(
            RE::BSShaderProperty* shaderProperty) noexcept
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
             * changing its scale at runtime so no unrelated effect geometry
             * can inherit ROCK's laser-dot intensity.
             */
            auto* sharedMaterial = shaderProperty->material;
            shaderProperty->SetMaterial(sharedMaterial, true);
            auto* uniqueMaterial = shaderProperty->material;
            if (!uniqueMaterial ||
                uniqueMaterial == sharedMaterial) {
                return false;
            }
            return true;
        }

        [[nodiscard]] bool setLaserDotEmissionScale(
            RE::BSShaderProperty* shaderProperty,
            const float emissionScale) noexcept
        {
            if (!shaderProperty ||
                !shaderProperty->material ||
                !std::isfinite(emissionScale) ||
                emissionScale <= 0.0f) {
                return false;
            }

            /*
             * FO4VR reads +0x74 directly while preparing this effect
             * material's draw constants. Updating the unique material value
             * here avoids a per-frame scene material rebuild.
             */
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

        [[nodiscard]] RE::NiNode* currentPlayerWorldRoot() noexcept
        {
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player ||
                !player->loadedData ||
                !player->loadedData->data3D) {
                return nullptr;
            }
            return player->loadedData->data3D->IsNode();
        }

        [[nodiscard]] DiscMesh buildDiscMesh() noexcept
        {
            DiscMesh mesh{};
            std::size_t output = 0;
            for (std::size_t layerIndex = 0;
                 layerIndex < kDiscLayers.size();
                 ++layerIndex) {
                const auto& layer = kDiscLayers[layerIndex];
                const std::size_t center =
                    layerIndex * (1 + kDiscSegments);
                mesh.positions[center] = { 0.0f, 0.0f, 0.0f };
                mesh.textureCoordinates[center] = { 0.5f, 0.5f };
                mesh.colors[center] = layer.centerColor;

                for (std::size_t segment = 0;
                     segment < kDiscSegments;
                     ++segment) {
                    const float angle =
                        2.0f * std::numbers::pi_v<float> *
                        static_cast<float>(segment) /
                        static_cast<float>(kDiscSegments);
                    const float x =
                        std::cos(angle) * layer.radius;
                    const float y =
                        std::sin(angle) * layer.radius;
                    const std::size_t vertex =
                        center + 1 + segment;
                    mesh.positions[vertex] = { x, y, 0.0f };
                    mesh.textureCoordinates[vertex] = {
                        x * 0.5f + 0.5f,
                        y * 0.5f + 0.5f,
                    };
                    mesh.colors[vertex] = layer.edgeColor;

                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(center);
                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(vertex);
                    mesh.indices[output++] =
                        static_cast<std::uint16_t>(
                            center + 1 +
                            ((segment + 1) % kDiscSegments));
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

        [[nodiscard]] RE::NiTransform worldToParentLocal(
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

    bool LaserDotScene::ensureShape() noexcept
    {
        if (_shape) {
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

        auto mesh = buildDiscMesh();
        RE::NiPointer<RE::BSTriShape> shape{
            createTriShape(
                manager,
                static_cast<std::uint32_t>(kDiscTriangleCount),
                static_cast<std::uint32_t>(kDiscVertexCount),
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
        if (!configureLaserDotMaterial(shaderProperty)) {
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
        shape->name = RE::BSFixedString("ROCK_LaserDot");
        shape->fadeAmount = 1.0f;
        setMaterialNeedsUpdate(shape.get(), true);
        setAppCulled(shape.get(), true);
        _shape = std::move(shape);
        _factoryFailureLogged = false;
        logger::info(
            "Created persistent distance-compensated laser-dot "
            "core and halo ({} layers, {} vertices, {} triangles).",
            kDiscLayerCount,
            kDiscVertexCount,
            kDiscTriangleCount);
        return true;
    }

    bool LaserDotScene::ensureAttached() noexcept
    {
        auto* currentParent = currentPlayerWorldRoot();
        if (!currentParent ||
            !finiteTransform(currentParent->world)) {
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
        const laser_dot_policy::LaserDotPose& pose) noexcept
    {
        if (!ensureShape() ||
            !ensureAttached()) {
            hide();
            return false;
        }

        auto& runtimeData = _shape->GetRuntimeData();
        auto* shaderProperty =
            static_cast<RE::BSShaderProperty*>(
                runtimeData.properties[1].get());
        if (!setLaserDotEmissionScale(
                shaderProperty,
                pose.emissionScale)) {
            hide();
            return false;
        }

        RE::NiTransform desiredWorld{};
        desiredWorld.translate = {
            pose.centerGame.x,
            pose.centerGame.y,
            pose.centerGame.z,
        };
        desiredWorld.rotate.entry[0][0] = pose.tangentX.x;
        desiredWorld.rotate.entry[0][1] = pose.tangentX.y;
        desiredWorld.rotate.entry[0][2] = pose.tangentX.z;
        desiredWorld.rotate.entry[1][0] = pose.tangentY.x;
        desiredWorld.rotate.entry[1][1] = pose.tangentY.y;
        desiredWorld.rotate.entry[1][2] = pose.tangentY.z;
        desiredWorld.rotate.entry[2][0] = pose.normal.x;
        desiredWorld.rotate.entry[2][1] = pose.normal.y;
        desiredWorld.rotate.entry[2][2] = pose.normal.z;
        desiredWorld.scale = pose.radiusGame;
        if (!finiteTransform(desiredWorld) ||
            !_parent ||
            !finiteTransform(_parent->world)) {
            hide();
            return false;
        }

        const auto local =
            worldToParentLocal(_parent->world, desiredWorld);
        if (!finiteTransform(local)) {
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
        updateWorldBound(_shape.get());
        _shape->previousWorld = _shape->world;
        _shape->fadeAmount = 1.0f;
        setAppCulled(_shape.get(), false);
        return true;
    }

    void LaserDotScene::hide() noexcept
    {
        if (_shape) {
            setAppCulled(_shape.get(), true);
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
        _factoryFailureLogged = false;
    }
}
