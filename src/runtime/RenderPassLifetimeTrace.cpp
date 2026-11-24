#include "PCH.h"

#include "runtime/RenderPassLifetimeTrace.h"

#include <RPS/Runtime/HookChain.h>

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <utility>

namespace rock_emitters::render_pass_trace
{
    namespace
    {
        // FO4VR 1.2.72 raw disassembly. 0x2890610 returns one BSRenderPass to
        // its TLockingUserPool<88>: mov rdx,rcx; mov rcx,[pool]; jmp 0x1DD7E20.
        // These seven E8 calls are all of its callers.
        constexpr std::uintptr_t kReleasePass = 0x2890610;
        constexpr std::array<std::uint8_t, 6> kReleasePrologue{ 0x48, 0x8B, 0xD1, 0x48, 0x8B, 0x0D };
        struct Site
        {
            std::uintptr_t rva;
            const char* caller;
        };
        constexpr std::array<Site, 7> kSites{ {
            { 0x278E414, "RenderPassArray::Clear 0x278E3E0" },
            { 0x278E494, "0x278E450" },
            { 0x2790C31, "0x2790C31" },
            { 0x27A2588, "~BSLightingShaderProperty" },
            { 0x27A536B, "BSLightingShaderProperty vfunction65" },
            { 0x2826976, "0x2826950" },
            { 0x28D8896, "0x28D8870" },
        } };

        // The submission thread drains its queue inside the renderer lock:
        // 0x28C9830 lea rcx,[renderer]; 0x28C9837 call 0x1D8D7D0, which is
        // add rcx,0x30C8; jmp [EnterCriticalSection]. The main thread takes the
        // same lock for its own render phase, so the lock held by the
        // submission thread means a frame's passes are being replayed.
        constexpr std::uintptr_t kSubmitRendererLea = 0x28C9830;
        constexpr std::uintptr_t kReplayRendererLea = 0x28AA95B;
        constexpr std::uintptr_t kSubmitLockCall = 0x28C9837;
        constexpr std::uintptr_t kRendererLockEnter = 0x1D8D7D0;
        constexpr std::array<std::uint8_t, 10> kRendererLockEnterBytes{ 0x48, 0x81, 0xC1, 0xC8, 0x30, 0x00, 0x00, 0x48, 0xFF, 0x25 };
        constexpr std::uintptr_t kRendererLockOffset = 0x30C8;
        // The RenderSubmissionThread* is loaded at 0x2844BB6 (mov rsi,[slot])
        // and stored at 0x28BBA74 (mov [slot],rbx). BSThread keeps the id that
        // CreateThread writes through lea rax,[rdi+0x40] (0x1B983FC); its
        // constructor zeroes that field (0x1B98308 mov [rbx+0x40],rax).
        constexpr std::uintptr_t kSubmissionThreadLoad = 0x2844BB6;
        constexpr std::uintptr_t kSubmissionThreadStore = 0x28BBA74;
        constexpr std::uintptr_t kThreadIdWrite = 0x1B983FC;
        constexpr std::uintptr_t kThreadIdClear = 0x1B98308;
        constexpr std::size_t kThreadIdOffset = 0x40;

        constexpr std::size_t kFrames = 20;
        constexpr std::size_t kKeyFrames = 6;
        constexpr std::size_t kSignatures = 96;
        constexpr std::uint32_t kCapturesPerReport = 256;
        constexpr std::uint64_t kReportMilliseconds = 5000;

        // Written once by install() before the first hook is written.
        constinit std::array<std::uintptr_t, kSites.size()> originals{};
        constinit std::atomic_bool traceEnabled{ false };

        struct PassSample
        {
            std::uintptr_t shaderVtable{};
            std::uintptr_t geometry{};
            std::array<char, 64> name{};
        };

        struct Signature
        {
            std::size_t site{};
            std::array<std::uintptr_t, kFrames> frames{};
            std::size_t frameCount{};
            std::uint64_t count{};
            std::uint64_t reported{};
        };

        // Thread model: the hooks run on every thread that releases a pass
        // (main, job and submission threads). Only a captured release during
        // replay takes the mutex; report() runs on ROCK's frame thread.
        struct State
        {
            const RTL_CRITICAL_SECTION* rendererLock{};
            std::byte* const* submissionThread{};
            DWORD mainThread{};
            std::atomic_bool installed{};
            std::atomic<DWORD> submissionThreadId{};
            std::atomic_uint64_t hazards{};
            std::atomic_uint64_t dropped{};
            std::atomic_uint32_t captureBudget{ kCapturesPerReport };
            std::mutex mutex;
            std::array<Signature, kSignatures> signatures{};
            std::size_t signatureCount{};
            std::uint64_t overflow{};
            std::uint64_t lastReport{};
            std::uint64_t reportedHazards{};
            std::uint64_t reportedDropped{};
        };

        State& state()
        {
            static State value;
            return value;
        }

        [[nodiscard]] DWORD submissionThreadId(State& s) noexcept
        {
            if (const auto cached = s.submissionThreadId.load(std::memory_order_relaxed)) {
                return cached;
            }
            const auto* thread = *reinterpret_cast<std::byte* const volatile*>(s.submissionThread);
            if (!thread) {
                return 0;
            }
            const auto id = *reinterpret_cast<const volatile DWORD*>(thread + kThreadIdOffset);
            if (id) {
                s.submissionThreadId.store(id, std::memory_order_relaxed);
            }
            return id;
        }

        // The pass may already be partly torn down by its owner; every read
        // is guarded and a failed read leaves the remaining fields empty.
        void readPass(const void* pass, PassSample& out) noexcept
        {
            __try {
                const auto* bytes = static_cast<const std::byte*>(pass);
                const auto shader = *reinterpret_cast<const std::uintptr_t*>(bytes + 0x08);
                out.shaderVtable = shader ? *reinterpret_cast<const std::uintptr_t*>(shader) : 0;
                out.geometry = *reinterpret_cast<const std::uintptr_t*>(bytes + 0x18);
                if (out.geometry) {
                    const char* text = reinterpret_cast<const RE::NiAVObject*>(out.geometry)->name.c_str();
                    for (std::size_t i = 0; text && i + 1 < out.name.size() && text[i]; ++i) {
                        out.name[i] = text[i];
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }

        [[nodiscard]] std::string where(std::uintptr_t address)
        {
            HMODULE module{};
            if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(address), &module)) {
                return std::format("0x{:X}", address);
            }
            std::array<wchar_t, MAX_PATH> path{};
            const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
            std::string name;
            for (DWORD i = 0; i < length; ++i) {
                name.push_back(path[i] < 0x80 ? static_cast<char>(path[i]) : '?');
            }
            if (const auto slash = name.find_last_of("\\/"); slash != std::string::npos) {
                name.erase(0, slash + 1);
            }
            return std::format("{}+0x{:X}", name, address - reinterpret_cast<std::uintptr_t>(module));
        }

        void logSignature(std::size_t index, const Signature& signature, const PassSample& pass, std::uintptr_t passAddress,
            DWORD thread, DWORD mainThread)
        {
            std::string stack;
            for (std::size_t i = 0; i < signature.frameCount; ++i) {
                if (i) {
                    stack += " < ";
                }
                stack += where(signature.frames[i]);
            }
            logger::warn("Render pass freed during replay #{}: site=0x{:X} ({}) thread={}{} pass=0x{:X} shader={} geometry=0x{:X} '{}' stack: {}",
                index, kSites[signature.site].rva, kSites[signature.site].caller, thread, thread == mainThread ? " (main)" : "",
                passAddress, pass.shaderVtable ? where(pass.shaderVtable) : std::string("none"), pass.geometry, pass.name.data(), stack);
        }

        void record(State& s, std::size_t site, const std::array<void*, kFrames>& frames, std::size_t frameCount,
            void* pass, DWORD thread)
        {
            PassSample sample{};
            readPass(pass, sample);
            Signature fresh{};
            std::size_t index{};
            {
                std::scoped_lock lock(s.mutex);
                const auto keyFrames = (std::min)(frameCount, kKeyFrames);
                for (std::size_t i = 0; i < s.signatureCount; ++i) {
                    auto& existing = s.signatures[i];
                    if (existing.site != site || existing.frameCount < keyFrames) {
                        continue;
                    }
                    bool same = true;
                    for (std::size_t f = 0; f < keyFrames && same; ++f) {
                        same = existing.frames[f] == reinterpret_cast<std::uintptr_t>(frames[f]);
                    }
                    if (same) {
                        ++existing.count;
                        return;
                    }
                }
                if (s.signatureCount == s.signatures.size()) {
                    ++s.overflow;
                    return;
                }
                index = s.signatureCount++;
                auto& added = s.signatures[index];
                added.site = site;
                added.frameCount = frameCount;
                for (std::size_t f = 0; f < frameCount; ++f) {
                    added.frames[f] = reinterpret_cast<std::uintptr_t>(frames[f]);
                }
                added.count = 1;
                added.reported = 1;
                fresh = added;
            }
            logSignature(index, fresh, sample, reinterpret_cast<std::uintptr_t>(pass), thread, s.mainThread);
        }

        void observe(std::size_t site, void* pass) noexcept
        {
            auto& s = state();
            const auto submission = submissionThreadId(s);
            if (!submission) {
                return;
            }
            const auto owner = static_cast<DWORD>(*reinterpret_cast<const volatile std::uintptr_t*>(&s.rendererLock->OwningThread));
            const auto self = GetCurrentThreadId();
            if (owner != submission || self == submission) {
                return;
            }
            s.hazards.fetch_add(1, std::memory_order_relaxed);
            auto budget = s.captureBudget.load(std::memory_order_relaxed);
            do {
                if (!budget) {
                    s.dropped.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
            } while (!s.captureBudget.compare_exchange_weak(budget, budget - 1, std::memory_order_relaxed));
            std::array<void*, kFrames> frames{};
            // Frame 0 is this probe; frame 1 the hook; frame 2 the native releaser.
            const auto captured = RtlCaptureStackBackTrace(2, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
            try {
                record(s, site, frames, captured, pass, self);
            } catch (...) {
                s.dropped.fetch_add(1, std::memory_order_relaxed);
            }
        }

        template <std::size_t I>
        void releaseHook(void* pass) noexcept
        {
            if (traceEnabled.load(std::memory_order_relaxed)) {
                observe(I, pass);
            }
            reinterpret_cast<void (*)(void*)>(originals[I])(pass);
        }

        template <std::size_t... I>
        constexpr auto makeHooks(std::index_sequence<I...>)
        {
            return std::array<void (*)(void*) noexcept, sizeof...(I)>{ &releaseHook<I>... };
        }
        constexpr auto kHooks = makeHooks(std::make_index_sequence<kSites.size()>{});
    }

    void install() noexcept
    {
        auto& s = state();
        if (s.installed.load(std::memory_order_acquire)) {
            return;
        }
        try {
            const auto base = REL::Module::get().base();
            bool valid = true;
            const auto matches = [&](std::uintptr_t rva, std::span<const std::uint8_t> expected) {
                const bool same = std::memcmp(reinterpret_cast<const void*>(base + rva), expected.data(), expected.size()) == 0;
                if (!same) {
                    logger::error("Render pass trace: native bytes differ at Fallout4VR.exe+0x{:X}.", rva);
                    valid = false;
                }
                return same;
            };
            const auto ripTarget = [&](std::uintptr_t rva, std::span<const std::uint8_t> prefix) -> std::uintptr_t {
                if (!matches(rva, prefix)) {
                    return 0;
                }
                std::int32_t displacement{};
                std::memcpy(&displacement, reinterpret_cast<const void*>(base + rva + prefix.size()), sizeof(displacement));
                return base + rva + prefix.size() + sizeof(displacement) + displacement;
            };
            constexpr std::array<std::uint8_t, 3> leaRcx{ 0x48, 0x8D, 0x0D };
            const auto renderer = ripTarget(kSubmitRendererLea, leaRcx);
            if (renderer != ripTarget(kReplayRendererLea, leaRcx)) {
                logger::error("Render pass trace: renderer witnesses disagree.");
                valid = false;
            }
            if (ripTarget(kSubmitLockCall, std::array<std::uint8_t, 1>{ 0xE8 }) != base + kRendererLockEnter) {
                logger::error("Render pass trace: the submission thread no longer enters the renderer lock at 0x{:X}.", kSubmitLockCall);
                valid = false;
            }
            (void)matches(kRendererLockEnter, kRendererLockEnterBytes);
            const auto slot = ripTarget(kSubmissionThreadLoad, std::array<std::uint8_t, 3>{ 0x48, 0x8B, 0x35 });
            if (slot != ripTarget(kSubmissionThreadStore, std::array<std::uint8_t, 3>{ 0x48, 0x89, 0x1D })) {
                logger::error("Render pass trace: submission-thread witnesses disagree.");
                valid = false;
            }
            (void)matches(kThreadIdWrite, std::array<std::uint8_t, 4>{ 0x48, 0x8D, 0x47, 0x40 });
            (void)matches(kThreadIdClear, std::array<std::uint8_t, 4>{ 0x48, 0x89, 0x43, 0x40 });
            (void)matches(kReleasePass, kReleasePrologue);
            std::array<RPS::Runtime::HookChain::Resolved, kSites.size()> resolved{};
            for (std::size_t i = 0; i < kSites.size(); ++i) {
                resolved[i] = RPS::Runtime::HookChain::resolveCall(base + kSites[i].rva, base + kReleasePass);
                if (!resolved[i]) {
                    logger::error("Render pass trace: release call 0x{:X} is not a call to 0x{:X} or a chainable detour.",
                        kSites[i].rva, kReleasePass);
                    valid = false;
                } else if (resolved[i].foreign()) {
                    logger::info("Render pass trace: release call 0x{:X} is hooked by {}; the probe calls through it.",
                        kSites[i].rva, resolved[i].owner);
                }
            }
            if (!valid) {
                logger::error("Render pass trace unavailable: FO4VR native layout mismatch.");
                return;
            }
            s.rendererLock = reinterpret_cast<const RTL_CRITICAL_SECTION*>(renderer + kRendererLockOffset);
            s.submissionThread = reinterpret_cast<std::byte* const*>(slot);
            s.mainThread = GetCurrentThreadId();
            for (std::size_t i = 0; i < kSites.size(); ++i) {
                originals[i] = resolved[i].callee;
            }
            auto& trampoline = F4SE::GetTrampoline();
            for (std::size_t i = 0; i < kSites.size(); ++i) {
                (void)trampoline.write_call<5>(base + kSites[i].rva, reinterpret_cast<std::uintptr_t>(kHooks[i]));
            }
            s.installed.store(true, std::memory_order_release);
            logger::info("Render pass trace hooks installed on {} release calls; inactive until RenderPassTrace is on.", kSites.size());
        } catch (const std::exception& error) {
            logger::error("Render pass trace startup failed: {}", error.what());
        } catch (...) {
            logger::error("Render pass trace startup failed.");
        }
    }

    void setEnabled(bool enabled) noexcept
    {
        if (!state().installed.load(std::memory_order_acquire)) {
            return;
        }
        if (traceEnabled.exchange(enabled, std::memory_order_relaxed) != enabled) {
            logger::info("Render pass trace {}.", enabled ? "on: frees during render replay are logged" : "off");
        }
    }

    void report() noexcept
    {
        auto& s = state();
        if (!s.installed.load(std::memory_order_acquire) || !traceEnabled.load(std::memory_order_relaxed)) {
            return;
        }
        try {
            const auto now = GetTickCount64();
            std::array<std::pair<std::size_t, std::uint64_t>, kSignatures> changed{};
            std::size_t changedCount{};
            std::uint64_t hazards{}, dropped{}, overflow{}, total{};
            {
                std::unique_lock lock(s.mutex, std::try_to_lock);
                if (!lock || now - s.lastReport < kReportMilliseconds) {
                    return;
                }
                s.lastReport = now;
                s.captureBudget.store(kCapturesPerReport, std::memory_order_relaxed);
                hazards = s.hazards.load(std::memory_order_relaxed);
                dropped = s.dropped.load(std::memory_order_relaxed);
                if (hazards == s.reportedHazards && dropped == s.reportedDropped) {
                    return;
                }
                total = hazards - s.reportedHazards;
                s.reportedHazards = hazards;
                s.reportedDropped = dropped;
                overflow = s.overflow;
                for (std::size_t i = 0; i < s.signatureCount; ++i) {
                    auto& signature = s.signatures[i];
                    if (signature.count != signature.reported) {
                        changed[changedCount++] = { i, signature.count - signature.reported };
                        signature.reported = signature.count;
                    }
                }
            }
            std::string detail;
            for (std::size_t i = 0; i < changedCount; ++i) {
                detail += std::format("{}#{}+{}", i ? " " : "", changed[i].first, changed[i].second);
            }
            logger::warn("Render pass frees during replay: +{} in {} s (uncaptured total {}, signature overflow {}); repeats: {}",
                total, kReportMilliseconds / 1000, dropped, overflow, detail.empty() ? "none" : detail);
        } catch (...) {
        }
    }
}
