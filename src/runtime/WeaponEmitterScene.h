#pragma once
#include "runtime/WeaponEmitterPolicy.h"
#include "RE/NetImmerse/NiNode.h"
#include "RE/NetImmerse/NiSmartPointer.h"
#include <ROCK/Weapon.h>
#include <array>
#include <cstdint>
#include <span>

namespace rock_emitters {
    class WeaponEmitterScene final {
    public:
        // The scene follows one ROCK weapon slot's native attachment.
        explicit WeaponEmitterScene(std::uint32_t slot) noexcept : _slot(slot) {}
        weapon_emitter::Capabilities update(std::uint64_t generation, std::span<const rock::api::weapon::Emitter> emitters);
        void reset() noexcept;
        bool flashlightWorld(const rock::api::weapon::Grip&, RE::NiTransform&) const noexcept;
        // The visible first-person attachment holding the slot's weapon:
        // native index 0 hangs under "Weapon", index 1 under "WeaponLeft",
        // whichever hand holds it. Borrowed for the caller's frame only.
        static RE::NiNode* slotRoot(RE::NiNode* skeleton, std::uint32_t slot) noexcept;
        // Render hooks borrow live geometry only for the duration of the draw.
        static bool suppressDraw(const RE::NiAVObject*) noexcept;
        static bool filtering() noexcept;
    private:
        struct AuthoredLight { RE::NiPointer<RE::NiAVObject> node; float dimmer{}; };
        void discover(RE::NiNode* root);
        void restoreLights() noexcept;
        std::uint32_t _slot{};
        RE::NiPointer<RE::NiNode> _root;
        RE::NiPointer<RE::NiAVObject> _lightAnchor;
        std::array<RE::NiPointer<RE::NiAVObject>,64> _effects{};
        std::array<AuthoredLight,8> _lights{};
        weapon_emitter::Capabilities _caps{};
        std::uint64_t _generation{}, _lastScan{};
        std::size_t _effectCount{}, _lightCount{};
    };
}
