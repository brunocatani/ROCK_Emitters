#pragma once
#include <cstdint>
#include <string_view>

namespace rock_emitters::weapon_emitter {
    enum class Mode : std::uint8_t { Off, Laser, Flashlight };
    struct Capabilities { bool laser{}, flashlight{}; };
    constexpr Mode next(Mode current, Capabilities caps) noexcept {
        if (current==Mode::Off && caps.laser) return Mode::Laser;
        if (current!=Mode::Flashlight && caps.flashlight) return Mode::Flashlight;
        return Mode::Off;
    }
    constexpr char fold(char c) noexcept { return c>='A' && c<='Z' ? c+('a'-'A') : c; }
    constexpr bool contains(std::string_view name, std::string_view text) noexcept {
        for (std::size_t i=0;i+text.size()<=name.size();++i) {
            bool same=true;
            for (std::size_t j=0;j<text.size();++j) if (fold(name[i+j])!=fold(text[j])) {same=false;break;}
            if (same) return true;
        }
        return false;
    }
    constexpr bool laserRole(std::string_view name) noexcept {
        return name=="Laser" || name=="laser" || contains(name,"lasersight") || contains(name,"laser_sight") ||
            contains(name,"laserbeam") || contains(name,"laserdot") || contains(name,"laserray") ||
            contains(name,"weaponlaser") || contains(name,"laserlight") || contains(name,"/laser/") || contains(name,"\\laser\\");
    }
    constexpr bool lightRole(std::string_view name) noexcept {
        return contains(name,"flashlight") || contains(name,"weaponlight") || contains(name,"weapon_light") || contains(name,"laserlight");
    }
    constexpr bool opticRole(std::string_view name) noexcept {
        return contains(name,"reticle") || contains(name,"parallax") || contains(name,"tritium") || contains(name,"crosshair");
    }
    constexpr bool effectLeaf(std::string_view name, std::string_view material, bool laserContext, bool lightContext) noexcept {
        if (opticRole(name) || opticRole(material) || contains(name,"lens") || contains(name,"glass")) return false;
        return laserRole(name) || laserRole(material) ||
            ((laserContext || lightContext) && (contains(name,"beam") || contains(name,"dot") || contains(name,"ray") ||
                contains(name,"glow") || contains(name,"lightfx") || contains(name,"cone")));
    }
}
