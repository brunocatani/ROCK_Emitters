#include "PCH.h"

#include "mods-config/ModsConfigClient.h"

#include "mods-config/ModsConfigFO4Api.h"
#include "runtime/EmitterConfig.h"
#include "runtime/LaserRuntime.h"

#include <format>
#include <string>
#include <type_traits>
#include <variant>

namespace rock_emitters::mods_config_client
{
    namespace
    {
        using ::mods_config::api::Change;
        using ::mods_config::api::MenuEventType;
        using ::mods_config::api::ModsConfigFO4Client;
        using ::mods_config::api::Saved;
        using ::mods_config::api::Value;

        // The modName of the config spec.
        constexpr const char* kModName = "ROCK_Emitters";

        bool g_connected = false;

        EmitterConfig& config() noexcept { return LaserRuntime::get().config(); }

        /**
         * A value of the menu as the text ROCK_Emitters.toml holds for it.
         */
        std::string valueText(const Value& value)
        {
            return std::visit(
                [](const auto& held) -> std::string {
                    using Held = std::decay_t<decltype(held)>;
                    if constexpr (std::is_same_v<Held, bool>)
                        return held ? "true" : "false";
                    else if constexpr (std::is_same_v<Held, std::string>)
                        return held;
                    else
                        return std::format("{}", held);
                },
                value);
        }

        /**
         * A live setting's preview, or its Discard back to the file's value. Every option is a [Main] key.
         */
        void onChange(const Change& change)
        {
            try {
                if (change.filePath.empty() || change.path.size() != 2 || change.path[0] != EmitterConfig::kTable)
                    return;
                const auto key = change.path[1];
                if (change.discard)
                    config().discardPreviewValue(key);
                else if (!config().setPreviewValue(key, valueText(change.value)))
                    logger::warn("Mods Config previewed {}, which ROCK Emitters does not read.", key);
            } catch (const std::exception& error) {
                logger::warn("ROCK Emitters could not take a Mods Config preview: {}.", error.what());
            }
        }

        /**
         * A Save wrote the file: the previews end, and the file is read at once instead of at the next check, so
         * the saved values follow the previews without a gap of the old ones.
         */
        void onSaved(const Saved&)
        {
            try {
                config().clearPreviewValues();
                config().requestImmediateReload();
            } catch (const std::exception& error) {
                logger::warn("ROCK Emitters could not take a Mods Config Save: {}.", error.what());
            }
        }

        /**
         * The menu closing ends every preview, should a Discard not have come for one.
         */
        void onMenuEvent(MenuEventType event, std::string_view)
        {
            if (event != MenuEventType::MenuClosed)
                return;
            try {
                config().clearPreviewValues();
            } catch (const std::exception& error) {
                logger::warn("ROCK Emitters could not end the Mods Config previews: {}.", error.what());
            }
        }

        /**
         * Mods Config's F4SE message after a Save, sent to each plugin of the spec's `f4sePluginRequirements`. The
         * client learns of Saves through `onSaved`, so it ignores the message; without a listener F4SE logs a failed
         * dispatch.
         */
        void onModsConfigMessage(F4SE::MessagingInterface::Message*) {}
    }

    void connect() noexcept
    {
        if (g_connected)
            return;
        g_connected = true;
        try {
            auto& client = ModsConfigFO4Client::get();
            client.addState("modVersion", [] { return std::optional<Value>(std::string(Version::NAME)); });
            client.subscribeToChanges(&onChange);
            client.subscribeToSaves(&onSaved);
            client.subscribeToMenuEvents(&onMenuEvent);
            if (const auto* messaging = F4SE::GetMessagingInterface())
                (void)messaging->RegisterListener(&onModsConfigMessage, ::mods_config::api::MODS_CONFIG_FO4_F4SE_NAME);
            if (const int error = client.connect(kModName); error != 0)
                logger::info("Mods Config FO4 VR not connected ({}); ROCK Emitters reads its file alone.", error);
            else
                logger::info("Connected to Mods Config FO4 VR (API {}).", client.apiVersion());
        } catch (const std::exception& error) {
            logger::warn("Connecting to Mods Config FO4 VR failed: {}.", error.what());
        }
    }
}
