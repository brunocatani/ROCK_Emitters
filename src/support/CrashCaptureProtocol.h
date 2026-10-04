#pragma once

#include <Windows.h>
#include <cstdint>
#include <cstdio>

namespace rock_emitters::crash_capture
{
    inline constexpr DWORD protocolVersion = 1;
    inline constexpr DWORD captureTimeoutMs = 30000;
    struct Shared
    {
        DWORD version{protocolVersion};
        DWORD processId{};
        DWORD threadId{};
        DWORD helperError{};
        volatile LONG claimed{};
        volatile LONG activity{};
        volatile LONG renderThread{};
        alignas(8) volatile LONG64 generation{};
        volatile LONG64 previousGeneration{};
        volatile LONG64 switchTick{};
        volatile LONG64 geometry{};
        LONG capturedActivity{}, capturedRenderThread{};
        LONG64 capturedGeneration{}, capturedPreviousGeneration{}, capturedSwitchTick{}, capturedGeometry{};
        EXCEPTION_RECORD exception{};
        CONTEXT context{};
    };

    // Names contain only our PID and startup tick. The mapping and events are
    // opened by the child; no game handles are inherited by the helper.
    inline void objectName(wchar_t (&output)[128], DWORD pid, ULONGLONG token, const wchar_t* suffix) noexcept
    {
        swprintf_s(output, L"Local\\ROCK_Emitters_%lu_%llu_%s", pid, token, suffix);
    }
}
