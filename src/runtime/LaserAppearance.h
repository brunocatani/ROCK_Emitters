#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace rock_emitters::laser_appearance
{
    enum class Color { Red, Green, Purple };
    inline constexpr float maximumEmission = 128.0f;

    [[nodiscard]] constexpr std::string_view name(Color color) noexcept
    {
        switch (color) {
        case Color::Green: return "Green";
        case Color::Purple: return "Purple";
        default: return "Red";
        }
    }

    [[nodiscard]] constexpr std::optional<Color> parse(std::string_view text) noexcept
    {
        for (auto color : {Color::Red, Color::Green, Color::Purple}) {
            const auto candidate = name(color);
            if (text.size() != candidate.size()) continue;
            bool same = true;
            for (std::size_t i=0;i<text.size();++i) {
                const auto fold=[](char c){return c>='A' && c<='Z' ? c+('a'-'A') : c;};
                if (fold(text[i]) != fold(candidate[i])) {same=false;break;}
            }
            if (same) return color;
        }
        return std::nullopt;
    }

    [[nodiscard]] constexpr std::array<float,3> rgb(Color color, float whiten = 0) noexcept
    {
        std::array<float,3> value{1.0f,0.015f,0.005f};
        if (color==Color::Green) value={0.015f,1.0f,0.005f};
        else if (color==Color::Purple) value={0.6f,0.015f,1.0f};
        for (auto& channel : value) channel += (1.0f-channel)*std::clamp(whiten,0.0f,1.0f);
        return value;
    }

    // A spatial radius is isotropic and independent of hue. The old impact
    // light put RGB-like values in the native radius vector at +0x178.
    [[nodiscard]] constexpr std::array<float,3> radii(float radiusGame) noexcept
    {
        return {radiusGame,radiusGame,radiusGame};
    }
}
