#pragma once
#include "runtime/WeaponEmitterPolicy.h"
#include "RE/NetImmerse/NiNode.h"
#include "RE/NetImmerse/NiSmartPointer.h"
#include <ROCK/Weapon.h>
#include <array>
#include <span>

namespace rock_emitters {
    class WeaponEmitterScene final {
    public:
        weapon_emitter::Capabilities update(std::uint64_t generation, std::span<const rock::api::weapon::WeaponEmitterV1> emitters);
        void reset() noexcept;
        bool flashlightWorld(const rock::api::weapon::EquippedWeaponGripStateV1&, RE::NiTransform&) const noexcept;
        // Render hooks borrow live geometry only for the duration of the draw.
        static bool suppressDraw(const RE::NiAVObject*) noexcept;
        static bool filtering() noexcept;
    private:
        struct AuthoredLight { RE::NiPointer<RE::NiAVObject> node; float dimmer{}; };
        void discover(RE::NiNode* root);
        void restoreLights() noexcept;
        RE::NiPointer<RE::NiNode> _root;
        RE::NiPointer<RE::NiAVObject> _lightAnchor;
        std::array<RE::NiPointer<RE::NiAVObject>,64> _effects{};
        std::array<AuthoredLight,8> _lights{};
        weapon_emitter::Capabilities _caps{};
        std::uint64_t _generation{}, _lastScan{};
        std::size_t _effectCount{}, _lightCount{};
    };
}
