#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace rock_emitters::reticle_vertex_color
{
    enum class Result { Uniform, Varying, Invalid };

    // A constant native R8G8B8A8_UNORM vertex attribute can be folded into
    // the material tint exactly. Its presence alone does not exclude a sight.
    // Gradients cannot be represented by one tint and retain native rendering.
    inline Result readUniform(std::span<const std::byte> vertices,
        std::size_t count, std::size_t stride, std::size_t offset,
        std::array<float,4>& tint) noexcept
    {
        if (!count || stride<4 || offset>stride-4 || count>vertices.size()/stride)
            return Result::Invalid;
        std::array<std::uint8_t,4> first{};
        std::memcpy(first.data(),vertices.data()+offset,first.size());
        for (std::size_t i=1;i<count;++i) {
            if (std::memcmp(first.data(),vertices.data()+i*stride+offset,first.size())!=0)
                return Result::Varying;
        }
        for (std::size_t i=0;i<first.size();++i) tint[i]=float(first[i])/255.0f;
        return Result::Uniform;
    }
}
