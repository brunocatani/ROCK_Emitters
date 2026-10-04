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
