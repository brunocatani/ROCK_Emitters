#pragma once

#include <ROCK/Client.h>
#include <ROCK/Collision.h>
#include <ROCK/Diagnostics.h>
#include <ROCK/Weapon.h>
#include <ROCK/InputV1_5.h>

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
            rock::api::core::FrameCallbackV1 callback,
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
                    static_cast<std::uint32_t>(core::PermissionV1::Read) |
                        static_cast<std::uint32_t>(core::PermissionV1::Callbacks),
                    _core);
            }
            if (status == Status::Ok) {
                status = _client.acquire(
                    static_cast<std::uint32_t>(weapon::PermissionV1::Read),
                    _weapon);
            }
            if (status == Status::Ok) {
                status = _client.acquire(
                    static_cast<std::uint32_t>(collision::PermissionV1::Read),
                    _collision);
            }
            if (status == Status::Ok) {
                status = _client.acquire(
                    static_cast<std::uint32_t>(diagnostics::PermissionV1::Write),
                    _diagnostics);
            }
            if (status == Status::Ok) {
                // Sight correction continues on older providers. Automatic
                // accessory control opts into Input 1.5 only when available.
                const auto inputStatus = _client.acquire(input::kSupportedPermissions, _input);
                if (inputStatus != Status::Ok) _input=nullptr;
            }
            if (status == Status::Ok) {
                status = _core->registerFrameCallbackForOwnerV1(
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
            _diagnostics = nullptr;
            _callbackToken = 0;
            return rock::api::Status::Ok;
        }

        [[nodiscard]] const rock::api::input::v1_5::Api* input() const noexcept { return _input; }
        [[nodiscard]] rock::api::OwnerToken owner() const noexcept { return _client.owner(); }
        [[nodiscard]] std::uint64_t callbackToken() const noexcept { return _callbackToken; }
        [[nodiscard]] const rock::api::weapon::ApiV1* weapon() const noexcept { return _weapon; }
        [[nodiscard]] const rock::api::collision::ApiV1* collision() const noexcept { return _collision; }
        [[nodiscard]] const rock::api::diagnostics::ApiV1* diagnostics() const noexcept { return _diagnostics; }

    private:
        rock::api::Client _client;
        const rock::api::core::ApiV1* _core{};
        const rock::api::weapon::ApiV1* _weapon{};
        const rock::api::input::v1_5::Api* _input{};
        const rock::api::collision::ApiV1* _collision{};
        const rock::api::diagnostics::ApiV1* _diagnostics{};
        std::uint64_t _callbackToken{};
    };
}
