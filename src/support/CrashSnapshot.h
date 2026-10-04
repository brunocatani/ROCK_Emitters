#pragma once

#include "support/CrashCaptureProtocol.h"
#include <TlHelp32.h>
#include <algorithm>
#include <array>
#include <cstring>

namespace rock_emitters::crash_capture
{
    // Bounded evidence saved BEFORE DbgHelp runs. File order: Header, Shared,
    // pageCount Page records, moduleCount Module records. Versioned private
    // x64 diagnostic format; readers reject incomplete or mismatched captures.
    struct SnapshotHeader
    {
        char magic[8]{'R','O','C','K','S','N','A','P'};
        DWORD version{1}, sharedBytes{sizeof(Shared)};
        DWORD pageCount{}, moduleCount{}, moduleError{}, complete{};
    };
    struct SnapshotPage
    {
        std::uint64_t address{};
        DWORD size{}, error{};
        std::array<std::byte,4096> bytes{};
    };
    struct SnapshotModule
    {
        std::uint64_t base{};
        DWORD imageSize{}, reserved{};
        wchar_t path[MAX_PATH]{};
    };
    struct SnapshotResult { DWORD error{}, pages{}, modules{}, moduleError{}; };
    static_assert(sizeof(SnapshotHeader) == 32 && sizeof(SnapshotPage) == 4112 && sizeof(SnapshotModule) == 536);
    static_assert(sizeof(Shared) == 1488 && offsetof(Shared,exception) == 104 && offsetof(Shared,context) == 256);

    inline SnapshotResult writeSnapshot(HANDLE process, const Shared& shared, const wchar_t* path) noexcept
    {
        SnapshotResult result;
        const HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) { result.error = GetLastError(); return result; }
        struct Close { HANDLE value; ~Close() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); } } close{file};
        const auto write = [&](const void* data, DWORD bytes) {
            DWORD written{};
            if (!WriteFile(file, data, bytes, &written, nullptr) || written != bytes) {
                result.error = GetLastError(); if (!result.error) result.error = ERROR_WRITE_FAULT;
                return false;
            }
            return true;
        };
        SnapshotHeader header;
        if (!write(&header,sizeof(header)) || !write(&shared,sizeof(shared))) return result;

        std::array<std::uint64_t,256> pending{};
        std::size_t count{};
        const auto enqueue = [&](std::uint64_t address, bool includeImage = false) {
            if (address < 0x10000 || address > 0x00007FFFFFFFFFFF || count == pending.size()) return;
            address &= ~std::uint64_t{4095};
            if (std::find(pending.begin(),pending.begin()+count,address) != pending.begin()+count) return;
            MEMORY_BASIC_INFORMATION info{};
            if (!VirtualQueryEx(process,reinterpret_cast<void*>(address),&info,sizeof(info)) || info.State != MEM_COMMIT ||
                (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || (!includeImage && info.Type == MEM_IMAGE)) return;
            pending[count++] = address;
        };
        const auto& context = shared.context;
        // Seed stack pages first, then every integer register. Only values are
        // copied. The game is never mutated and no stored pointer is executed.
        for (std::uint64_t i=0;i<8;++i) enqueue((context.Rsp & ~std::uint64_t{4095})+i*4096);
        for (auto address : {context.Rax,context.Rcx,context.Rdx,context.Rbx,context.Rbp,context.Rsi,context.Rdi,
                context.R8,context.R9,context.R10,context.R11,context.R12,context.R13,context.R14,context.R15}) enqueue(address);
        enqueue(context.Rip,true);
        for (std::size_t i=0;i<count;++i) {
            SnapshotPage page;
            page.address = pending[i];
            SIZE_T copied{};
            const bool read = ReadProcessMemory(process,reinterpret_cast<void*>(page.address),page.bytes.data(),page.bytes.size(),&copied) != FALSE;
            page.size = static_cast<DWORD>(copied);
            page.error = read ? ERROR_SUCCESS : GetLastError();
            if (!write(&page,sizeof(page))) return result;
            ++header.pageCount;
            // One MiB maximum, breadth first. Keep pointer targets from the
            // original stack and register objects even if minidump generation
            // later fails before writing its memory streams.
            for (std::size_t offset=0;offset+8<=page.size && count<pending.size();offset+=8) {
                std::uint64_t address{}; std::memcpy(&address,page.bytes.data()+offset,8); enqueue(address);
            }
        }
        HANDLE modules = INVALID_HANDLE_VALUE;
        for (int attempt=0;attempt<3;++attempt) {
            modules = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,shared.processId);
            if (modules != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH) break;
        }
        Close closeModules{modules};
        if (modules == INVALID_HANDLE_VALUE) header.moduleError = GetLastError();
        else {
            MODULEENTRY32W entry{sizeof(entry)};
            if (!Module32FirstW(modules,&entry)) header.moduleError = GetLastError();
            else do {
                SnapshotModule module;
                module.base = reinterpret_cast<std::uint64_t>(entry.modBaseAddr);
                module.imageSize = entry.modBaseSize;
                std::memcpy(module.path,entry.szExePath,sizeof(module.path));
                module.path[MAX_PATH-1] = L'\0';
                if (!write(&module,sizeof(module))) return result;
                ++header.moduleCount;
            } while (header.moduleCount<512 && Module32NextW(modules,&entry));
        }
        header.complete = 1;
        LARGE_INTEGER beginning{};
        if (!SetFilePointerEx(file,beginning,nullptr,FILE_BEGIN)) { result.error=GetLastError(); return result; }
        if (!write(&header,sizeof(header))) return result;
        if (!FlushFileBuffers(file)) result.error=GetLastError();
        result.pages=header.pageCount; result.modules=header.moduleCount; result.moduleError=header.moduleError;
        return result;
    }
}
