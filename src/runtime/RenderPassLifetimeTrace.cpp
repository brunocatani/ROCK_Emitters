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
        // FO4VR 1.2.72 raw disassembly. BSRenderPass objects live in the
        // TLockingUserPool<88> at [0x689ACD0] (built by 0x2890630).
        // 0x28905C0 takes one (mov rcx,[pool]; call 0x1DD77C0) and 0x2890610
        // returns one (mov rdx,rcx; mov rcx,[pool]; jmp 0x1DD7E20). The seven
        // E8 calls of each below are all of their callers.
        constexpr std::uintptr_t kTakePass = 0x28905C0;
        constexpr std::array<std::uint8_t, 10> kTakePrologue{ 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20 };
        constexpr std::uintptr_t kReleasePass = 0x2890610;
        constexpr std::array<std::uint8_t, 6> kReleasePrologue{ 0x48, 0x8B, 0xD1, 0x48, 0x8B, 0x0D };
        struct Site
        {
            std::uintptr_t rva;
            const char* caller;
        };
        constexpr std::array<Site, 7> kReleaseSites{ {
            { 0x278E414, "RenderPassArray::Clear 0x278E3E0" },
            { 0x278E494, "0x278E450" },
            { 0x2790C31, "0x2790C31" },
            { 0x27A2588, "~BSLightingShaderProperty" },
            { 0x27A536B, "BSLightingShaderProperty vfunction65" },
            { 0x2826976, "0x2826950" },
            { 0x28D8896, "0x28D8870" },
        } };
        constexpr std::array<std::uintptr_t, 7> kTakeSites{ 0x278E56D, 0x279ED95, 0x279EE68, 0x279F0A0, 0x27A4E3C, 0x28268A4, 0x28277A7 };

        // The submission thread drains its queue inside the renderer lock:
        // 0x28C9830 lea rcx,[renderer]; 0x28C9837 call 0x1D8D7D0, which is
        // add rcx,0x30C8; jmp [EnterCriticalSection]. The main thread holds
        // the same lock for its own render phase (0x284E9E0 leaves it before
        // queueing the frame), so the lock owner tells which phase runs.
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
        constexpr std::size_t kSignatures = 256;
        constexpr std::uint32_t kNoSignature = 0xFFFF'FFFF;
        constexpr std::size_t kFreedSlots = 1u << 14;
        constexpr std::size_t kFreedProbe = 8;
        constexpr std::uint64_t kReportMilliseconds = 5000;

        // Which thread holds the renderer lock when a pass is released.
        enum class Phase : std::uint8_t
        {
            Update,      // nobody: game update, no frame being drawn
            RenderMain,  // the main thread's render phase, released by the main thread
            RenderOther, // the main thread's render phase, released by another thread
            ReplayOwn,   // replay, released by the submission thread itself
            ReplayOther, // replay, released by another thread
            Unknown,     // a third thread holds the lock
            Count,
        };
        constexpr std::array<const char*, static_cast<std::size_t>(Phase::Count)> kPhaseNames{
            "update", "render/main", "render/other", "replay/own", "replay/other", "other-lock",
        };

        // Written once by install() before the first hook is written.
        constinit std::array<std::uintptr_t, kReleaseSites.size()> releaseOriginals{};
        constinit std::array<std::uintptr_t, kTakeSites.size()> takeOriginals{};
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
            Phase phase{};
            DWORD thread{};
            std::array<std::uintptr_t, kKeyFrames> key{};
            std::size_t keyCount{};
            std::array<std::uintptr_t, kFrames> frames{};
            std::size_t frameCount{};
            PassSample firstPass{};
            std::uintptr_t firstPassAddress{};
            std::uint64_t count{};
            std::uint64_t reported{};
            bool logged{};
            bool replayLogged{};
        };

        // A released pass, kept until the pool hands the address out again.
        struct FreedSlot
        {
            std::atomic_uintptr_t pass{};
            std::atomic_uint32_t signature{ kNoSignature };
            std::atomic_uint32_t tick{};
        };

        // Thread model: the hooks run on every thread that takes or releases a
        // pass (main, job and submission threads). Counters and the freed set
        // are atomics; signatures are guarded by the mutex. report() runs on
        // ROCK's frame thread, checkReplay() on the replaying thread.
        struct State
        {
            const RTL_CRITICAL_SECTION* rendererLock{};
            std::byte* const* submissionThread{};
            DWORD mainThread{};
            std::atomic_bool installed{};
            std::atomic<DWORD> submissionThreadId{};
            std::array<std::atomic_uint64_t, static_cast<std::size_t>(Phase::Count)> released{};
            std::atomic_uint64_t replayedFreed{};
            std::atomic_uint64_t failures{};
            std::atomic_bool untrackedLogged{};
            std::array<FreedSlot, kFreedSlots> freed{};
            std::mutex mutex;
            std::array<Signature, kSignatures> signatures{};
            std::size_t signatureCount{};
            std::uint64_t overflow{};
            std::uint64_t lastReport{};
            std::uint64_t reportedReplayed{};
            std::array<std::uint64_t, static_cast<std::size_t>(Phase::Count)> reported{};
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

        [[nodiscard]] std::size_t freedHome(std::uintptr_t pass) noexcept
        {
            return static_cast<std::size_t>(((pass >> 4) * 0x9E3779B97F4A7C15ull) >> (64 - 14));
        }

        void rememberFreed(State& s, std::uintptr_t pass, std::uint32_t signature) noexcept
        {
            const auto home = freedHome(pass);
            const auto tick = static_cast<std::uint32_t>(GetTickCount64());
            // A full probe run overwrites the home slot: the oldest release
            // there is the least likely to be replayed.
            FreedSlot* target = &s.freed[home];
            for (std::size_t i = 0; i < kFreedProbe; ++i) {
                auto& slot = s.freed[(home + i) & (kFreedSlots - 1)];
                auto current = slot.pass.load(std::memory_order_relaxed);
                if (current == pass) {
                    target = &slot;
                    break;
                }
                if (!current && slot.pass.compare_exchange_strong(current, pass, std::memory_order_relaxed)) {
                    target = &slot;
                    break;
                }
            }
            target->signature.store(signature, std::memory_order_relaxed);
            target->tick.store(tick, std::memory_order_relaxed);
            target->pass.store(pass, std::memory_order_release);
        }

        void forgetFreed(State& s, std::uintptr_t pass) noexcept
        {
            const auto home = freedHome(pass);
            for (std::size_t i = 0; i < kFreedProbe; ++i) {
                auto& slot = s.freed[(home + i) & (kFreedSlots - 1)];
                auto current = pass;
                if (slot.pass.compare_exchange_strong(current, 0, std::memory_order_relaxed)) {
                    return;
                }
            }
        }

        [[nodiscard]] const FreedSlot* findFreed(const State& s, std::uintptr_t pass) noexcept
        {
            const auto home = freedHome(pass);
            for (std::size_t i = 0; i < kFreedProbe; ++i) {
                const auto& slot = s.freed[(home + i) & (kFreedSlots - 1)];
                if (slot.pass.load(std::memory_order_acquire) == pass) {
                    return &slot;
                }
            }
            return nullptr;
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

        struct Location
        {
            std::string text;
            bool plugin{};
        };

        // A plugin frame is code loaded from an F4SE plugin folder.
        [[nodiscard]] Location where(std::uintptr_t address)
        {
            HMODULE module{};
            if (!address || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(address), &module)) {
                return { std::format("0x{:X}", address), false };
            }
            std::array<wchar_t, MAX_PATH> path{};
            const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
            std::string name;
            for (DWORD i = 0; i < length; ++i) {
                const auto c = path[i];
                name.push_back(c < 0x80 ? static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c) : '?');
            }
            const bool plugin = name.find("\\f4se\\plugins\\") != std::string::npos;
            if (const auto slash = name.find_last_of("\\/"); slash != std::string::npos) {
                name.erase(0, slash + 1);
            }
            return { std::format("{}+0x{:X}", name, address - reinterpret_cast<std::uintptr_t>(module)), plugin };
        }

        [[nodiscard]] std::string stackText(const Signature& signature, bool* plugin = nullptr)
        {
            std::string text;
            for (std::size_t f = 0; f < signature.frameCount; ++f) {
                auto location = where(signature.frames[f]);
                if (plugin) {
                    *plugin = *plugin || location.plugin;
                }
                text += f ? " < " : "";
                text += location.text;
            }
            return text;
        }

        [[nodiscard]] std::string passText(const PassSample& pass, std::uintptr_t address)
        {
            return std::format("pass=0x{:X} shader={} geometry=0x{:X} '{}'", address,
                pass.shaderVtable ? where(pass.shaderVtable).text : std::string("none"), pass.geometry, pass.name.data());
        }

        // The first kKeyFrames frames identify a caller; the full stack and
        // the first pass are captured only for a caller not seen before.
        [[nodiscard]] std::uint32_t record(State& s, std::size_t site, Phase phase, const std::array<void*, kKeyFrames>& key,
            std::size_t keyCount, void* pass, DWORD thread)
        {
            std::size_t index{};
            Signature fresh{};
            {
                std::scoped_lock lock(s.mutex);
                for (std::size_t i = 0; i < s.signatureCount; ++i) {
                    auto& existing = s.signatures[i];
                    if (existing.site != site || existing.phase != phase || existing.keyCount != keyCount) {
                        continue;
                    }
                    bool same = true;
                    for (std::size_t f = 0; f < keyCount && same; ++f) {
                        same = existing.key[f] == reinterpret_cast<std::uintptr_t>(key[f]);
                    }
                    if (same) {
                        ++existing.count;
                        return static_cast<std::uint32_t>(i);
                    }
                }
                if (s.signatureCount == s.signatures.size()) {
                    ++s.overflow;
                    return kNoSignature;
                }
                std::array<void*, kFrames> frames{};
                // Frames 0-2 are record, observe and the hook.
                const std::size_t frameCount = RtlCaptureStackBackTrace(3, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
                index = s.signatureCount++;
                auto& added = s.signatures[index];
                added.site = site;
                added.phase = phase;
                added.thread = thread;
                added.keyCount = keyCount;
                for (std::size_t f = 0; f < keyCount; ++f) {
                    added.key[f] = reinterpret_cast<std::uintptr_t>(key[f]);
                }
                added.frameCount = frameCount;
                for (std::size_t f = 0; f < frameCount; ++f) {
                    added.frames[f] = reinterpret_cast<std::uintptr_t>(frames[f]);
                }
                readPass(pass, added.firstPass);
                added.firstPassAddress = reinterpret_cast<std::uintptr_t>(pass);
                added.count = 1;
                added.reported = 1;
                fresh = added;
            }
            // A new caller is logged when a plugin is on its stack or when a
            // thread other than the lock owner releases a pass mid-frame.
            bool plugin{};
            const auto stack = stackText(fresh, &plugin);
            if (plugin || phase == Phase::ReplayOther || phase == Phase::RenderOther || phase == Phase::Unknown) {
                {
                    std::scoped_lock lock(s.mutex);
                    s.signatures[index].logged = true;
                }
                logger::warn("Render pass release #{} phase={} site=0x{:X} ({}) thread={}{} {} stack: {}", index,
                    kPhaseNames[static_cast<std::size_t>(phase)], kReleaseSites[site].rva, kReleaseSites[site].caller, thread,
                    thread == s.mainThread ? " (main)" : "", passText(fresh.firstPass, fresh.firstPassAddress), stack);
            }
            return static_cast<std::uint32_t>(index);
        }

        void observe(std::size_t site, void* pass) noexcept
        {
            auto& s = state();
            const auto submission = submissionThreadId(s);
            const auto owner = static_cast<DWORD>(*reinterpret_cast<const volatile std::uintptr_t*>(&s.rendererLock->OwningThread));
            const auto self = GetCurrentThreadId();
            Phase phase = Phase::Unknown;
            if (!owner) {
                phase = Phase::Update;
            } else if (owner == s.mainThread) {
                phase = self == owner ? Phase::RenderMain : Phase::RenderOther;
            } else if (submission && owner == submission) {
                phase = self == owner ? Phase::ReplayOwn : Phase::ReplayOther;
            }
            s.released[static_cast<std::size_t>(phase)].fetch_add(1, std::memory_order_relaxed);
            std::array<void*, kKeyFrames> key{};
            // Frame 0 is this probe; frame 1 the hook; frame 2 the native releaser.
            const auto captured = RtlCaptureStackBackTrace(2, static_cast<DWORD>(key.size()), key.data(), nullptr);
            try {
                rememberFreed(s, reinterpret_cast<std::uintptr_t>(pass), record(s, site, phase, key, captured, pass, self));
            } catch (...) {
                s.failures.fetch_add(1, std::memory_order_relaxed);
            }
        }

        template <std::size_t I>
        void releaseHook(void* pass) noexcept
        {
            if (pass && traceEnabled.load(std::memory_order_relaxed)) {
                observe(I, pass);
            }
            reinterpret_cast<void (*)(void*)>(releaseOriginals[I])(pass);
        }

        template <std::size_t I>
        void* takeHook() noexcept
        {
            auto* pass = reinterpret_cast<void* (*)()>(takeOriginals[I])();
            if (pass && traceEnabled.load(std::memory_order_relaxed)) {
                forgetFreed(state(), reinterpret_cast<std::uintptr_t>(pass));
            }
            return pass;
        }

        template <std::size_t... I>
        constexpr auto makeReleaseHooks(std::index_sequence<I...>)
        {
            return std::array<void (*)(void*) noexcept, sizeof...(I)>{ &releaseHook<I>... };
        }
        template <std::size_t... I>
        constexpr auto makeTakeHooks(std::index_sequence<I...>)
        {
            return std::array<void* (*)() noexcept, sizeof...(I)>{ &takeHook<I>... };
        }
        constexpr auto kReleaseHooks = makeReleaseHooks(std::make_index_sequence<kReleaseSites.size()>{});
        constexpr auto kTakeHooks = makeTakeHooks(std::make_index_sequence<kTakeSites.size()>{});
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
            (void)matches(kTakePass, kTakePrologue);
            const auto resolveAll = [&](const auto& sites, std::uintptr_t target, auto rvaOf) {
                std::array<RPS::Runtime::HookChain::Resolved, 7> resolved{};
                for (std::size_t i = 0; i < sites.size(); ++i) {
                    const auto rva = rvaOf(sites[i]);
                    resolved[i] = RPS::Runtime::HookChain::resolveCall(base + rva, base + target);
                    if (!resolved[i]) {
                        logger::error("Render pass trace: 0x{:X} is not a call to 0x{:X} or a chainable detour.", rva, target);
                        valid = false;
                    } else if (resolved[i].foreign()) {
                        logger::info("Render pass trace: call 0x{:X} is hooked by {}; the probe calls through it.", rva, resolved[i].owner);
                    }
                }
                return resolved;
            };
            const auto releases = resolveAll(kReleaseSites, kReleasePass, [](const Site& site) { return site.rva; });
            const auto takes = resolveAll(kTakeSites, kTakePass, [](std::uintptr_t rva) { return rva; });
            if (!valid) {
                logger::error("Render pass trace unavailable: FO4VR native layout mismatch.");
                return;
            }
            s.rendererLock = reinterpret_cast<const RTL_CRITICAL_SECTION*>(renderer + kRendererLockOffset);
            s.submissionThread = reinterpret_cast<std::byte* const*>(slot);
            // F4SE runs plugin Load on the main thread.
            s.mainThread = GetCurrentThreadId();
            for (std::size_t i = 0; i < kReleaseSites.size(); ++i) {
                releaseOriginals[i] = releases[i].callee;
            }
            for (std::size_t i = 0; i < kTakeSites.size(); ++i) {
                takeOriginals[i] = takes[i].callee;
            }
            auto& trampoline = F4SE::GetTrampoline();
            for (std::size_t i = 0; i < kReleaseSites.size(); ++i) {
                (void)trampoline.write_call<5>(base + kReleaseSites[i].rva, reinterpret_cast<std::uintptr_t>(kReleaseHooks[i]));
            }
            for (std::size_t i = 0; i < kTakeSites.size(); ++i) {
                (void)trampoline.write_call<5>(base + kTakeSites[i], reinterpret_cast<std::uintptr_t>(kTakeHooks[i]));
            }
            s.installed.store(true, std::memory_order_release);
            logger::info("Render pass trace hooks installed on {} release and {} take calls; inactive until RenderPassTrace is on.",
                kReleaseSites.size(), kTakeSites.size());
        } catch (const std::exception& error) {
            logger::error("Render pass trace startup failed: {}", error.what());
        } catch (...) {
            logger::error("Render pass trace startup failed.");
        }
    }

    void setEnabled(bool enabled) noexcept
    {
        auto& s = state();
        if (!s.installed.load(std::memory_order_acquire)) {
            return;
        }
        if (traceEnabled.exchange(enabled, std::memory_order_relaxed) != enabled) {
            // Releases seen while off are unknown; start the freed set empty.
            for (auto& slot : s.freed) {
                slot.pass.store(0, std::memory_order_relaxed);
            }
            logger::info("Render pass trace {}.", enabled ? "on" : "off");
        }
    }

    bool watching() noexcept
    {
        return traceEnabled.load(std::memory_order_relaxed) && state().installed.load(std::memory_order_acquire);
    }

    void checkReplay(void* const* passes, std::uint32_t count) noexcept
    {
        auto& s = state();
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto pass = reinterpret_cast<std::uintptr_t>(passes[i]);
            const auto* freed = pass ? findFreed(s, pass) : nullptr;
            if (!freed) {
                continue;
            }
            s.replayedFreed.fetch_add(1, std::memory_order_relaxed);
            const auto signature = freed->signature.load(std::memory_order_relaxed);
            const auto age = static_cast<std::uint32_t>(GetTickCount64()) - freed->tick.load(std::memory_order_relaxed);
            try {
                Signature copy{};
                bool first = signature == kNoSignature && !s.untrackedLogged.exchange(true, std::memory_order_relaxed);
                {
                    std::scoped_lock lock(s.mutex);
                    if (signature < s.signatureCount) {
                        auto& owner = s.signatures[signature];
                        first = !owner.replayLogged;
                        owner.replayLogged = true;
                        copy = owner;
                    }
                }
                if (!first) {
                    continue;
                }
                PassSample now{};
                readPass(passes[i], now);
                if (signature == kNoSignature) {
                    logger::error("Released render pass replayed: batch pass {}/{} {} released {} ms ago by an untracked caller.", i, count,
                        passText(now, pass), age);
                    continue;
                }
                logger::error("Released render pass replayed: batch pass {}/{} {} released {} ms ago by #{} phase={} site=0x{:X} ({}) thread={}{}; "
                              "caller's first pass {}; stack: {}",
                    i, count, passText(now, pass), age, signature, kPhaseNames[static_cast<std::size_t>(copy.phase)],
                    kReleaseSites[copy.site].rva, kReleaseSites[copy.site].caller, copy.thread, copy.thread == s.mainThread ? " (main)" : "",
                    passText(copy.firstPass, copy.firstPassAddress), stackText(copy));
            } catch (...) {
                s.failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    void report() noexcept
    {
        auto& s = state();
        if (!watching()) {
            return;
        }
        try {
            const auto now = GetTickCount64();
            std::array<std::uint64_t, static_cast<std::size_t>(Phase::Count)> delta{};
            std::array<std::pair<std::size_t, std::uint64_t>, kSignatures> repeats{};
            std::size_t repeatCount{};
            std::uint64_t failures{}, overflow{}, signatures{}, replayed{};
            {
                std::unique_lock lock(s.mutex, std::try_to_lock);
                if (!lock || now - s.lastReport < kReportMilliseconds) {
                    return;
                }
                s.lastReport = now;
                for (std::size_t i = 0; i < delta.size(); ++i) {
                    const auto total = s.released[i].load(std::memory_order_relaxed);
                    delta[i] = total - s.reported[i];
                    s.reported[i] = total;
                }
                const auto replayedTotal = s.replayedFreed.load(std::memory_order_relaxed);
                replayed = replayedTotal - s.reportedReplayed;
                s.reportedReplayed = replayedTotal;
                failures = s.failures.load(std::memory_order_relaxed);
                overflow = s.overflow;
                signatures = s.signatureCount;
                for (std::size_t i = 0; i < s.signatureCount; ++i) {
                    auto& signature = s.signatures[i];
                    if (signature.logged && signature.count != signature.reported) {
                        repeats[repeatCount++] = { i, signature.count - signature.reported };
                    }
                    signature.reported = signature.count;
                }
            }
            std::string detail;
            for (std::size_t i = 0; i < repeatCount; ++i) {
                detail += std::format("{}#{}+{}", i ? " " : "", repeats[i].first, repeats[i].second);
            }
            logger::info("Render pass releases in {} s: update={} render/main={} render/other={} replay/own={} replay/other={} other-lock={}; "
                         "released passes replayed={}; callers={} overflow={} failures={}; logged repeats: {}",
                kReportMilliseconds / 1000, delta[0], delta[1], delta[2], delta[3], delta[4], delta[5], replayed, signatures, overflow,
                failures, detail.empty() ? "none" : detail);
        } catch (...) {
        }
    }
}
