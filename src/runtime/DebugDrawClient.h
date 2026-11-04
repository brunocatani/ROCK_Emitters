#pragma once

#include <RPS_UI_Framework/Client.h>
#include <RPS_UI_Framework/WorldDraw.h>
#include <Windows.h>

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
        [[nodiscard]] bool submit(const rpsui::api::world_draw::Publication& publication) noexcept
        {
            if (!bind()) return false;
            const auto result = _api->submit(_owner, &publication);
            if (result != rpsui::api::Result::Ok && _lastSubmitResult != static_cast<int>(result)) {
                logger::warn("Debug visualizer publication refused by RPS UI (result {}).", static_cast<int>(result));
            }
            _lastSubmitResult = static_cast<int>(result);
            return result == rpsui::api::Result::Ok;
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
            const auto module = GetModuleHandleW(rpsui::api::kModuleName);
            const auto query = module ?
                reinterpret_cast<rpsui::api::QueryInterfaceV1>(GetProcAddress(module, rpsui::api::kQueryExportName)) : nullptr;
            const rpsui::api::framework::Api* registry{};
            const rpsui::api::world_draw::Api* draw{};
            if (rpsui::api::acquire(query, registry) != rpsui::api::Result::Ok ||
                rpsui::api::acquire(query, draw) != rpsui::api::Result::Ok) {
                if (!_unavailableLogged) {
                    _unavailableLogged = true;
                    logger::warn("Debug visualizer unavailable: RPS UI Framework world drawing 2.0 is not loaded.");
                }
                return false;
            }
            rpsui::api::framework::ConsumerRegistration registration{};
            std::snprintf(registration.consumerId, sizeof(registration.consumerId), "%s", "rock-emitters.debug");
            std::snprintf(registration.displayName, sizeof(registration.displayName), "%s", "ROCK Emitters debug visualizer");
            rpsui::api::framework::ConsumerHandle handle{};
            const auto result = registry->registerConsumer(&registration, &handle);
            if (result != rpsui::api::Result::Ok || handle.ownerToken == 0) {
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
        const rpsui::api::world_draw::Api* _api{};
        std::uint32_t _retryCountdown{};
        std::uint64_t _owner{};
        int _lastSubmitResult{ -1 };
        bool _unavailableLogged{};
    };
}
