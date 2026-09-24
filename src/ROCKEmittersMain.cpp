#include "PCH.h"

#include "runtime/LaserRuntime.h"

#include <Windows.h>

namespace
{
    void reportPluginBoundaryFailure(
        const char* boundary,
        const char* detail) noexcept
    {
        char message[512]{};
        const int written = std::snprintf(
            message,
            sizeof(message),
            "ROCK Emitters: unhandled exception in %s%s%s\n",
            boundary ? boundary : "plugin boundary",
            detail ? ": " : "",
            detail ? detail : "");
        if (written > 0) {
            ::OutputDebugStringA(message);
        }
    }

    void f4seMessageHandler(
        F4SE::MessagingInterface::Message* message) noexcept
    {
        if (!message) {
            return;
        }

        try {
            switch (message->type) {
            case F4SE::MessagingInterface::kPostLoad:
            case F4SE::MessagingInterface::kPostPostLoad:
            case F4SE::MessagingInterface::kGameLoaded:
            case F4SE::MessagingInterface::kGameDataReady:
            case F4SE::MessagingInterface::kPostLoadGame:
            case F4SE::MessagingInterface::kNewGame:
                rock_emitters::LaserRuntime::get().start();
                break;
            case F4SE::MessagingInterface::kPreLoadGame:
                rock_emitters::LaserRuntime::get().requestSessionReset();
                break;
            default:
                break;
            }
        } catch (const std::exception& error) {
            reportPluginBoundaryFailure("F4SE message", error.what());
        } catch (...) {
            reportPluginBoundaryFailure("F4SE message", nullptr);
        }
    }
}

extern "C" DLLEXPORT bool F4SEAPI F4SEPlugin_Query(
    const F4SE::QueryInterface* a_f4se,
    F4SE::PluginInfo* a_info) noexcept
{
    try {
        if (!a_f4se || !a_info) {
            return false;
        }

        rock_emitters::logger::init();
        rock_emitters::logger::info(
            "=== ROCK Emitters v{} query ===",
            Version::NAME);

        a_info->infoVersion = F4SE::PluginInfo::kVersion;
        a_info->name = "ROCK_Emitters";
        a_info->version = static_cast<std::uint32_t>(
            Version::MAJOR * 10000 +
            Version::MINOR * 100 +
            Version::PATCH);

        if (a_f4se->IsEditor()) {
            rock_emitters::logger::critical(
                "Editor runtime is unsupported.");
            return false;
        }
        if (!REL::Module::IsVR()) {
            rock_emitters::logger::critical(
                "Fallout 4 VR runtime is required.");
            return false;
        }

        // F4SEVR exposes its flat-compatible loader API version here. This is
        // a different version domain from Fallout4VR.exe itself.
        const auto requiredRuntime = F4SE::RUNTIME_1_10_138;
        if (a_f4se->RuntimeVersion() < requiredRuntime) {
            rock_emitters::logger::critical(
                "Unsupported F4SE compatibility runtime {} (need >= {}).",
                a_f4se->RuntimeVersion().string(),
                requiredRuntime.string());
            return false;
        }

        const auto executableVersion = REL::Module::get().version();
        if (executableVersion != F4SE::RUNTIME_VR_1_2_72) {
            rock_emitters::logger::critical(
                "Only Fallout4VR.exe 1.2.72 is supported; executable={}, "
                "F4SE compatibility runtime={}.",
                executableVersion.string(),
                a_f4se->RuntimeVersion().string());
            return false;
        }

        rock_emitters::logger::info(
            "Runtime gate passed: Fallout4VR.exe {}, "
            "F4SE compatibility runtime {}.",
            executableVersion.string(),
            a_f4se->RuntimeVersion().string());
        return true;
    } catch (const std::exception& error) {
        reportPluginBoundaryFailure("F4SEPlugin_Query", error.what());
        return false;
    } catch (...) {
        reportPluginBoundaryFailure("F4SEPlugin_Query", nullptr);
        return false;
    }
}

extern "C" DLLEXPORT bool F4SEAPI F4SEPlugin_Load(
    const F4SE::LoadInterface* a_f4se) noexcept
{
    try {
        if (!a_f4se) {
            return false;
        }
        F4SE::Init(a_f4se, false);

        const auto* messaging = F4SE::GetMessagingInterface();
        if (!messaging ||
            !messaging->RegisterListener(f4seMessageHandler)) {
            rock_emitters::logger::critical(
                "F4SE messaging registration failed.");
            return false;
        }

        rock_emitters::LaserRuntime::get().start();
        rock_emitters::logger::info(
            "ROCK Emitters loaded; waiting for ROCK V1 muzzle and "
            "world-raycast services. Native surface-dot rendering is "
            "enabled independently from the optional debug visualizer.");
        return true;
    } catch (const std::exception& error) {
        reportPluginBoundaryFailure("F4SEPlugin_Load", error.what());
        return false;
    } catch (...) {
        reportPluginBoundaryFailure("F4SEPlugin_Load", nullptr);
        return false;
    }
}
