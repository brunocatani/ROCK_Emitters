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
    inline constexpr std::size_t maximumVertices = 65535; // native 16-bit vertex/index representation
    inline constexpr std::size_t maximumTriangles = 32768;

    // Names identify possible roles, never compatibility or a particular mod.
    enum class Role { Other, Reticle, Lens };
    [[nodiscard]] Role role(std::string_view node, std::string_view material, std::string_view texture={}) noexcept;
    // Generic glow textures also occur on physical iron-sight markers. Only
    // an angular-falloff marker beside optical glass is a reticle candidate.
    [[nodiscard]] bool opticalGlowDot(std::string_view node, std::string_view texture,
        bool angularFalloff, bool lensSibling) noexcept;

    struct Vertex { Vec3 position{}; float u{}, v{}; };
    struct Mesh
    {
        std::span<const Vertex> vertices;
        std::span<const std::uint16_t> indices;
        bool twoSided{};
        bool lens{};
        bool occluder{true};
    };
    struct Frame
    {
        Vec3 lensCenter{}, reticleCenter{}, forward{}, right{};
        float aspect{ 1 };
        std::array<float,4> uvBounds{0,0,1,1};
        std::size_t lensMesh{}; // zero uses the authored reticle surface when no separate glass exists
    };
    enum class Result { Ready, InvalidMesh, ReticleMapping, Alignment, Closed };
    [[nodiscard]] const char* name(Result result) noexcept;

    // Meshes share the optic parent's coordinate frame. Index 0 is the native
    // reticle. Other meshes retain their lens/opaque roles. The nearest
    // lens crossing the reticle axis defines the aperture. Without separate
    // glass, the authored reticle card supplies coverage. Native depth handles
    // transparent masks and the complete off-axis footprint in either case.
    [[nodiscard]] Result qualify(std::span<const Mesh> meshes, Frame& out, Vec3 viewForward={0,1,0}) noexcept;
}
