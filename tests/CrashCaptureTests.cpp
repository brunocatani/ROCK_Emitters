#include "support/CrashCapture.h"
#include "support/CrashSnapshot.h"

#include <DbgHelp.h>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
    constexpr std::array<char,32> sentinel{"Emitter original heap evidence"};
    __declspec(noinline) bool invalidExecute(void* target, void* evidence)
    {
        __try { reinterpret_cast<void (*)(void*)>(target)(evidence); }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return true; }
        return false;
    }
    __declspec(noinline) bool invalidVirtualRelease(void* object)
    {
        __try {
            auto** table = *static_cast<void***>(object);
            reinterpret_cast<void (*)(void*)>(table[2])(object);
        } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return true; }
        return false;
    }
    bool ignoredRead()
    {
        // A guarded read outside the executable/D3D modules must not consume
        // capture. The two-instruction fixture lives in its own RX allocation.
        auto* code = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!code) return false;
        constexpr unsigned char readAndReturn[]{0x8B,0x01,0xC3}; // mov eax,[rcx]; ret
        memcpy(code, readAndReturn, sizeof(readAndReturn));
        DWORD previous{};
        if (!VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &previous)) { VirtualFree(code, 0, MEM_RELEASE); return false; }
        FlushInstructionCache(GetCurrentProcess(), code, sizeof(readAndReturn));
        const bool caught = invalidExecute(code, reinterpret_cast<void*>(4));
        VirtualFree(code, 0, MEM_RELEASE);
        return caught;
    }
    bool require(bool condition, const char* message)
    {
        if (!condition) std::fprintf(stderr, "%s\n", message);
        return condition;
    }
}

int wmain(int argc, wchar_t** argv)
{
    using namespace rock_emitters::crash_capture;
    if (argc == 4 && (std::wstring_view(argv[1]) == L"--child" || std::wstring_view(argv[1]) == L"--read" ||
        std::wstring_view(argv[1]) == L"--large" || std::wstring_view(argv[1]) == L"--clean")) {
        if (start(L"F:\\no-such-emitters-capture.exe", argv[3]) == ERROR_SUCCESS) return 10;
        if (start(argv[2], argv[3]) != ERROR_SUCCESS) return 11;
        if (std::wstring_view(argv[1]) == L"--clean") return 0;
        // Like the game: more than 4 GiB of private memory in large and small
        // ranges. DbgHelp cuts a memory list just below 4 GiB without counting
        // the data before it, so small ranges fill it past the 32-bit file
        // offsets. Committed and never touched, they cost commit charge only.
        // The reserved gap after each one keeps DbgHelp from merging them.
        if (std::wstring_view(argv[1]) == L"--large") {
            const auto ranges = [](int count, SIZE_T bytes) {
                for (int i = 0; i < count; ++i) {
                    auto* range = VirtualAlloc(nullptr, 2 * bytes, MEM_RESERVE, PAGE_READWRITE);
                    if (!range || !VirtualAlloc(range, bytes, MEM_COMMIT, PAGE_READWRITE)) return false;
                }
                return true;
            };
            if (!ranges(1800, 2u << 20) || !ranges(12000, 64u << 10)) return 24;
        }
        weaponChanged(123); weaponChanged(456);
        renderActivity(RenderActivity::QualificationReset, 0x12345678);
        if (!ignoredRead()) return 12;
        auto* memory = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!memory) return 13;
        // The vtable pointer is null; payload bytes after it prove that the
        // object survives in the dump even though the virtual call cannot run.
        memcpy(static_cast<char*>(memory)+8, sentinel.data(), sentinel.size());
        const bool caught = std::wstring_view(argv[1]) == L"--read" ? invalidVirtualRelease(memory) : invalidExecute(memory, memory);
        VirtualFree(memory, 0, MEM_RELEASE);
        return caught ? 0 : 14;
    }
    const bool readTest = argc == 4 && std::wstring_view(argv[3]) == L"--read-test";
    const bool largeTest = argc == 4 && std::wstring_view(argv[3]) == L"--large-test";
    if (argc != 3 && !readTest && !largeTest) return 1;
    const auto output = std::filesystem::path(argv[2]) / (std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(output);
    wchar_t self[32768]{};
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    std::wstring command = L"\"" + std::wstring(self) + (readTest ? L"\" --read \"" : largeTest ? L"\" --large \"" : L"\" --child \"") + argv[1] + L"\" \"" + output.wstring() + L"\"";
    STARTUPINFOW startup{sizeof(startup)}; PROCESS_INFORMATION process{};
    if (!require(CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != FALSE, "Cannot launch capture test child")) return 2;
    CloseHandle(process.hThread);
    const auto wait = WaitForSingleObject(process.hProcess, 45000);
    DWORD result{}; GetExitCodeProcess(process.hProcess, &result); CloseHandle(process.hProcess);
    if (!require(wait == WAIT_OBJECT_0 && result == 0, "Exception handler did not continue to child SEH")) return 3;
    std::filesystem::path dumpPath, reportPath, snapshotPath;
    for (const auto& entry : std::filesystem::directory_iterator(output)) {
        if (entry.path().extension() == L".dmp") dumpPath = entry.path();
        if (entry.path().extension() == L".txt") reportPath = entry.path();
        if (entry.path().extension() == L".snapshot") snapshotPath = entry.path();
    }
    if (!require(!dumpPath.empty() && !reportPath.empty(), "Automatic helper produced no dump/report")) return 4;
    if (!require(!snapshotPath.empty(), "Independent snapshot missing")) return 21;
    std::ifstream snapshot(snapshotPath,std::ios::binary);
    SnapshotHeader snapshotHeader; Shared saved;
    snapshot.read(reinterpret_cast<char*>(&snapshotHeader),sizeof(snapshotHeader));
    snapshot.read(reinterpret_cast<char*>(&saved),sizeof(saved));
    if (!require(snapshotHeader.complete == 1 && snapshotHeader.pageCount && snapshotHeader.moduleCount &&
        snapshotHeader.sharedBytes == sizeof(Shared) && saved.context.Rip == reinterpret_cast<std::uint64_t>(saved.exception.ExceptionAddress) &&
        saved.exception.ExceptionInformation[0] == (readTest ? 0u : 8u) && !(saved.context.ContextFlags & 0x40), "Invalid independent snapshot context")) return 22;
    bool snapshotObject=false, snapshotStack=false;
    for (DWORD i=0;i<snapshotHeader.pageCount;++i) {
        SnapshotPage page; snapshot.read(reinterpret_cast<char*>(&page),sizeof(page));
        if (saved.context.Rsp>=page.address && saved.context.Rsp+8<=page.address+page.size) snapshotStack=true;
        if (saved.context.Rcx>=page.address && saved.context.Rcx+8+sentinel.size()<=page.address+page.size)
            snapshotObject=memcmp(page.bytes.data()+saved.context.Rcx-page.address+8,sentinel.data(),sentinel.size()) == 0;
    }
    if (!require(snapshotObject && snapshotStack, "Independent snapshot lost stack or original object")) return 23;
    std::ifstream report(reportPath); const std::string text{std::istreambuf_iterator<char>(report), {}};
    if (!require(text.find("current=456") != std::string::npos && text.find("previous=123") != std::string::npos &&
        text.find("activity=1") != std::string::npos && text.find("complete=true") != std::string::npos, "Report missed transition or dump failed")) return 5;
    std::ifstream dump(dumpPath, std::ios::binary);
    std::vector<char> bytes{std::istreambuf_iterator<char>(dump), {}};
    MINIDUMP_DIRECTORY* directory{}; void* stream{}; ULONG size{};
    if (!require(MiniDumpReadDumpStream(bytes.data(), ExceptionStream, &directory, &stream, &size) != FALSE, "Dump has no original exception stream")) return 6;
    const auto* exception = static_cast<const MINIDUMP_EXCEPTION_STREAM*>(stream);
    const auto* context = reinterpret_cast<const CONTEXT*>(bytes.data() + exception->ThreadContext.Rva);
    if (!require(exception->ExceptionRecord.ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        exception->ExceptionRecord.ExceptionInformation[0] == (readTest ? 0u : 8u) &&
        context->Rip == exception->ExceptionRecord.ExceptionAddress && !(context->ContextFlags & 0x40) &&
        (readTest ? exception->ExceptionRecord.ExceptionInformation[1] == 0x10 : context->Rcx == context->Rip),
        "Dump context describes capture code instead of the actual invalid call")) return 7;
    if (!require(MiniDumpReadDumpStream(bytes.data(), MemoryListStream, &directory, &stream, &size) != FALSE, "Dump lacks a memory list")) return 8;
    const auto* memory = static_cast<const MINIDUMP_MEMORY_LIST*>(stream);
    bool found = false;
    for (ULONG i = 0; i < memory->NumberOfMemoryRanges; ++i) {
        const auto& range = memory->MemoryRanges[i];
        if (context->Rcx >= range.StartOfMemoryRange && context->Rcx + 8 + sentinel.size() <= range.StartOfMemoryRange + range.Memory.DataSize) {
            found = memcmp(bytes.data()+range.Memory.Rva+context->Rcx+8-range.StartOfMemoryRange, sentinel.data(), sentinel.size()) == 0;
        }
    }
    if (!require(found, "Original register-referenced heap object was not captured")) return 9;
    const auto cleanOutput = output / L"normal-exit";
    command = L"\"" + std::wstring(self) + L"\" --clean \"" + argv[1] + L"\" \"" + cleanOutput.wstring() + L"\"";
    if (!require(CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != FALSE, "Cannot launch normal-exit child")) return 15;
    CloseHandle(process.hThread);
    const auto cleanWait = WaitForSingleObject(process.hProcess, 10000);
    GetExitCodeProcess(process.hProcess, &result); CloseHandle(process.hProcess);
    if (!require(cleanWait == WAIT_OBJECT_0 && result == 0, "Normal-exit child failed")) return 16;
    for (const auto& entry : std::filesystem::directory_iterator(cleanOutput)) {
        if (!require(entry.path().extension() == L".txt", "Normal exit unexpectedly generated a dump")) return 17;
        std::ifstream cleanReport(entry.path()); const std::string cleanText{std::istreambuf_iterator<char>(cleanReport), {}};
        const auto position = cleanText.find("HelperPID=");
        if (!require(position != std::string::npos, "Normal-exit capture did not arm")) return 18;
        const auto helperPid = static_cast<DWORD>(std::stoul(cleanText.substr(position+10)));
        const auto helper = OpenProcess(SYNCHRONIZE, FALSE, helperPid);
        if (helper) {
            const auto stopped = WaitForSingleObject(helper, 5000); CloseHandle(helper);
            if (!require(stopped == WAIT_OBJECT_0, "Capture helper survived game exit")) return 19;
        } else if (!require(GetLastError() == ERROR_INVALID_PARAMETER, "Cannot verify helper exit")) return 20;
    }
    std::puts("Automatic capture preserved the original fault/context/heap and weapon transition; guarded reads were ignored and normal SEH continued.");
    return 0;
}
