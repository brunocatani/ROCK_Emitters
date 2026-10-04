#include "support/CrashCapture.h"
#include "support/CrashCaptureProtocol.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace rock_emitters::crash_capture
{
    namespace
    {
        // F4SE never unloads this plugin during gameplay. Handles and the VEH
        // share process lifetime; the OS closes them on exit, which also wakes
        // the helper. Failed startup cleans up before publishing any state.
        struct Capture
        {
            Shared* shared{};
            HANDLE mapping{}, requested{}, completed{}, helper{};
            HMODULE d3d{}, executable{};
        };
        Capture capture;
        std::atomic<Shared*> published{};

        LONG CALLBACK onException(EXCEPTION_POINTERS* pointers) noexcept
        {
            auto* shared = published.load(std::memory_order_acquire);
            if (!shared || !pointers || !pointers->ExceptionRecord || !pointers->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
            const auto& record = *pointers->ExceptionRecord;
            if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
            // A broken virtual call can fault while reading its vtable, while
            // fetching the call target, or while executing that target. Capture
            // all read/write/execute AVs in the game and D3D11, plus execute AVs
            // elsewhere. Filtering on execute alone missed the native cleanup
            // worker's null-vtable read at Fallout4VR+1DD4E83.
            // Guarded reads in other DLLs remain outside this first-chance scope.
            MEMORY_BASIC_INFORMATION memory{};
            const bool inNativeModule = VirtualQuery(record.ExceptionAddress, &memory, sizeof(memory)) &&
                (memory.AllocationBase == capture.executable || (capture.d3d && memory.AllocationBase == capture.d3d));
            if (record.ExceptionInformation[0] != 8 && !inNativeModule) return EXCEPTION_CONTINUE_SEARCH;
            if (InterlockedCompareExchange(&shared->claimed, 1, 0)) return EXCEPTION_CONTINUE_SEARCH;
            if (WaitForSingleObject(capture.helper, 0) != WAIT_TIMEOUT) return EXCEPTION_CONTINUE_SEARCH;
            shared->threadId = GetCurrentThreadId();
            shared->exception = record;
            shared->exception.ExceptionRecord = nullptr;
            shared->context = *pointers->ContextRecord;
            // Shared owns only the fixed CONTEXT record, not its variable-size
            // XSTATE extension. Do not advertise uncopied extension storage to
            // an out-of-process dump reader. Integer/control/FPU state remains.
            shared->context.ContextFlags &= CONTEXT_ALL;
            shared->capturedActivity = InterlockedCompareExchange(&shared->activity, 0, 0);
            shared->capturedRenderThread = InterlockedCompareExchange(&shared->renderThread, 0, 0);
            shared->capturedGeneration = InterlockedCompareExchange64(&shared->generation, 0, 0);
            shared->capturedPreviousGeneration = InterlockedCompareExchange64(&shared->previousGeneration, 0, 0);
            shared->capturedSwitchTick = InterlockedCompareExchange64(&shared->switchTick, 0, 0);
            shared->capturedGeometry = InterlockedCompareExchange64(&shared->geometry, 0, 0);
            // No logging, allocation, symbol lookup, D3D calls, or dump writing
            // on the faulting thread. A bounded wait keeps the original stack
            // alive while the separate process writes the dump.
            MemoryBarrier();
            if (SetEvent(capture.requested)) {
                const HANDLE waits[]{capture.completed, capture.helper};
                WaitForMultipleObjects(2, waits, FALSE, captureTimeoutMs);
            }
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }

    DWORD start(const wchar_t* helper, const wchar_t* directory) noexcept
    {
        if (published.load(std::memory_order_acquire)) return ERROR_SUCCESS;
        if (!helper || !directory || !*directory) return ERROR_INVALID_PARAMETER;
        const DWORD pid = GetCurrentProcessId();
        const ULONGLONG token = GetTickCount64();
        wchar_t mappingName[128]{}, requestName[128]{}, completeName[128]{}, readyName[128]{};
        objectName(mappingName, pid, token, L"memory");
        objectName(requestName, pid, token, L"request");
        objectName(completeName, pid, token, L"complete");
        objectName(readyName, pid, token, L"ready");
        Capture pending;
        HANDLE ready{};
        const auto cleanup = [&] {
            if (pending.shared) UnmapViewOfFile(pending.shared);
            for (HANDLE handle : {pending.mapping, pending.requested, pending.completed, pending.helper, ready}) if (handle) CloseHandle(handle);
        };
        pending.mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Shared), mappingName);
        if (pending.mapping) pending.shared = static_cast<Shared*>(MapViewOfFile(pending.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
        pending.requested = CreateEventW(nullptr, TRUE, FALSE, requestName);
        pending.completed = CreateEventW(nullptr, TRUE, FALSE, completeName);
        ready = CreateEventW(nullptr, TRUE, FALSE, readyName);
        if (!pending.shared || !pending.requested || !pending.completed || !ready) {
            const auto error = GetLastError(); cleanup(); return error ? error : ERROR_NOT_ENOUGH_MEMORY;
        }
        *pending.shared = Shared{};
        pending.shared->processId = pid;
        wchar_t command[4096]{};
        // Both paths are local configuration, never console/shell input.
        if (wcschr(helper, L'"') || wcschr(directory, L'"') ||
            swprintf_s(command, L"\"%s\" %lu %llu \"%s\"", helper, pid, token, directory) < 0) {
            cleanup(); return ERROR_INVALID_PARAMETER;
        }
        STARTUPINFOW startup{sizeof(startup)};
        startup.dwFlags = STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(helper, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
            const auto error = GetLastError(); cleanup(); return error;
        }
        CloseHandle(process.hThread);
        pending.helper = process.hProcess;
        const HANDLE waits[]{ready, pending.helper};
        const auto result = WaitForMultipleObjects(2, waits, FALSE, 5000);
        if (result != WAIT_OBJECT_0 || pending.shared->helperError) {
            const auto error = pending.shared->helperError ? pending.shared->helperError : ERROR_TIMEOUT;
            // A helper that missed startup is woken so it exits without a dump.
            SetEvent(pending.requested);
            cleanup(); return error;
        }
        pending.d3d = GetModuleHandleW(L"d3d11.dll");
        pending.executable = GetModuleHandleW(nullptr);
        capture = pending;
        published.store(pending.shared, std::memory_order_release);
        if (!AddVectoredExceptionHandler(1, onException)) {
            const auto error = GetLastError();
            published.store(nullptr, std::memory_order_release);
            SetEvent(pending.requested); cleanup(); capture = {}; return error;
        }
        CloseHandle(ready);
        return ERROR_SUCCESS;
    }

    void weaponChanged(std::uint64_t generation) noexcept
    {
        if (auto* shared = published.load(std::memory_order_acquire)) {
            const auto previous = InterlockedExchange64(&shared->generation, static_cast<LONG64>(generation));
            InterlockedExchange64(&shared->previousGeneration, previous);
            InterlockedExchange64(&shared->switchTick, static_cast<LONG64>(GetTickCount64()));
        }
    }

    void renderActivity(RenderActivity activity, std::uintptr_t geometry) noexcept
    {
        if (auto* shared = published.load(std::memory_order_acquire)) {
            InterlockedExchange(&shared->renderThread, static_cast<LONG>(GetCurrentThreadId()));
            InterlockedExchange64(&shared->geometry, static_cast<LONG64>(geometry));
            InterlockedExchange(&shared->activity, static_cast<LONG>(activity));
        }
    }
}
