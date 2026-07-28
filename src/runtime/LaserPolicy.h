#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace rock_emitters::laser_policy
{
    struct Vec3
    {
        float x{ 0.0f };
        float y{ 0.0f };
        float z{ 0.0f };
    };

    struct Transform
    {
        float rotate[9]{};
        float translate[3]{};
        float scale{ 1.0f };
    };

    enum class IdentityKind : std::uint32_t
    {
        None = 0,
        Omod = 1,
        AttachPoint = 2,
        AddOnNode = 3,
        SourceName = 4,
        StableRow = 5,
    };

    struct ModuleKey
    {
        IdentityKind kind{ IdentityKind::None };
        std::uint64_t value{ 0 };

        [[nodiscard]] friend constexpr bool operator==(
            const ModuleKey&,
            const ModuleKey&) = default;
    };

    struct EmitterIdentity
    {
        std::uint32_t omodFormId{ 0 };
        std::uint32_t attachPointFormId{ 0 };
        std::uint32_t addOnNodeValue{ 0 };
        std::string_view sourceName{};
        std::uint32_t stableRow{ 0 };
    };

    struct ModuleIdentity
    {
        ModuleKey key{};
        std::uint32_t omodFormId{ 0 };
        std::uint32_t attachPointFormId{ 0 };
    };

    [[nodiscard]] std::uint64_t hashSourceName(
        std::string_view sourceName) noexcept;
    [[nodiscard]] ModuleKey makeModuleKey(
        const EmitterIdentity& identity) noexcept;
    [[nodiscard]] int selectModuleForGrip(
        std::span<const ModuleIdentity> modules,
        std::uint32_t gripOmodFormId,
        std::uint32_t gripAttachPointFormId) noexcept;

    [[nodiscard]] Vec3 transformPoint(
        const Transform& parentWorld,
        const Vec3& parentLocalPoint) noexcept;
    [[nodiscard]] bool transformDirection(
        const Transform& parentWorld,
        const Vec3& parentLocalDirection,
        Vec3& outWorldDirection) noexcept;
    [[nodiscard]] bool tryNormalize(
        const Vec3& input,
        Vec3& output) noexcept;

    class TriggerLatch
    {
    public:
        [[nodiscard]] bool update(
            bool eligible,
            bool available,
            bool held) noexcept;
        void reset() noexcept;

        [[nodiscard]] bool armed() const noexcept
        {
            return _armed;
        }

    private:
        bool _armed{ false };
        bool _wasHeld{ false };
    };
}
