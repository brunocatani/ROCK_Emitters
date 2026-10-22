#pragma once

#include "RPSUIWorldDrawApi.h"

#include <cstdint>
#include <cstdio>

namespace rock_emitters
{
    // RPS UI Framework draws the optional laser debug visualizer. Without it the
    // visualizer stays hidden and every other emitter feature is unaffected.
    // Game thread (ROCK frame callback) only. The RPS UI owner is registered on
    // first use and kept for the process lifetime; no callback is installed, so
    // RPS UI never calls back into this object.
    class DebugDrawClient
    {
    public:
        [[nodiscard]] bool submit(const rpsui::sdk::WorldDrawPublicationV1& publication) noexcept
        {
            if (!bind()) return false;
            const auto result = _api->submit(_owner, &publication);
            if (result != rpsui::sdk::ResultV1::Ok && _lastSubmitResult != static_cast<int>(result)) {
                logger::warn("Debug visualizer publication refused by RPS UI (result {}).", static_cast<int>(result));
            }
            _lastSubmitResult = static_cast<int>(result);
            return result == rpsui::sdk::ResultV1::Ok;
        }

        void clear() noexcept
        {
            if (_api && _owner) (void)_api->clear(_owner);
        }

    private:
        [[nodiscard]] bool bind() noexcept
        {
            if (_api && _owner) return true;
            // About one attempt per second at 90 Hz while RPS UI is absent or refuses.
            if (_retryCountdown > 0) {
                --_retryCountdown;
                return false;
            }
            _retryCountdown = kBindRetryCalls;
            const auto* registry = rpsui::sdk::RequestApiV1();
            const auto* draw = registry ? rpsui::sdk::RequestWorldDrawApiV1() : nullptr;
            if (!draw) {
                if (!_unavailableLogged) {
                    _unavailableLogged = true;
                    logger::warn("Debug visualizer unavailable: RPS UI Framework world drawing v1 is not loaded.");
                }
                return false;
            }
            rpsui::sdk::ConsumerRegistrationV1 registration{};
            std::snprintf(registration.consumerId, sizeof(registration.consumerId), "%s", "rock-emitters.debug");
            std::snprintf(registration.displayName, sizeof(registration.displayName), "%s", "ROCK Emitters debug visualizer");
            rpsui::sdk::ConsumerHandleV1 handle{};
            const auto result = registry->registerConsumer(&registration, &handle);
            if (result != rpsui::sdk::ResultV1::Ok || handle.ownerToken == 0) {
                if (!_unavailableLogged) {
                    _unavailableLogged = true;
                    logger::warn("Debug visualizer unavailable: RPS UI consumer registration refused (result {}).",
                        static_cast<int>(result));
                }
                return false;
            }
            _api = draw;
            _owner = handle.ownerToken;
            logger::info("Debug visualizer draws through RPS UI Framework (owner {}).", _owner);
            return true;
        }

        static constexpr std::uint32_t kBindRetryCalls = 90;
        const rpsui::sdk::WorldDrawApiV1* _api{};
        std::uint32_t _retryCountdown{};
        std::uint64_t _owner{};
        int _lastSubmitResult{ -1 };
        bool _unavailableLogged{};
    };
}
