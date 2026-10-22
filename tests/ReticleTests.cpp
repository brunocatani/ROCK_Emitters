#include "runtime/ReticleStereo.h"
#include "runtime/ReticlePolicy.h"
#include "runtime/ReticleShaders.h"
#include "runtime/ReticleDrawHook.h"
#include "runtime/ReticleRunPass.h"
#include "runtime/ReticleFramePublication.h"
#include "runtime/ReticleBatchRouting.h"
#include "runtime/ReticlePassSubmission.h"
#include "runtime/ReticleQualification.h"
#include "runtime/ReticleMeshReadback.h"
#include "runtime/ReticleVisibilityProbe.h"
#include "runtime/ReticleVertexColor.h"
#include "runtime/ReticleCachePolicy.h"
#include <fstream>
#include <filesystem>
#include <string>
#include <vector>

#include <Windows.h>
#include <DirectXMath.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
    using namespace rock_emitters;
    using namespace DirectX;
    using Microsoft::WRL::ComPtr;
    using reticle_policy::Vec3;
    unsigned checks{};

    void expect(bool value, const char* message)
    {
        ++checks;
        if (!value) throw std::runtime_error(message);
    }

    void require(HRESULT hr, const char* message) { expect(SUCCEEDED(hr), message); }
    bool approximately(float a, float b) { return std::abs(a - b) < 1.0e-5f; }

    using Probe = std::uint32_t (*)();
    Probe originalProbe{};
    std::uint32_t interceptedProbe() { return originalProbe() + 7; }

    using BatchProbe = std::uint32_t (*)(std::uintptr_t, std::uint8_t, std::uintptr_t);
    BatchProbe originalBatchProbe{};
    std::uint32_t interceptedBatchProbe(std::uintptr_t batch, std::uint8_t alpha, std::uintptr_t context)
    {
        return originalBatchProbe(batch, alpha, context) + 7;
    }

    using RunPassProbe = std::uint8_t (*)(void*, std::uint8_t, void*);
    RunPassProbe originalRunPassProbe{};
    unsigned runPassHookCalls{};
    std::uint8_t interceptedRunPassProbe(void* pass, std::uint8_t alpha, void* context)
    {
        ++runPassHookCalls;
        return originalRunPassProbe(pass, alpha, context) + 7;
    }

    void runPassCompatibilityTests()
    {
        struct ExecutableMemory
        {
            void* address = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            ~ExecutableMemory() { if (address) VirtualFree(address, 0, MEM_RELEASE); }
        } memory;
        expect(memory.address != nullptr, "allocate native-call compatibility fixture");
        const auto address = reinterpret_cast<std::uintptr_t>(memory.address);
        auto* code = static_cast<std::uint8_t*>(memory.address);
        const auto read = [&](std::uintptr_t p, void* output, std::size_t size) noexcept {
            if (p < address || size > 4096 || p - address > 4096 - size) return false;
            std::memcpy(output, reinterpret_cast<const void*>(p), size);
            return true;
        };
        const auto executable = [&](std::uintptr_t p) noexcept { return p >= address && p < address + 4096; };
        const auto inspect = [&] { return reticle_run_pass::inspect(address, read, executable); };
        std::copy(reticle_run_pass::entrySignature.begin(), reticle_run_pass::entrySignature.end(), code);
        // Run the real native prologue, return pass + unsigned alpha + context,
        // then balance every save. No engine objects are dereferenced here.
        const std::array<std::uint8_t, 29> body{
            0x8B,0xC1,0x0F,0xB6,0xD2,0x03,0xC2,0x41,0x03,0xC0,
            0x48,0x83,0xC4,0x20,0x41,0x5F,0x41,0x5E,0x41,0x5D,0x41,0x5C,0x5F,
            0x48,0x8B,0x74,0x24,0x20,0xC3
        };
        std::copy(body.begin(), body.end(), code + reticle_run_pass::entrySignature.size());
        const auto call = reinterpret_cast<RunPassProbe>(code);
        const auto native = inspect();
        expect(native.valid && !native.detour, "unmodified RunPass remains supported");
        FlushInstructionCache(GetCurrentProcess(), code, 4096);
        expect(call(reinterpret_cast<void*>(3), 5, reinterpret_cast<void*>(11)) == 19, "native RunPass ABI fixture");

        // MinHook's five-byte entry patch -> absolute relay -> foreign hook ->
        // original trampoline. Validation must neither bypass nor rewrite it.
        std::copy_n(code, 5, code + 128);
        code[133] = 0xFF; code[134] = 0x25;
        const auto resume = address + 5;
        std::memcpy(code + 139, &resume, sizeof(resume));
        originalRunPassProbe = reinterpret_cast<RunPassProbe>(code + 128);
        code[256] = 0xFF; code[257] = 0x25;
        const auto foreignHook = reinterpret_cast<std::uintptr_t>(&interceptedRunPassProbe);
        std::memcpy(code + 262, &foreignHook, sizeof(foreignHook));
        const auto setJump = [&](std::int32_t displacement) {
            code[0] = 0xE9;
            std::memcpy(code + 1, &displacement, sizeof(displacement));
        };
        setJump(251);
        std::array<std::uint8_t, 22> before{};
        std::copy_n(code, before.size(), before.begin());
        const auto hooked = inspect();
        expect(hooked.valid && hooked.detour == address + 256, "compatible five-byte detour is accepted");
        expect(std::equal(before.begin(), before.end(), code), "validation preserves the existing hook bytes");
        FlushInstructionCache(GetCurrentProcess(), code, 4096);
        expect(call(reinterpret_cast<void*>(3), 5, reinterpret_cast<void*>(11)) == 26 && runPassHookCalls == 1,
            "calling the validated entry runs the foreign hook and original with all arguments intact");
        expect(originalRunPassProbe(reinterpret_cast<void*>(3), 5, reinterpret_cast<void*>(11)) == 19,
            "foreign original trampoline remains usable");

        code[5] ^= 1;
        expect(!inspect().valid, "detour with a changed native tail is rejected");
        code[5] ^= 1;
        setJump(-5);
        expect(!inspect().valid, "self-jump is rejected");
        setJump(0);
        expect(!inspect().valid, "jump into displaced prologue is rejected");
        setJump(4091);
        expect(!inspect().valid, "non-executable destination is rejected");
        setJump(-6);
        expect(!inspect().valid, "negative relative destination is checked without truncation");
        setJump(251);
        code[0] = 0xE8;
        expect(!inspect().valid, "a CALL is not mistaken for a transparent entry detour");
        expect(!reticle_run_pass::inspect(address + 4090, read, executable).valid, "unreadable entry is rejected");
        originalRunPassProbe = nullptr;
    }

    void batchRoutingTests()
    {
        const std::array<std::uint32_t, 3> ends{ 4, 7, 10 };
        // Exhaust every placement of selected passes, including consecutive
        // matches, group edges, and an entirely uncached/native group.
        for (std::uint32_t mask = 0; mask < 1024; ++mask) {
            std::array<unsigned, 10> visits{};
            unsigned next = 0;
            bool correct = true;
            const bool routed = reticle_batch::route(ends, 10,
                [&](unsigned i) { return (mask & (1u << i)) != 0; },
                [&](unsigned begin, unsigned end, bool immediate) {
                    correct = correct && begin == next && begin < end && end <= 10;
                    for (auto boundary : ends) if (begin < boundary && boundary < end) correct = false;
                    if (immediate && end != begin + 1) correct = false;
                    for (unsigned i = begin; i < end; ++i) {
                        ++visits[i];
                        correct = correct && immediate == ((mask & (1u << i)) != 0);
                    }
                    next = end;
                });
            expect(routed == (mask != 0), "only a batch containing the selected reticle is rerouted");
            expect(correct && next == (mask ? 10u : 0u), "splitting preserves order, groups and each pass's route");
            for (const auto visitsAtIndex : visits)
                expect(visitsAtIndex == (mask ? 1u : 0u), "no omitted or duplicated draw around reticle splits");
        }
        const auto rejected = [&](std::span<const std::uint32_t> boundaries, std::uint32_t count) {
            bool touched = false;
            const auto result = reticle_batch::route(boundaries, count,
                [&](unsigned) { touched = true; return true; },
                [&](unsigned, unsigned, bool) { touched = true; });
            expect(!result && !touched, "invalid/capacity-limited batch stays wholly native before accessing passes");
        };
        rejected({}, 0);
        rejected(ends, 9);
        rejected(ends, reticle_batch::maximumPackets + 1);
        const std::array<std::uint32_t, 3> unordered{ 7, 4, 10 }, duplicate{ 4, 4, 10 }, outOfRange{ 4, 11, 10 };
        rejected(unordered, 10); rejected(duplicate, 10); rejected(outOfRange, 10);
    }

    void qualificationTests()
    {
        namespace q=reticle_qualification;
        expect(q::role("TritiumDot002:0","","textures/Weapons/10mmPistol/10mmCircleReticle_d.dds")==q::Role::Reticle,"inline-material reticle is recognized by its source texture");
        expect(q::role("TritiumDot005:0","","textures/Effects/GlowSpotLinear.dds")==q::Role::Other,"decorative glow is not mistaken for the reticle");
        expect(q::opticalGlowDot("TritiumDot019:0","textures/Effects/GlowSpotLinear.dds",true,true),"vanilla 10mm inline glow dot with falloff and adjacent glass is an optical candidate");
        expect(q::opticalGlowDot("TritiumDot009:0","textures/Effects/GlowSpotLinear.dds",true,true),"vanilla combat shotgun uses the same optical contract");
        expect(!q::opticalGlowDot("TritiumDot019:0","textures/Effects/GlowSpotLinear.dds",true,false),"isolated tritium marker is not a reflex sight");
        expect(!q::opticalGlowDot("TritiumDot019:0","textures/Effects/GlowSpotLinear.dds",false,true),"ordinary illuminated marker beside glass remains native");
        expect(!q::opticalGlowDot("FlashlightGlow","textures/Effects/GlowSpotLinear.dds",true,true),"shared glow texture does not turn a flashlight into a reticle");
        expect(q::role("ScopeFade:0","Materials/Scope/LensFadeEffect.bgem")==q::Role::Other,"fade mask is not the physical aperture");
        expect(q::role("CrossHairMesh", "Materials/NewWeapon/Unknown.bgem")==q::Role::Reticle,"unseen mod reticle role uses geometry semantics");
        expect(q::role("OpticWindow", "Materials/FutureRelease/LensBlue.bgem")==q::Role::Lens,"unseen lens material basename accepted");
        expect(q::role("Housing", "Materials/Lenses/OpticBody.bgsm")==q::Role::Other,"folder names must not classify a lens");
        expect(q::role("Flashlight", "Materials/Gun/Light.bgsm")==q::Role::Other,"an emitter is not automatically a reticle");
        expect(q::role("Glass", "Reticle.bgem")==q::Role::Other,"conflicting role evidence stays unknown");
        std::array<q::Vertex,4> reticle{{{{-1,10,-1},0,1},{{1,10,-1},1,1},{{1,10,1},1,0},{{-1,10,1},0,0}}};
        auto lens=reticle,wall=reticle;
        for(auto& v:lens) {v.position.y=0;v.position.x*=2;v.position.z*=2;}
        for(auto& v:wall) {v.position.y=3;v.position.x+=4;}
        std::array<std::uint16_t,6> indices{0,1,2,0,2,3};
        std::array<q::Mesh,3> meshes{{{reticle,indices,true,false,false},{lens,indices,true,true,false},{wall,indices,true,false,true}}};
        q::Frame frame;
        expect(q::qualify(meshes,frame)==q::Result::Ready,"generic clear physical optic qualifies");
        expect(approximately(frame.forward.y,1)&&approximately(frame.aspect,1),"geometry derives the optical frame");
        std::array<q::Mesh,2> glassless{meshes[0],meshes[2]};
        expect(q::qualify(glassless,frame)==q::Result::Ready && frame.lensMesh==0,
            "open holo without separate glass uses its authored reticle footprint");
        for(auto& v:wall) v.position.x-=4;
        expect(q::qualify(glassless,frame)==q::Result::Closed,"glassless fallback cannot pass through a solid optic");
        for(auto& v:wall) v.position.x+=4;
        std::vector<q::Vertex> detailedHousing(23937,wall[0]);
        for(std::size_t i=0;i<wall.size();++i) detailedHousing[i]=wall[i];
        glassless[1].vertices=detailedHousing;
        expect(q::qualify(glassless,frame)==q::Result::Ready,"SCAR-sized valid housing is not rejected by the old 16384-vertex cap");
        const std::array<q::Vertex,5> noisy{reticle[0],reticle[1],reticle[2],reticle[3],q::Vertex{{-.999f,10,-.999f},.0001f,.9999f}};
        const std::array<std::uint16_t,9> fan{0,4,1,1,2,3,0,1,3};
        auto quantized=meshes;quantized[0]={noisy,fan,true,false,false};
        expect(q::qualify(quantized,frame)==q::Result::Ready && std::abs(frame.reticleCenter.x)<.001f,"small quantized fan triangles do not distort the fitted reticle frame");
        for(auto& v:wall) v.position.x-=4;
        expect(q::qualify(meshes,frame)==q::Result::Closed,"solid rear card must remain vanilla");
        for(auto& v:wall) v.position.x+=4;
        auto front=lens;for(auto& v:front) v.position.y=5;
        std::array<q::Mesh,4> layered{meshes[0],q::Mesh{front,indices,true,true,false},meshes[2],meshes[1]};
        expect(q::qualify(layered,frame)==q::Result::Ready && frame.lensMesh==3,"multiple front/rear glass layers select the rear aperture");
        layered[3].occluder=true;
        expect(q::qualify(layered,frame)==q::Result::Ready,"glass surfaces do not reject another glass layer");
        for(auto& v:wall) v.position.x-=4;
        meshes[2].occluder=false;
        expect(q::qualify(meshes,frame)==q::Result::Ready,"transparent overlay geometry relies on native depth instead of a false solid obstruction");
        meshes[2].occluder=true;
        for(auto& v:wall) v.position.x+=4;
        reticle[0].u=.25f;
        expect(q::qualify(meshes,frame)==q::Result::ReticleMapping,"non-affine mapping cannot reconstruct an optical frame");
        reticle[0].u=0;
        indices[0]=100;
        expect(q::qualify(meshes,frame)==q::Result::InvalidMesh,"corrupt index rejected before dereference");
        indices[0]=0;
        lens[0].position.x=std::numeric_limits<float>::quiet_NaN();
        expect(q::qualify(meshes,frame)==q::Result::InvalidMesh,"nonfinite mesh fails closed");
        lens[0].position.x=-2;
        // Apply a rigid rotation that changes which local axis faces forward.
        for(auto* vertices:{&reticle,&lens,&wall}) for(auto& v:*vertices) {
            const auto p=v.position;v.position={p.y,-p.x,p.z};
        }
        expect(q::qualify(meshes,frame,{1,0,0})==q::Result::Ready && approximately(frame.forward.x,1),"qualification is independent of model axes");
        expect(q::qualify(std::span(meshes).first(2),frame,{1,0,0})==q::Result::Ready,"a reticle and lens need not have an immediate housing sibling");
        for (auto& v:reticle) v.v=1-v.v;
        expect(q::qualify(meshes,frame,{1,0,0})==q::Result::Ready && frame.uvBounds[3]<0,"mirrored reticle UVs preserve viewing direction and reverse sampling");
    }

    void cacheLifecycleTests()
    {
        using namespace reticle_cache;
        expect(choose(State::Empty,true,true,false)==Action::Reload,"empty optics start bounded readback");
        expect(choose(State::Pending,true,false,false)==Action::ReadPending,
            "moving attachment transforms do not restart in-flight GPU copies");
        expect(choose(State::Ready,true,true,true)==Action::Reuse,
            "fresh target publication reuses unchanged geometry without an epoch dependency");
        expect(choose(State::Ready,true,false,true)==Action::Refit,
            "animated relative poses refit cached vertices without another GPU copy");
        expect(choose(State::Rejected,false,true,false)==Action::Reload,
            "replaced resources recover from a previous rejection in the same weapon generation");
        expect(choose(State::Rejected,true,false,true)==Action::Refit,
            "a reopened optic can recover from a previously closed pose");
        expect(choose(State::Rejected,true,false,false)==Action::Reload,
            "incomplete rejected geometry is not mistaken for reusable vertices");
        expect(choose(State::Rejected,true,true,true)==Action::KeepRejected,
            "unchanged unsupported geometry does not churn readback buffers each draw");
        expect(choose(State::Rejected,true,true,false,true)==Action::Reload,
            "temporary GPU readback failure can retry after the bounded delay without a new weapon identity");
    }

    void vertexColorTests()
    {
        namespace color=reticle_vertex_color;
        // The observed FAL descriptor has nine 24-byte vertices, with packed
        // RGBA at byte 20. Non-color bytes deliberately differ per vertex.
        std::array<std::byte,9*24> bytes{};
        for (std::size_t v=0;v<9;++v) {
            bytes[v*24]=std::byte(v);
            for (unsigned c=0;c<4;++c) bytes[v*24+20+c]=std::byte{255};
        }
        std::array<float,4> tint{};
        expect(color::readUniform(bytes,9,24,20,tint)==color::Result::Uniform &&
            tint==std::array<float,4>{1,1,1,1},"FAL's neutral vertex colors are admitted without changing its tint");
        for (std::size_t v=0;v<9;++v) {
            bytes[v*24+21]=std::byte{128};
            bytes[v*24+22]=std::byte{64};
            bytes[v*24+23]=std::byte{0};
        }
        expect(color::readUniform(bytes,9,24,20,tint)==color::Result::Uniform &&
            approximately(tint[1],128.0f/255.0f) && approximately(tint[2],64.0f/255.0f) && tint[3]==0,
            "constant colored/transparent attributes preserve all four normalized channels");
        const auto saved=tint;
        bytes[8*24+21]=std::byte{127};
        expect(color::readUniform(bytes,9,24,20,tint)==color::Result::Varying && tint==saved,
            "nonuniform vertex colors are not silently flattened into a uniform tint");
        expect(color::readUniform(bytes,9,24,22,tint)==color::Result::Invalid,
            "color reads cannot extend into the next vertex");
        expect(color::readUniform(std::span(bytes).first(bytes.size()-1),9,24,20,tint)==color::Result::Invalid,
            "truncated GPU vertex data is rejected before a color read");
        expect(color::readUniform(bytes,9,0,0,tint)==color::Result::Invalid &&
            color::readUniform(bytes,0,24,20,tint)==color::Result::Invalid,
            "empty vertex input and zero stride cannot be decoded");
    }

    void passSubmissionTests()
    {
        using namespace reticle_pass;
        Record source{};
        source.shader=reinterpret_cast<void*>(0x1234);
        source.property=reinterpret_cast<void*>(0x2345);
        source.geometry=reinterpret_cast<void*>(0x3456);
        source.payload[3]=std::byte{0xAB};
        source.drawState[8]=std::byte{0xCD};
        source.technique=0xA00014;
        const Record before=source;
        unsigned nativeCalls{},correctionCalls{},packetCalls{};
        auto run=[&](bool nativeWorks,bool correctionWorks) {
            return submit(source,
                [&](Record* pass) {
                    ++nativeCalls;
                    expect(pass==&source,"first attempt borrows the original engine pass");
                    return nativeWorks;
                },
                [&](Record* pass) {
                    ++correctionCalls;
                    expect(pass!=&source && pass->technique==texturedTechnique,"failed native technique uses a local textured pass");
                    auto restored=*pass;restored.technique=source.technique;
                    expect(std::memcmp(&restored,&source,sizeof(source))==0,"retry preserves all pass fields except technique");
                    return correctionWorks;
                },
                [&] {++packetCalls;});
        };
        expect(run(true,false)==Result::Native && nativeCalls==1 && correctionCalls==0 && packetCalls==0,
            "working native submission never invokes recovery or duplicate drawing");
        expect(run(false,true)==Result::Corrected && nativeCalls==2 && correctionCalls==1 && packetCalls==0,
            "successful replacement suppresses the original cached packet");
        expect(run(false,false)==Result::OriginalPacket && nativeCalls==3 && correctionCalls==2 && packetCalls==1,
            "pending or failed correction preserves the original cached packet exactly once");
        expect(std::memcmp(&source,&before,sizeof(source))==0,"recovery never mutates the engine-owned pass");
        source.technique=texturedTechnique;
        expect(run(false,true)==Result::OriginalPacket && correctionCalls==2 && packetCalls==2,
            "a failed basic technique is not retried recursively");
    }

    // Optional tool-exported geometry probe. The production policy consumes
    // the same values decoded from live GPU buffers; no mod list is compiled
    // into the plugin or this test executable.
    int fixtureProbe(const char* path)
    {
        namespace q=reticle_qualification;
        std::ifstream input(path);
        unsigned count{};std::string header;input>>header;const bool explicitRoles=header=="optic-v2";
        if (explicitRoles) input>>count;else count=static_cast<unsigned>(std::stoul(header));
        if (!input || count>q::maximumMeshes) return 2;
        std::vector<std::vector<q::Vertex>> vertices(count);
        std::vector<std::vector<std::uint16_t>> indices(count);
        std::vector<q::Mesh> meshes(count);
        for(unsigned m=0;m<count;++m) {
            unsigned v{},i{},sided{},lens{},occluder{};input>>v>>i>>sided;
            if (explicitRoles) input>>lens>>occluder;
            if(v>q::maximumVertices || i>q::maximumTriangles*3) return 2;
            vertices[m].resize(v);indices[m].resize(i);
            for(auto& p:vertices[m]) input>>p.position.x>>p.position.y>>p.position.z>>p.u>>p.v;
            for(auto& index:indices[m]) {unsigned n{};input>>n;index=static_cast<std::uint16_t>(n);}
            meshes[m]={vertices[m],indices[m],sided!=0,explicitRoles ? lens!=0 : m==1,explicitRoles ? occluder!=0 : m>1};
        }
        if(!input) return 2;
        q::Frame frame;const auto result=q::qualify(meshes,frame);
        std::cout<<q::name(result)<<'\n';
        return 0;
    }

    void publicationTests()
    {
        std::atomic_uint64_t epoch{ 1 };
        std::uint64_t publishedEpoch{};
        {
            ReticleFramePublication frame{ epoch };
            publishedEpoch = frame.epoch();
            expect(frame.accept(), "first coherent target can be published");
        }
        for (unsigned i = 0; i < 3; ++i) {
            ReticleFramePublication next{ epoch };
            // Render interleaves here while the next ray query is in progress.
            expect(publishedEpoch == epoch.load(), "preparing the next frame must preserve the current render sample");
            expect(next.current(), "ordinary frame refresh is not lifecycle cancellation");
            publishedEpoch = next.epoch();
            expect(next.accept(), "successful refresh keeps the publication epoch");
        }
        expect(publishedEpoch == epoch.load(), "completed successful frames leave the sample usable");
        {
            ReticleFramePublication failed{ epoch };
            expect(publishedEpoch == epoch.load(), "in-flight query does not revoke the last coherent target");
            // Query failed/menu blocked/feature disabled: leave without publishing.
        }
        expect(publishedEpoch != epoch.load(), "a failed callback revokes old render data on exit");
        {
            ReticleFramePublication cancelled{ epoch };
            epoch.fetch_add(1); // preload or weapon/world transition
            expect(!cancelled.current(), "lifecycle clear cancels an in-flight publication");
            expect(!cancelled.accept(), "cancelled work cannot adopt the new epoch and resurrect stale aim");
        }
        {
            ReticleFramePublication nextSession{ epoch };
            publishedEpoch = nextSession.epoch();
            expect(nextSession.accept(), "a fresh lifecycle sample can resume correction");
        }
        expect(publishedEpoch == epoch.load(), "fresh lifecycle sample remains valid after callback exit");
        {
            ReticleFramePublication frame{ epoch };
            expect(frame.accept(), "publish immediately before concurrent clear");
            epoch.fetch_add(1);
        }
        expect(publishedEpoch != epoch.load(), "a later clear still revokes an accepted sample");
    }

    void drawEntryTests()
    {
        struct ExecutableMemory
        {
            void* address = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            ~ExecutableMemory() { if (address) VirtualFree(address, 0, MEM_RELEASE); }
        } memory;
        expect(memory.address != nullptr, "allocate draw-entry ABI test");
        auto* code = static_cast<std::uint8_t*>(memory.address);
        std::copy_n(reticle_draw_hook::entrySignature.begin(), reticle_draw_hook::displacedBytes, code);
        // Execute the real displaced pushes, return a sentinel, then unwind
        // all four nonvolatile saves. Both CALL and tail-JMP callers must work.
        const std::array<std::uint8_t, 11> body{ 0xB8,123,0,0,0, 0x41,0x5E,0x5F,0x5E,0x5D,0xC3 };
        std::copy(body.begin(), body.end(), code + reticle_draw_hook::displacedBytes);
        FlushInstructionCache(GetCurrentProcess(), code, 17);
        const auto entry = reinterpret_cast<Probe>(code);
        expect(entry() == 123, "native-entry fixture balances its stack");
        const auto thunk = reticle_draw_hook::originalThunk(reinterpret_cast<std::uintptr_t>(code + reticle_draw_hook::displacedBytes));
        std::copy(thunk.begin(), thunk.end(), code + 128);
        originalProbe = reinterpret_cast<Probe>(code + 128);
        code[0] = 0xFF; code[1] = 0x25;
        const std::int32_t pointerDisplacement = 64 - 6;
        std::memcpy(code + 2, &pointerDisplacement, sizeof(pointerDisplacement));
        const auto replacement = reinterpret_cast<std::uintptr_t>(&interceptedProbe);
        std::memcpy(code + 64, &replacement, sizeof(replacement));
        code[256] = 0xE9;
        const std::int32_t tailDisplacement = -261;
        std::memcpy(code + 257, &tailDisplacement, sizeof(tailDisplacement));
        FlushInstructionCache(GetCurrentProcess(), code, 261);
        expect(entry() == 130, "shared-entry hook handles ordinary CALL callers");
        expect(reinterpret_cast<Probe>(code + 256)() == 130, "shared-entry hook preserves tail-JMP return semantics");
        expect(originalProbe() == 123, "original draw thunk remains independently callable");
        originalProbe = nullptr;

        auto* batchCode = code + 512;
        std::copy_n(reticle_draw_hook::batchEntrySignature.begin(), reticle_draw_hook::batchDisplacedBytes, batchCode);
        // After the real shadow-space save, return batch + unsigned alpha +
        // context. This verifies all three arguments survive the entry hook.
        const std::array<std::uint8_t, 11> batchBody{ 0x8B,0xC1,0x0F,0xB6,0xD2,0x03,0xC2,0x41,0x03,0xC0,0xC3 };
        std::copy(batchBody.begin(), batchBody.end(), batchCode + reticle_draw_hook::batchDisplacedBytes);
        const auto batchEntry = reinterpret_cast<BatchProbe>(batchCode);
        FlushInstructionCache(GetCurrentProcess(), batchCode, 16);
        expect(batchEntry(3, 5, 11) == 19, "native batch ABI fixture");
        const auto batchThunk = reticle_draw_hook::batchOriginalThunk(reinterpret_cast<std::uintptr_t>(batchCode + 5));
        std::copy(batchThunk.begin(), batchThunk.end(), code + 640);
        originalBatchProbe = reinterpret_cast<BatchProbe>(code + 640);
        batchCode[0] = 0xE9;
        const std::int32_t batchDisplacement = 768 - 512 - 5;
        std::memcpy(batchCode + 1, &batchDisplacement, sizeof(batchDisplacement));
        code[768] = 0xFF; code[769] = 0x25;
        std::memset(code + 770, 0, 4);
        const auto batchReplacement = reinterpret_cast<std::uintptr_t>(&interceptedBatchProbe);
        std::memcpy(code + 774, &batchReplacement, sizeof(batchReplacement));
        FlushInstructionCache(GetCurrentProcess(), batchCode, 276);
        expect(batchEntry(3, 5, 11) == 26, "cached batch entry hook preserves arguments and return stack");
        expect(originalBatchProbe(7, 255, 13) == 275, "batch original thunk preserves the full native alpha byte");
        originalBatchProbe = nullptr;
    }

    Probe foreignDrawOriginal{};
    Probe chainedDrawOriginal{};
    std::uint32_t foreignDrawProbe() { return foreignDrawOriginal() + 7; }
    std::uint32_t chainedDrawProbe() { return chainedDrawOriginal() + 100; }

    void drawEntryDetourTests()
    {
        struct ExecutableMemory
        {
            void* address = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            ~ExecutableMemory() { if (address) VirtualFree(address, 0, MEM_RELEASE); }
        } memory;
        expect(memory.address != nullptr, "allocate draw-entry detour fixture");
        const auto address = reinterpret_cast<std::uintptr_t>(memory.address);
        auto* code = static_cast<std::uint8_t*>(memory.address);
        const auto read = [&](std::uintptr_t p, void* output, std::size_t size) noexcept {
            if (p < address || size > 4096 || p - address > 4096 - size) return false;
            std::memcpy(output, reinterpret_cast<const void*>(p), size);
            return true;
        };
        const auto executable = [&](std::uintptr_t p) noexcept { return p >= address && p < address + 4096; };
        const auto inspect = [&] { return reticle_draw_hook::inspect(address, read, executable); };
        // The full native prologue and frame, then a sentinel return that
        // unwinds the frame and all four pushes.
        std::copy(reticle_draw_hook::entrySignature.begin(), reticle_draw_hook::entrySignature.end(), code);
        const std::array<std::uint8_t, 18> body{ 0x48,0x81,0xC4,0x88,0x00,0x00,0x00, 0xB8,123,0,0,0, 0x41,0x5E,0x5F,0x5E,0x5D,0xC3 };
        std::copy(body.begin(), body.end(), code + reticle_draw_hook::entrySignature.size());
        FlushInstructionCache(GetCurrentProcess(), code, 4096);
        const auto entry = reinterpret_cast<Probe>(code);
        const auto native = inspect();
        expect(native.valid && !native.detour, "unmodified draw entry remains supported");
        expect(entry() == 123, "native draw-entry fixture balances its frame");

        // MinHook: whole six-byte prologue relocated to a trampoline resuming
        // at +6, entry patched with E9 to a relay that reaches the foreign hook.
        std::copy_n(code, reticle_draw_hook::displacedBytes, code + 128);
        code[134] = 0xFF; code[135] = 0x25;
        const auto resume = address + reticle_draw_hook::displacedBytes;
        std::memcpy(code + 140, &resume, sizeof(resume));
        foreignDrawOriginal = reinterpret_cast<Probe>(code + 128);
        code[256] = 0xFF; code[257] = 0x25;
        const auto foreignHook = reinterpret_cast<std::uintptr_t>(&foreignDrawProbe);
        std::memcpy(code + 262, &foreignHook, sizeof(foreignHook));
        const auto setJump = [&](std::int32_t displacement) {
            code[0] = 0xE9;
            std::memcpy(code + 1, &displacement, sizeof(displacement));
        };
        setJump(251);
        FlushInstructionCache(GetCurrentProcess(), code, 4096);
        expect(entry() == 130, "foreign draw detour fixture runs its hook and trampoline");
        const auto hooked = inspect();
        expect(hooked.valid && hooked.detour == address + 256, "verified MinHook draw detour is accepted");
        code[5] = 0x90;
        expect(inspect().valid, "a NOP-padded displaced byte is accepted");
        code[5] = reticle_draw_hook::entrySignature[5];

        // Install exactly as the runtime does: original = foreign target, then a
        // six-byte indirect branch over the bytes the detour already owns.
        chainedDrawOriginal = reinterpret_cast<Probe>(hooked.detour);
        code[0] = 0xFF; code[1] = 0x25;
        const std::int32_t pointerDisplacement = 64 - 6;
        std::memcpy(code + 2, &pointerDisplacement, sizeof(pointerDisplacement));
        const auto replacement = reinterpret_cast<std::uintptr_t>(&chainedDrawProbe);
        std::memcpy(code + 64, &replacement, sizeof(replacement));
        FlushInstructionCache(GetCurrentProcess(), code, 4096);
        expect(entry() == 230, "chained draw hook runs ours, then the foreign hook, then native");

        std::copy_n(reticle_draw_hook::entrySignature.begin(), reticle_draw_hook::displacedBytes, code);
        setJump(251);
        code[6] ^= 1;
        expect(!inspect().valid, "detour with a changed native tail is rejected");
        code[6] ^= 1;
        code[5] = 0xCC;
        expect(!inspect().valid, "unexpected displaced byte is rejected");
        code[5] = reticle_draw_hook::entrySignature[5];
        setJump(0);
        expect(!inspect().valid, "jump into the displaced prologue is rejected");
        setJump(4091);
        expect(!inspect().valid, "non-executable destination is rejected");
        setJump(251);
        code[0] = 0xE8;
        expect(!inspect().valid, "a CALL is not mistaken for an entry detour");
        foreignDrawOriginal = nullptr;
        chainedDrawOriginal = nullptr;
    }

    void geometryTests()
    {
        const Vec3 center{ 0, 10, 0 }, forward{ 0, 1, 0 }, right{ 1, 0, 0 };
        const reticle_policy::Target hit{ { 0, 1000, 0 }, true };
        for (float eyeX : { -0.5f, 0.0f, 0.5f, 1.0f }) {
            reticle_policy::EyeAim aim;
            expect(reticle_policy::buildEyeAim({ eyeX, 0, 0 }, center, forward, right, hit, aim), "eye must have a forward target");
            float u{}, v{};
            expect(reticle_policy::projectUv(aim, { eyeX * 0.99f, 10, 0 }, 0.016f, u, v), "eye-target intersection must be visible");
            expect(approximately(u, 0.5f) && approximately(v, 0.5f), "both eyes must project the target onto the texture center");
        }
        reticle_policy::EyeAim aim;
        expect(reticle_policy::buildEyeAim({ 1, 0, 0 }, center, forward, right, hit, aim), "translated eye");
        float u{}, v{};
        expect(!reticle_policy::projectUv(aim, center, 0.016f, u, v), "a fixed near-plane dot is not the translated eye's aim");
        expect(reticle_policy::buildEyeAim({ 0.5f, 0, 0 }, center, forward, right, { { 0, 1, 0 }, false }, aim), "successful miss uses direction");
        expect(reticle_policy::projectUv(aim, { 0.5f, 10, 0 }, 0.016f, u, v) && approximately(u, 0.5f), "infinity has parallel sightlines");
        expect(!reticle_policy::buildEyeAim({ 0, 11, 0 }, center, forward, right, hit, aim), "eye in front of the lens rejected");
        expect(!reticle_policy::buildEyeAim({}, center, forward, right, { { 0, 5, 0 }, true }, aim), "hit before lens rejected");
        expect(!reticle_policy::buildEyeAim({}, center, forward, right, { { 1, 0, 0 }, false }, aim), "parallel aim rejected");
        expect(!reticle_policy::buildEyeAim({}, center, forward, right, { { 0, -1, 0 }, false }, aim), "backward aim rejected");
        expect(!reticle_policy::buildEyeAim({}, center, forward, right, { { std::numeric_limits<float>::quiet_NaN(), 1, 0 }, true }, aim), "nonfinite target rejected");
        expect(!reticle_policy::buildEyeAim({}, center, {}, right, hit, aim), "missing optic normal rejected");
        expect(!reticle_policy::projectUv(aim, center, 0, u, v), "zero angular size rejected");
        // Rotate the whole construction: +X is now forward and -Y is right.
        expect(reticle_policy::buildEyeAim({ 0, -1, 0 }, { 10, 0, 0 }, { 1, 0, 0 }, { 0, -1, 0 }, { { 1000, 0, 0 }, true }, aim), "rotated optic basis");
        expect(reticle_policy::projectUv(aim, { 10, -0.99f, 0 }, 0.016f, u, v) && approximately(u, 0.5f), "rotated eye projection");
    }

    // Independent mirror of the shader's documented constant buffer, checked
    // against reflection. WARP renders the actual production HLSL below.
    struct alignas(16) Parameters
    {
        XMFLOAT4X4 model;
        XMFLOAT4X4 cameras[2];
        XMFLOAT4 adjust[2];
        XMFLOAT4 eyes[2];
        XMFLOAT4 forward[2];
        XMFLOAT4 right[2];
        XMFLOAT4 up[2];
        XMFLOAT4 plane;
        XMFLOAT4 depthRange;
        XMFLOAT4 tint;
        XMFLOAT4 uvTransform;
        XMFLOAT4 visibility;
    };
    static_assert(sizeof(Parameters) == 432);

    void shaderTests(const char* fixtureDirectory = nullptr)
    {
        ComPtr<ID3DBlob> vsCode, psCode, errors;
        const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& result) {
            errors.Reset();
            const auto hr = D3DCompile(reticle_shaders::source, sizeof(reticle_shaders::source) - 1,
                "ReticleTest", nullptr, nullptr, entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0,
                result.GetAddressOf(), errors.GetAddressOf());
            if (FAILED(hr) && errors) std::cerr << static_cast<const char*>(errors->GetBufferPointer());
            require(hr, "production reticle HLSL must compile");
        };
        compile("VSMain", "vs_5_0", vsCode); compile("PSMain", "ps_5_0", psCode);
        ComPtr<ID3D11ShaderReflection> reflection;
        require(D3DReflect(psCode->GetBufferPointer(), psCode->GetBufferSize(), IID_PPV_ARGS(reflection.GetAddressOf())), "reflect reticle constants");
        D3D11_SHADER_BUFFER_DESC reflected{};
        require(reflection->GetConstantBufferByName("Optic")->GetDesc(&reflected), "constant buffer exists");
        expect(reflected.Size == sizeof(Parameters), "CPU/HLSL constant buffer extent");

        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        D3D_FEATURE_LEVEL level{};
        require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, device.GetAddressOf(), &level, context.GetAddressOf()), "create WARP device");
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> ps;
        require(device->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, vs.GetAddressOf()), "create VS");
        require(device->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, ps.GetAddressOf()), "create PS");
        D3D11_INPUT_ELEMENT_DESC position{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
        ComPtr<ID3D11InputLayout> layout;
        require(device->CreateInputLayout(&position, 1, vsCode->GetBufferPointer(), vsCode->GetBufferSize(), layout.GetAddressOf()), "create aperture layout");
        const std::array<Vec3, 6> aperture{{ { -1,10,-1 }, { -1,10,1 }, { 1,10,1 }, { -1,10,-1 }, { 1,10,1 }, { 1,10,-1 } }};
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(aperture); buffer.Usage = D3D11_USAGE_IMMUTABLE; buffer.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA initial{ aperture.data(), 0, 0 };
        ComPtr<ID3D11Buffer> vertices, constants;
        require(device->CreateBuffer(&buffer, &initial, vertices.GetAddressOf()), "create aperture vertices");
        buffer.ByteWidth = sizeof(Parameters); buffer.Usage = D3D11_USAGE_DEFAULT; buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        require(device->CreateBuffer(&buffer, nullptr, constants.GetAddressOf()), "create constants");
        D3D11_TEXTURE2D_DESC description{};
        description.Width = 512; description.Height = 256; description.MipLevels = 1; description.ArraySize = 1;
        description.Format = DXGI_FORMAT_R8G8B8A8_UNORM; description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT; description.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> output, readback, depthTexture, sourceTexture;
        ComPtr<ID3D11RenderTargetView> target;
        require(device->CreateTexture2D(&description, nullptr, output.GetAddressOf()), "create eye atlas");
        require(device->CreateRenderTargetView(output.Get(), nullptr, target.GetAddressOf()), "create eye view");
        description.Usage = D3D11_USAGE_STAGING; description.BindFlags = 0; description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        require(device->CreateTexture2D(&description, nullptr, readback.GetAddressOf()), "create readback");
        description.Usage = D3D11_USAGE_DEFAULT; description.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        description.CPUAccessFlags = 0; description.Format = DXGI_FORMAT_D32_FLOAT;
        require(device->CreateTexture2D(&description, nullptr, depthTexture.GetAddressOf()), "create scene depth");
        ComPtr<ID3D11DepthStencilView> depthView;
        require(device->CreateDepthStencilView(depthTexture.Get(), nullptr, depthView.GetAddressOf()), "create scene depth view");
        description.Width = description.Height = 1; description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const std::uint32_t white = 0xFFFFFFFF;
        initial = { &white, 4, 0 };
        require(device->CreateTexture2D(&description, &initial, sourceTexture.GetAddressOf()), "create reticle image");
        ComPtr<ID3D11ShaderResourceView> image;
        require(device->CreateShaderResourceView(sourceTexture.Get(), nullptr, image.GetAddressOf()), "create reticle image view");
        D3D11_SAMPLER_DESC samplerDescription{};
        samplerDescription.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        samplerDescription.AddressU = samplerDescription.AddressV = samplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
        samplerDescription.MaxLOD = D3D11_FLOAT32_MAX;
        ComPtr<ID3D11SamplerState> sampler;
        require(device->CreateSamplerState(&samplerDescription, sampler.GetAddressOf()), "create image sampler");
        D3D11_RASTERIZER_DESC rasterDescription{};
        rasterDescription.FillMode = D3D11_FILL_SOLID; rasterDescription.CullMode = D3D11_CULL_NONE; rasterDescription.DepthClipEnable = TRUE;
        ComPtr<ID3D11RasterizerState> raster;
        require(device->CreateRasterizerState(&rasterDescription, raster.GetAddressOf()), "create raster state");
        D3D11_DEPTH_STENCIL_DESC depthDescription{};
        depthDescription.DepthEnable = TRUE; depthDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        depthDescription.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        ComPtr<ID3D11DepthStencilState> depth;
        require(device->CreateDepthStencilState(&depthDescription, depth.GetAddressOf()), "create depth test");
        const D3D11_VIEWPORT viewport{ 0,0,512,256,0,1 };
        context->RSSetViewports(1, &viewport); context->RSSetState(raster.Get());
        context->OMSetRenderTargets(1, target.GetAddressOf(), depthView.Get());
        context->OMSetDepthStencilState(depth.Get(), 0);
        UINT stride = sizeof(Vec3), offset = 0;
        context->IASetVertexBuffers(0, 1, vertices.GetAddressOf(), &stride, &offset);
        context->IASetInputLayout(layout.Get()); context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.Get(), nullptr, 0); context->PSSetShader(ps.Get(), nullptr, 0);
        context->VSSetConstantBuffers(0, 1, constants.GetAddressOf()); context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
        context->PSSetShaderResources(0, 1, image.GetAddressOf()); context->PSSetSamplers(0, 1, sampler.GetAddressOf());

        XMFLOAT4 visibilitySettings{}, materialColor{1,0,0,1};
        float angularScale = 0.016f;
        std::array<float,4> background{};
        std::array<unsigned,2> centerRed{};
        std::array<std::array<unsigned,3>,2> centerRgb{};
        const auto render = [&](float rightEyeX, float sceneDepth, bool hit, float minimumDepth = 0.0f, float maximumDepth = 1.0f, float cutoff = 0, float uvOffset = 0) {
            Parameters parameters{};
            XMStoreFloat4x4(&parameters.model, XMMatrixIdentity());
            parameters.plane = { 0,1,0,11 }; parameters.tint = materialColor;parameters.uvTransform={uvOffset,0,1,1};
            parameters.visibility = visibilitySettings;
            parameters.depthRange = { minimumDepth, maximumDepth - minimumDepth, cutoff, 0 };
            D3D11_VIEWPORT drawViewport = viewport;
            drawViewport.MinDepth = minimumDepth; drawViewport.MaxDepth = maximumDepth;
            context->RSSetViewports(1, &drawViewport);
            for (unsigned e = 0; e < 2; ++e) {
                const Vec3 eye{ e == 0 ? 0.0f : rightEyeX, 0, 0 };
                const auto view = XMMatrixLookToLH(XMVectorSet(eye.x, 0, 0, 1), XMVectorSet(0,1,0,0), XMVectorSet(0,0,1,0));
                const auto projection = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1, 0.1f, 2000);
                XMStoreFloat4x4(&parameters.cameras[e], XMMatrixMultiply(view, projection));
                reticle_policy::EyeAim aim{};
                const bool visible = reticle_policy::buildEyeAim(eye, { 0,10,0 }, { 0,1,0 }, { 1,0,0 },
                    { hit ? Vec3{ 0,1000,0 } : Vec3{ 0,1,0 }, hit }, aim);
                parameters.eyes[e] = { eye.x,eye.y,eye.z,visible ? 1.0f : 0.0f };
                parameters.forward[e] = { aim.forward.x,aim.forward.y,aim.forward.z,angularScale };
                parameters.right[e] = { aim.right.x,aim.right.y,aim.right.z,1 };
                parameters.up[e] = { aim.up.x,aim.up.y,aim.up.z,0 };
                const auto inverse = XMMatrixInverse(nullptr, XMLoadFloat4x4(&parameters.cameras[e]));
                const auto recovered = XMVector4Transform(XMVectorSet(0,0,1,0), inverse);
                expect(std::abs(XMVectorGetX(recovered) / XMVectorGetW(recovered) - eye.x) < 1e-4f, "recover eye from inverse perspective matrix");
            }
            context->UpdateSubresource(constants.Get(), 0, nullptr, &parameters, 0, 0);
            context->ClearRenderTargetView(target.Get(), background.data()); context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH, sceneDepth, 0);
            context->DrawInstanced(6, 2, 0, 0);
            context->CopyResource(readback.Get(), output.Get());
            D3D11_MAPPED_SUBRESOURCE pixels{};
            require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &pixels), "read rendered eyes");
            std::array<unsigned, 2> counts{};
            centerRed = {};
            centerRgb = {};
            for (unsigned y = 0; y < 256; ++y) for (unsigned x = 0; x < 512; ++x) {
                const auto* row = static_cast<const unsigned char*>(pixels.pData) + y * pixels.RowPitch;
                if (row[x * 4] > row[x * 4 + 1]) ++counts[x / 256];
                if (y == 128 && (x == 128 || x == 384)) centerRed[x/256] = row[x*4];
                if (y == 128 && (x == 128 || x == 384))
                    for(unsigned c=0;c<3;++c) centerRgb[x/256][c]=row[x*4+c];
            }
            context->Unmap(readback.Get(), 0);
            return counts;
        };
        // Exercise the actual asynchronous buffer-copy helper on a subrange.
        ReticleMeshReadback meshCopy;
        std::array<std::uint32_t,4> values{11,22,33,44};
        D3D11_BUFFER_DESC sampleDesc{};sampleDesc.ByteWidth=sizeof(values);sampleDesc.Usage=D3D11_USAGE_DEFAULT;sampleDesc.BindFlags=D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA sampleData{values.data(),0,0};ComPtr<ID3D11Buffer> sampleBuffer;
        require(device->CreateBuffer(&sampleDesc,&sampleData,sampleBuffer.GetAddressOf()),"create readback source");
        expect(!meshCopy.begin(device.Get(),context.Get(),sampleBuffer.Get(),12,8),"out-of-bounds GPU subrange rejected");
        expect(meshCopy.begin(device.Get(),context.Get(),sampleBuffer.Get(),4,8),"bounded GPU subrange queued");
        context->Flush(); // test harness only; production poll must never flush
        bool copied=false;ReticleMeshReadback::Poll status{};
        for(unsigned attempt=0;attempt<1000;++attempt) {
            status=meshCopy.inspect(context.Get(),[&](const std::byte* bytes) {std::array<std::uint32_t,2> got{};std::memcpy(got.data(),bytes,8);copied=got==std::array<std::uint32_t,2>{22,33};return true;});
            if(status!=ReticleMeshReadback::Poll::Pending) break;
            Sleep(1);
        }
        expect(status==ReticleMeshReadback::Poll::Ready && copied,"readback preserves offset and data without retaining a mapped pointer");
        meshCopy.reset();
        expect(meshCopy.inspect(context.Get(),[](const std::byte*){return true;})==ReticleMeshReadback::Poll::Failed,"cancelled qualification has no readback");
        sampleDesc.Usage=D3D11_USAGE_DYNAMIC;sampleDesc.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
        require(device->CreateBuffer(&sampleDesc,&sampleData,sampleBuffer.ReleaseAndGetAddressOf()),"create native-style dynamic vertex allocation");
        expect(meshCopy.begin(device.Get(),context.Get(),sampleBuffer.Get(),4,8),"dynamic buffer usage does not reject otherwise static geometry");
        context->Flush();copied=false;
        for(unsigned attempt=0;attempt<1000;++attempt) {
            status=meshCopy.inspect(context.Get(),[&](const std::byte* bytes) {std::array<std::uint32_t,2> got{};std::memcpy(got.data(),bytes,8);copied=got==std::array<std::uint32_t,2>{22,33};return true;});
            if(status!=ReticleMeshReadback::Poll::Pending) break;
            Sleep(1);
        }
        expect(status==ReticleMeshReadback::Poll::Ready && copied,"dynamic allocation copy preserves the native vertex subrange");
        meshCopy.reset();
        const auto clippedAlpha=render(.5f,1,true,0,1,1.01f);
        expect(clippedAlpha[0]==0 && clippedAlpha[1]==0,"native alpha cutoff reaches the replacement shader");
        const auto shiftedTexture=render(.5f,1,true,0,1,0,2);
        expect(shiftedTexture[0]==0 && shiftedTexture[1]==0,"authored UV offset reaches texture sampling");
        const auto visible = render(0.5f, 1, true);
        expect(visible[0] > 0 && visible[1] > 0, "both valid eyes see the corrected marker");
        const auto outside = render(4, 1, true);
        expect(outside[0] > 0 && outside[1] == 0, "real aperture clips the other eye independently");
        const auto occluded = render(0.5f, 0.1f, true);
        expect(occluded[0] == 0 && occluded[1] == 0, "foreground depth occludes the reticle");
        const auto infinity = render(0.5f, 1, false);
        expect(infinity[0] > 0 && infinity[1] > 0, "no-hit directional reticle remains visible");
        const auto compressedDepth = render(0.5f, 0.81f, true, 0.2f, 0.8f);
        expect(compressedDepth[0] > 0 && compressedDepth[1] > 0, "reticle honors the native viewport depth range");

        ComPtr<ID3DBlob> csCode;
        compile("CSVisibility", "cs_5_0", csCode);
        ComPtr<ID3D11ComputeShader> cs;
        require(device->CreateComputeShader(csCode->GetBufferPointer(),csCode->GetBufferSize(),nullptr,cs.GetAddressOf()),"create visibility classifier");
        samplerDescription.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        require(device->CreateSamplerState(&samplerDescription,sampler.ReleaseAndGetAddressOf()),"create production linear sampler");
        context->PSSetSamplers(0,1,sampler.GetAddressOf());
        D3D11_BLEND_DESC blendDescription{};
        auto& blendTarget = blendDescription.RenderTarget[0];
        blendTarget.BlendEnable = TRUE; blendTarget.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blendTarget.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blendTarget.BlendOp = blendTarget.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blendTarget.SrcBlendAlpha = D3D11_BLEND_ZERO; blendTarget.DestBlendAlpha = D3D11_BLEND_ONE;
        blendTarget.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ComPtr<ID3D11BlendState> assistedBlend;
        require(device->CreateBlendState(&blendDescription,assistedBlend.GetAddressOf()),"create assisted blend");
        context->OMSetBlendState(assistedBlend.Get(),nullptr,0xFFFFFFFF);
        ComPtr<ID3D11ShaderResourceView> artwork;
        const auto upload = [&](const std::vector<std::uint32_t>& pixels, UINT width, UINT height) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width=width; desc.Height=height; desc.MipLevels=0; desc.ArraySize=1;
            desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count=1;
            desc.Usage=D3D11_USAGE_DEFAULT;
            desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
            desc.MiscFlags=D3D11_RESOURCE_MISC_GENERATE_MIPS;
            ComPtr<ID3D11Texture2D> data;
            require(device->CreateTexture2D(&desc,nullptr,data.GetAddressOf()),"create real artwork texture");
            context->UpdateSubresource(data.Get(),0,nullptr,pixels.data(),width*4,0);
            require(device->CreateShaderResourceView(data.Get(),nullptr,artwork.ReleaseAndGetAddressOf()),"create artwork view");
            context->GenerateMips(artwork.Get());
            context->PSSetShaderResources(0,1,artwork.GetAddressOf());
        };
        ReticleVisibilityProbe probe;
        using Visibility = ReticleVisibilityProbe::Result;
        const auto classify = [&](XMFLOAT4 tint, float uvOffset = 0) {
            Parameters parameters{}; parameters.tint=tint; parameters.uvTransform={uvOffset,0,1,1};
            context->UpdateSubresource(constants.Get(),0,nullptr,&parameters,0,0);
            ReticleVisibilityProbe::Key key{uvOffset,0,1,1,tint.x,tint.y,tint.z};
            // A different pre-existing CS source must survive analysis.
            context->CSSetShaderResources(0,1,image.GetAddressOf());
            auto result=probe.update(device.Get(),context.Get(),artwork.Get(),cs.Get(),constants.Get(),sampler.Get(),key);
            context->Flush(); // test-only completion, never used by the probe
            for(unsigned attempt=0; result==Visibility::Pending && attempt<1000; ++attempt) {
                Sleep(1);
                result=probe.update(device.Get(),context.Get(),artwork.Get(),cs.Get(),constants.Get(),sampler.Get(),key);
            }
            expect(result!=Visibility::Pending && result!=Visibility::Failed,"visibility GPU readback completes");
            ComPtr<ID3D11ShaderResourceView> restored;
            context->CSGetShaderResources(0,1,restored.GetAddressOf());
            expect(restored.Get()==image.Get(),"analysis restores the preceding compute SRV");
            ComPtr<ID3D11ComputeShader> restoredShader;
            context->CSGetShader(restoredShader.GetAddressOf(),nullptr,nullptr);
            expect(!restoredShader,"analysis restores the preceding compute shader");
            expect(probe.update(device.Get(),context.Get(),artwork.Get(),cs.Get(),constants.Get(),sampler.Get(),key)==result,"unchanged artwork reuses completed analysis");
            visibilitySettings={2,result==Visibility::Dot?2.0f:result==Visibility::Illuminate?1.0f:0.0f,
                1.0f/(std::max)(probe.peakAlpha(),0.01f),0};
            materialColor=tint;
            return result;
        };

        std::vector<std::uint32_t> blackRing(64*64);
        for(unsigned y=0;y<64;++y) for(unsigned x=0;x<64;++x) {
            const float distance=std::hypot(float(x)-31.5f,float(y)-31.5f);
            if(distance>16 && distance<23) blackRing[y*64+x]=0xFF000000;
        }
        upload(blackRing,64,64);
        expect(classify({0,0,0,1})==Visibility::Illuminate,"black etched artwork selects illumination");
        angularScale=.08f;
        const auto blackRecovered=render(0,1,true);
        expect(blackRecovered[0]>0 && blackRecovered[1]>0,"black source/tint produces a visible symbol in both eyes");
        expect(centerRed[0]==0 && centerRed[1]==0,"hollow ring stays hollow without a false center dot");
        visibilitySettings={};
        const auto assistOff=render(0,1,true);
        expect(assistOff[0]==0 && assistOff[1]==0,"turning assistance off restores black source artwork");
        expect(classify({1,1,1,1},2)==Visibility::Dot,"empty authored UV region selects generated dot");
        for(auto& pixel:blackRing) if(pixel) pixel=0xFF0000FF;
        upload(blackRing,64,64);
        expect(classify({1,1,1,1})==Visibility::Original,"bright colored ring preserves original artwork");
        visibilitySettings.x=1;
        const auto nativeRing=render(0,1,true);
        visibilitySettings={};
        expect(render(0,1,true)==nativeRing,"unit brightness preserves original readable ring output");
        expect(classify({0,0,0,1})==Visibility::Illuminate,"material tint change reclassifies the same texture");

        upload(std::vector<std::uint32_t>(64*64,0xFFFFFFFF),64,64);
        expect(classify({0.02f,0.4f,0.03f,1})==Visibility::Original,"readable green artwork keeps its original classification");
        visibilitySettings.x=1;
        render(0,1,true);
        const auto originalGreen=centerRgb;
        visibilitySettings.x=2;
        render(0,1,true);
        for(unsigned eye=0;eye<2;++eye) {
            expect(centerRgb[eye][1]>originalGreen[eye][1]*1.8f,"brightness boosts original green artwork in each eye");
            expect(centerRgb[eye][0]<centerRgb[eye][1]/8 && centerRgb[eye][2]<centerRgb[eye][1]/8,"brightness preserves green hue rather than adding white");
        }

        upload(std::vector<std::uint32_t>(64*64,0x200000FF),64,64);
        expect(classify({1,1,1,1})==Visibility::Illuminate,"weak texture opacity selects coverage normalization");
        render(0,1,true);
        const auto brightCenter=centerRed;
        visibilitySettings.x=.25f;
        render(0,1,true);
        expect(centerRed[0]<brightCenter[0] && centerRed[1]<brightCenter[1],"live intensity value controls assisted output");

        upload(std::vector<std::uint32_t>(64*64),64,64);
        expect(classify({1,1,1,1})==Visibility::Dot,"fully transparent source selects generated dot");
        angularScale=.016f;
        const auto generated=render(.5f,1,true);
        expect(generated[0]>0 && generated[1]>0,"generated symbol is visible in both eyes");
        const auto generatedOccluded=render(.5f,.1f,true);
        expect(generatedOccluded[0]==0 && generatedOccluded[1]==0,"generated symbol respects foreground depth");
        const auto generatedOutside=render(4,1,true);
        expect(generatedOutside[0]>0 && generatedOutside[1]==0,"generated symbol respects the aperture independently per eye");
        materialColor.w=0;
        expect(render(0,1,true)==std::array<unsigned,2>{},"assistance preserves zero property opacity");
        artwork.Reset(); context->PSSetShaderResources(0,1,artwork.GetAddressOf());
        expect(classify({1,1,1,1})==Visibility::Dot,"missing texture selects generated dot without resource rejection");
        expect(render(0,1,true)[0]>0,"missing texture still renders a sight-only dot");

        std::vector<std::uint32_t> tiny(512*512);
        for(unsigned y=253;y<259;++y) for(unsigned x=253;x<259;++x) tiny[y*512+x]=0xFF0000FF;
        upload(tiny,512,512);
        expect(classify({1,1,1,1})==Visibility::Original,"tiny bright artwork retains its source color");
        const auto tinyRecovered=render(0,1,true);
        visibilitySettings={};
        const auto tinyOriginal=render(0,1,true);
        expect(tinyRecovered[0]>tinyOriginal[0] && tinyRecovered[1]>tinyOriginal[1],"subpixel center mark gains minimum visible coverage");

        // Optional local fixtures exercise installed artwork without shipping
        // third-party textures in this repository. RGBA is decoded externally.
        if(fixtureDirectory) {
            const std::filesystem::path directory{fixtureDirectory};
            std::ifstream manifest(directory/"fixtures.txt");
            if(!manifest) throw std::runtime_error("visibility fixture manifest missing");
            std::string name; UINT width{},height{}; XMFLOAT4 tint{1,1,1,1}; unsigned expected{};
            while(manifest>>name>>width>>height>>tint.x>>tint.y>>tint.z>>expected) {
                if(!width || !height || width>4096 || height>4096) throw std::runtime_error("invalid fixture extent");
                std::vector<std::uint32_t> pixels(std::size_t(width)*height);
                std::ifstream input(directory/(name+".rgba"),std::ios::binary);
                if(!input.read(reinterpret_cast<char*>(pixels.data()),pixels.size()*4)) throw std::runtime_error("fixture pixels truncated");
                upload(pixels,width,height);
                const auto result=classify(tint);
                expect(unsigned(result)==expected,"installed artwork selects its expected visibility treatment");
                const auto assistedSettings=visibilitySettings;
                for(float brightness:{0.0f,0.6f}) {
                    background={brightness,brightness,brightness,1};
                    visibilitySettings=assistedSettings;
                    const auto after=render(0,1,true);
                    visibilitySettings={};
                    const auto before=render(0,1,true);
                    std::cout<<name<<" background="<<brightness<<" red pixels before="<<before[0]<<","<<before[1]<<" after="<<after[0]<<","<<after[1]<<'\n';
                    expect(after[0]>0 && after[1]>0,"installed assisted artwork remains visible over both backgrounds");
                    if(result==Visibility::Illuminate) expect(after[0]>before[0],"weak installed artwork gains visible coverage");
                }
            }
        }
    }
}

int main(int argc, char** argv)
{
    try {
        {
            using namespace DirectX;
            for(float eyeX : {-2.25f,2.25f}) {
                const rock_emitters::reticle_policy::Vec3 expected{-70000.0f+eyeX,80000.0f,7400.0f};
                const XMFLOAT4 origin{-69996.0f+eyeX*0.25f,80002.0f,7399.0f,0};
                const auto view=XMMatrixLookToLH(XMVectorSet(expected.x-origin.x,expected.y-origin.y,expected.z-origin.z,1),
                    XMVectorSet(0.3f,1.0f,0.1f,0),XMVectorSet(0,0,1,0));
                const auto projection=XMMatrixPerspectiveOffCenterLH(-0.10f+eyeX*0.001f,0.12f+eyeX*0.001f,-0.11f,0.09f,0.1f,5000.0f);
                XMFLOAT4X4 matrix;XMStoreFloat4x4(&matrix,XMMatrixMultiply(view,projection));
                rock_emitters::reticle_policy::Vec3 recovered;
                expect(rock_emitters::reticle_stereo::recoverEye(matrix,origin,recovered) &&
                    std::abs(recovered.x-expected.x)<0.01f && std::abs(recovered.y-expected.y)<0.01f && std::abs(recovered.z-expected.z)<0.01f,
                    "Independently rebased asymmetric eye projection must recover the corresponding eye");
            }
        }

        if (argc==2) return fixtureProbe(argv[1]);
        if (argc==3 && std::string_view(argv[1])=="--visibility-fixtures") {
            shaderTests(argv[2]);
            std::cout<<checks<<" GPU visibility and real-artwork checks passed.\n";
            return 0;
        }
        qualificationTests();
        batchRoutingTests(); passSubmissionTests(); cacheLifecycleTests(); vertexColorTests(); publicationTests(); drawEntryTests(); drawEntryDetourTests(); runPassCompatibilityTests(); geometryTests(); shaderTests();
        std::cout << "Reticle batch routing, publication, draw-entry ABI, geometry and WARP rendering: " << checks << " checks passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
