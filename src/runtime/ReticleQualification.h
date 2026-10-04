#pragma once

#include "runtime/ReticlePolicy.h"
#include <array>
#include <span>
#include <string_view>
#include <cstdint>

namespace rock_emitters::reticle_qualification
{
    using reticle_policy::Vec3;
    inline constexpr std::size_t maximumMeshes = 16;
    inline constexpr std::size_t maximumVertices = 16384;
    inline constexpr std::size_t maximumTriangles = 32768;

    // Names identify possible roles, never compatibility or a particular mod.
    enum class Role { Other, Reticle, Lens };
    [[nodiscard]] Role role(std::string_view node, std::string_view material) noexcept;

    [[nodiscard]] constexpr std::uint64_t unsupportedShaderFlags(Role role, std::uint64_t flags) noexcept
    {
        constexpr std::uint64_t base=(1ull<<3)|(1ull<<6)|(1ull<<22)|(1ull<<31)|(1ull<<32)|(1ull<<35)|(1ull<<36)|(1ull<<39)|(1ull<<43);
        // Native property bit 8 selects RGB falloff, alongside bit 6's alpha
        // falloff. Both use the same optical geometry (FO4VR 279F3DB/279F3E2,
        // 279F633/279F642 -> 28CFF34). Correction replaces either collimation
        // curve with its per-eye aim and aperture; RGB falloff adds no new map.
        if (role==Role::Reticle) return flags & ~(base|(1ull<<8));
        // Lens rendering is untouched. Its existing acceptance stays separate.
        if (role==Role::Lens) return flags & ~(base|(1ull<<0)|(1ull<<7)|(1ull<<37));
        return 0;
    }

    struct Vertex { Vec3 position{}; float u{}, v{}; };
    struct Mesh
    {
        std::span<const Vertex> vertices;
        std::span<const std::uint16_t> indices;
        bool twoSided{};
    };
    struct Frame
    {
        Vec3 lensCenter{}, reticleCenter{}, forward{}, right{};
        float aspect{ 1 };
        std::array<std::array<float,2>,32> lensUv{};
        std::size_t lensSamples{};
    };
    enum class Result { Ready, InvalidMesh, ReticleMapping, LensShape, Alignment, Closed };
    [[nodiscard]] const char* name(Result result) noexcept;

    // Meshes share the optic parent's coordinate frame. Index 0 is the native
    // reticle, 1 the lens; remaining meshes are potential obstructions. Alpha masks/layers are
    // conservatively tested as solid geometry, without guessing transparency.
    [[nodiscard]] Result qualify(std::span<const Mesh> meshes, Frame& out) noexcept;
}
