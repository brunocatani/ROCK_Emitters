#pragma once

#include <ROCK/Client.h>
#include <ROCK/Collision.h>
#include <ROCK/Input.h>
#include <ROCK/Weapon.h>
#include <ROCK/WeaponParts.h>

namespace rock_emitters
{
    // Connect during F4SE startup, before ROCK establishes its animation owner
    // thread. After registration, only that thread may close the connection.
    // The owning runtime and callback userdata have plugin-process lifetime.
    class RockConnection
    {
    public:
        [[nodiscard]] rock::api::Status connect(
            rock::api::QueryInterfaceV1 query,
            rock::api::core::FrameCallback callback,
            void* userData) noexcept
        {
            using namespace rock::api;
            if (_callbackToken != 0) {
                return Status::Ok;
            }
            if (!query || !callback || !userData) {
                return Status::InvalidArgument;
            }
            // A failed teardown retains its owner. Retire it successfully
            // before retrying, rather than calling Client::connect into Busy.
            if (const auto status = close(); status != Status::Ok) {
                return status;
            }

            auto status = _client.connect(query, "ROCK Emitters");
            if (status == Status::Ok) {
                status = _client.acquire(
                    static_cast<std::uint32_t>(core::Permission::Read) |
                        static_cast<std::uint32_t>(core::Permission::Callbacks),
                    _core);
            }
            if (status == Status::Ok) {
                status = _client.acquire(
                    static_cast<std::uint32_t>(weapon::Permission::Read),
                    _weapon);
            }
            if (status == Status::Ok) {
                status = _client.acquire(
                    static_cast<std::uint32_t>(collision::Permission::Read),
                    _collision);
            }
            if (status == Status::Ok) {
                // Sight correction and the laser dot continue without Input;
                // only automatic accessory control needs the support trigger.
                const auto inputStatus = _client.acquire(input::kSupportedPermissions, _input);
                if (inputStatus != Status::Ok) _input=nullptr;
                // Grip owners: the trigger is left to a mod whose part target
                // holds the support grip. Without it the trigger is never yielded.
                const auto partsStatus = _client.acquire(
                    static_cast<std::uint32_t>(weaponparts::Permission::Read), _parts);
                if (partsStatus != Status::Ok) _parts=nullptr;
            }
            if (status == Status::Ok) {
                status = _core->registerFrameCallback(
                    _client.owner(), callback, userData, &_callbackToken);
            }
            if (status != Status::Ok) {
                const auto cleanup = close();
                if (cleanup != Status::Ok) {
                    return cleanup;
                }
            }
            return status;
        }

        [[nodiscard]] rock::api::Status close() noexcept
        {
            const auto status = _client.close();
            if (status != rock::api::Status::Ok &&
                status != rock::api::Status::OwnerNotRegistered) {
                return status;
            }
            _core = nullptr;
            _weapon = nullptr;
            _input = nullptr;
            _collision = nullptr;
            _parts = nullptr;
            _callbackToken = 0;
            return rock::api::Status::Ok;
        }

        [[nodiscard]] const rock::api::input::Api* input() const noexcept { return _input; }
        [[nodiscard]] rock::api::OwnerToken owner() const noexcept { return _client.owner(); }
        [[nodiscard]] std::uint64_t callbackToken() const noexcept { return _callbackToken; }
        [[nodiscard]] const rock::api::weapon::Api* weapon() const noexcept { return _weapon; }
        [[nodiscard]] const rock::api::collision::Api* collision() const noexcept { return _collision; }
        [[nodiscard]] const rock::api::weaponparts::Api* parts() const noexcept { return _parts; }

    private:
        rock::api::Client _client;
        const rock::api::core::Api* _core{};
        const rock::api::weapon::Api* _weapon{};
        const rock::api::input::Api* _input{};
        const rock::api::collision::Api* _collision{};
        const rock::api::weaponparts::Api* _parts{};
        std::uint64_t _callbackToken{};
    };
}
