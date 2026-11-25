#include "support/CrashCaptureProtocol.h"
#include "support/CrashSnapshot.h"

#include <DbgHelp.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace
{
    struct Handle
    {
        HANDLE value{};
        ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    };
}

int wmain(int argc, wchar_t** argv)
{
    using namespace rock_emitters::crash_capture;
    if (argc != 4) return ERROR_INVALID_PARAMETER;
    const auto pid = static_cast<DWORD>(wcstoul(argv[1], nullptr, 10));
    const auto token = wcstoull(argv[2], nullptr, 10);
    wchar_t name[128]{};
    objectName(name, pid, token, L"memory");
    Handle mapping{OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name)};
    if (!mapping.value) return static_cast<int>(GetLastError());
    auto* shared = static_cast<Shared*>(MapViewOfFile(mapping.value, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
    if (!shared) return static_cast<int>(GetLastError());
    struct Unmap { void* value; ~Unmap() { UnmapViewOfFile(value); } } view{shared};
    objectName(name, pid, token, L"ready"); Handle ready{OpenEventW(EVENT_MODIFY_STATE, FALSE, name)};
    objectName(name, pid, token, L"request"); Handle request{OpenEventW(SYNCHRONIZE, FALSE, name)};
    objectName(name, pid, token, L"complete"); Handle complete{OpenEventW(EVENT_MODIFY_STATE, FALSE, name)};
    Handle parent{OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, pid)};
    const auto fail = [&](DWORD error) {
        shared->helperError = error;
        if (ready.value) SetEvent(ready.value);
        if (complete.value) SetEvent(complete.value);
        return static_cast<int>(error);
    };
    if (!ready.value || !request.value || !complete.value || !parent.value) return fail(GetLastError());
    if (shared->version != protocolVersion || shared->processId != pid) return fail(ERROR_REVISION_MISMATCH);
    try {
        const std::filesystem::path directory{argv[3]};
        if (!directory.is_absolute()) return fail(ERROR_BAD_PATHNAME);
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        if (error) return fail(static_cast<DWORD>(error.value()));
        wchar_t filename[128]{};
        swprintf_s(filename, L"ROCK_Emitters-%lu-%llu", pid, token);
        const auto prefix = directory / filename;
        // Validate the output at launch, without creating empty dump files.
        Handle report{CreateFileW((prefix.wstring() + L".txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (report.value == INVALID_HANDLE_VALUE) return fail(GetLastError());
        const auto write = [&](const char* text) { DWORD written{}; return WriteFile(report.value, text, static_cast<DWORD>(strlen(text)), &written, nullptr) != FALSE; };
        char armed[256]{};
        snprintf(armed, sizeof(armed), "ROCK Emitters automatic original-exception capture.\r\nHelperPID=%lu\r\nArmed: waiting for a matching first-chance exception or game exit.\r\n", GetCurrentProcessId());
        write(armed);
        SetEvent(ready.value);
        const HANDLE waits[]{parent.value, request.value};
        if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0 + 1 || !shared->claimed) {
            write("Game exited or capture startup was cancelled; no exception captured.\r\n");
            return 0;
        }
        MemoryBarrier();
        // Own local copies: MiniDumpWriteDump's ClientPointers=FALSE means
        // these structures belong to the helper, while ThreadId belongs to
        // the game. No injected code or debugger is needed.
        EXCEPTION_RECORD record = shared->exception;
        record.ExceptionRecord = nullptr;
        CONTEXT context = shared->context;
        EXCEPTION_POINTERS pointers{&record, &context};
        MINIDUMP_EXCEPTION_INFORMATION exception{shared->threadId, &pointers, FALSE};
        char detail[2048]{};
        SYSTEMTIME time{}; GetLocalTime(&time);
        snprintf(detail, sizeof(detail),
            "Captured %04u-%02u-%02u %02u:%02u:%02u local; PID=%lu TID=%lu\r\n"
            "Exception=0x%08lX address=%p operation=%llu target=0x%llX\r\n"
            "Weapon previous=%llu current=%llu switchAgeMs=%llu\r\n"
            "Render activity=%ld (0=idle,1=reset,2=qualification,3=drawing) thread=%ld geometry=0x%llX\r\n"
            "First-chance observation; capture always continues normal exception handling.\r\n",
            time.wYear,time.wMonth,time.wDay,time.wHour,time.wMinute,time.wSecond,pid,shared->threadId,
            record.ExceptionCode,record.ExceptionAddress,record.ExceptionInformation[0],record.ExceptionInformation[1],
            static_cast<ULONGLONG>(shared->capturedPreviousGeneration),static_cast<ULONGLONG>(shared->capturedGeneration),
            GetTickCount64()-static_cast<ULONGLONG>(shared->capturedSwitchTick),shared->capturedActivity,shared->capturedRenderThread,
            static_cast<ULONGLONG>(shared->capturedGeometry));
        write(detail);
        FlushFileBuffers(report.value);
        const auto snapshot = writeSnapshot(parent.value,*shared,(prefix.wstring()+L".snapshot").c_str());
        char snapshotStatus[192]{};
        snprintf(snapshotStatus,sizeof(snapshotStatus),"Independent snapshot result=%lu pages=%lu modules=%lu moduleError=%lu\r\n",
            snapshot.error,snapshot.pages,snapshot.modules,snapshot.moduleError);
        write(snapshotStatus);
        FlushFileBuffers(report.value);
        MINIDUMP_USER_STREAM stream{CommentStreamA, static_cast<ULONG>(strlen(detail)+1), detail};
        MINIDUMP_USER_STREAM_INFORMATION streams{1, &stream};
        Handle dump{CreateFileW((prefix.wstring() + L".dmp").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
        DWORD result = ERROR_SUCCESS;
        if (dump.value == INVALID_HANDLE_VALUE) result = GetLastError();
        // Every thread's stack and the memory those stacks point to. Never all
        // private memory: the game holds more than a minidump's 32-bit file
        // offsets reach, and DbgHelp then fails the whole dump (E_INVALIDARG).
        else if (!MiniDumpWriteDump(parent.value, pid, dump.value,
            static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithFullMemoryInfo | MiniDumpIgnoreInaccessibleMemory),
            &exception, &streams, nullptr)) result = GetLastError();
        char status[128]{};
        snprintf(status, sizeof(status), "MiniDumpWriteDump result=%lu; complete=%s\r\n", result, result ? "false" : "true");
        write(status);
        FlushFileBuffers(report.value);
        shared->helperError = result;
        SetEvent(complete.value);
        return static_cast<int>(result);
    } catch (...) {
        return fail(ERROR_UNHANDLED_EXCEPTION);
    }
}
