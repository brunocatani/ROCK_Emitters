#include "PCH.h"

#include "runtime/ReticleRenderer.h"
#include "runtime/ReticleStereo.h"
#include "runtime/WeaponEmitterScene.h"
#include "runtime/ReticleShaders.h"
#include "runtime/ReticleDrawHook.h"
#include "runtime/ReticleRunPass.h"
#include "runtime/ReticleBatchRouting.h"
#include "runtime/ReticlePassSubmission.h"
#include "runtime/ReticleQualification.h"
#include "runtime/ReticleMeshReadback.h"

#include <RPS/Runtime/HookChain.h>
#include "runtime/ReticleVisibilityProbe.h"
#include "runtime/ReticleVertexColor.h"
#include "runtime/ReticleCachePolicy.h"
#include "runtime/Fo4VrScene.h"
#include "runtime/RenderPassLifetimeTrace.h"
#include "support/CrashCapture.h"

#include <DirectXMath.h>
#include <DirectXPackedVector.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <mutex>
#include <span>
#include <vector>

namespace rock_emitters
{
    namespace
    {
        using Microsoft::WRL::ComPtr;
        using namespace DirectX;
        using Vec3 = reticle_policy::Vec3;
        namespace qualification = reticle_qualification;
        using DrawPass = void (*)(void*, void*);
        using DrawBatches = void (*)(void*, std::uint8_t, void*);
        using RunPass = std::uint8_t (*)(void*, std::uint8_t, void*);
        using RunPackets = void (*)(void**, std::uint32_t, void*);
        using ContextAction = void (*)(void*);
        using DrawShape = void (*)(void*, void*, std::uint32_t, std::uint32_t);
        using FirstPersonRoot = RE::NiNode* (*)(RE::PlayerCharacter*, bool);

        // Cached effect batches bypass the shared geometry draw entry. Split
        // only the selected effect pass at batch execution, then let native
        // setup/draw/restore reach the same qualified replacement below.
        constexpr std::uintptr_t kDrawPass = 0x28909C0;
        constexpr std::uintptr_t kDrawBatches = 0x28AA8D0;
        constexpr std::uintptr_t kWaitForPackets = 0x28AAD50;
        constexpr std::uintptr_t kRunPackets = 0x28AAF00;
        constexpr std::uintptr_t kRunPass = 0x2891040;
        constexpr std::uintptr_t kRestorePass = 0x2891300;
        constexpr std::uintptr_t kDrawShape = 0x1D8E7C0;
        constexpr std::uintptr_t kFirstPersonRoot = 0xF09300;
        constexpr std::size_t kMaximumParentDepth = 64;
        constexpr std::size_t kMaximumOpticChildren = 96;
        constexpr std::size_t kMaximumReticles = 4;

        using RenderPassPrefix = reticle_pass::Record;

        // Synchronous RunPass -> drawHook scope on this batch's thread. Never
        // mutate the engine's pass or allow a native draw of our local copy.
        struct CorrectionOnlyPass;
        thread_local CorrectionOnlyPass* currentCorrectionOnly{};
        struct CorrectionOnlyPass
        {
            void* pass;
            bool drawn{};
            CorrectionOnlyPass* previous{ currentCorrectionOnly };
            explicit CorrectionOnlyPass(void* value) noexcept : pass(value) { currentCorrectionOnly=this; }
            ~CorrectionOnlyPass() { currentCorrectionOnly=previous; }
            CorrectionOnlyPass(const CorrectionOnlyPass&) = delete;
            CorrectionOnlyPass& operator=(const CorrectionOnlyPass&) = delete;
        };

        struct PacketBatchPrefix
        {
            void* job;
            const std::uint32_t* groupEnds;
            std::byte unused10[8];
            std::uint32_t groupCount;
            std::byte unused1C[4];
            void** packets;
            std::byte unused28[8];
            std::uint32_t packetCount;
        };
        static_assert(offsetof(PacketBatchPrefix, groupCount) == 0x18);
        static_assert(offsetof(PacketBatchPrefix, packets) == 0x20);
        static_assert(offsetof(PacketBatchPrefix, packetCount) == 0x30);

        enum class Stage : std::uint32_t
        {
            Idle, NativeContext, Stereo, Geometry, Resources, Depth, Texture,
            Drawn, ShaderCompile, HookMismatch, Exception,
            AwaitingPass, SampleBusy, NoSample, SampleInvalidated, SampleStale,
            WrongReticle, SkeletonChanged, AncestorCulled, ParentLimit,
            OtherShader, OpticChanged, Qualifying, Unsupported
        };

        const char* stageName(Stage stage) noexcept
        {
            switch (stage) {
            case Stage::Idle: return "idle";
            case Stage::NativeContext: return "native-context";
            case Stage::Stereo: return "stereo-inputs";
            case Stage::Geometry: return "glass-geometry";
            case Stage::Resources: return "gpu-resources";
            case Stage::Depth: return "depth-buffer";
            case Stage::Texture: return "reticle-texture";
            case Stage::Drawn: return "drawn";
            case Stage::ShaderCompile: return "shader-compile";
            case Stage::HookMismatch: return "hook-signature";
            case Stage::Exception: return "render-exception";
            case Stage::AwaitingPass: return "awaiting-reticle-pass";
            case Stage::SampleBusy: return "sample-busy";
            case Stage::NoSample: return "no-target-sample";
            case Stage::SampleInvalidated: return "sample-invalidated";
            case Stage::SampleStale: return "sample-stale";
            case Stage::WrongReticle: return "different-reticle-instance";
            case Stage::SkeletonChanged: return "skeleton-changed";
            case Stage::AncestorCulled: return "ancestor-culled";
            case Stage::ParentLimit: return "outside-selected-skeleton";
            case Stage::OtherShader: return "non-effect-pass";
            case Stage::OpticChanged: return "optic-geometry-changed";
            case Stage::Qualifying: return "reading-optic-meshes";
            case Stage::Unsupported: return "native-unsupported-optic";
            }
            return "unknown";
        }

        struct Sample
        {
            // The drawn sight's aim, copied from aims[reticleIndex] once the
            // render pass identifies which candidate it is.
            reticle_policy::Target target{};
            std::uint64_t generation{};
            std::array<ReticleAim,kMaximumReticles> aims{};
            std::uint64_t epoch{};
            std::uint64_t milliseconds{};
            std::uintptr_t skeletonWitness{}; // comparison only; never dereferenced
            std::uintptr_t reticleWitness{}; // assigned from a matching live render pass
            std::array<std::uintptr_t,kMaximumReticles> candidates{};
            std::size_t reticleIndex{};
            Vec3 boreDirection{};
            bool visibilityAssist{};
            float brightness{ 2.0f };
            bool stereoDiagnostics{};
        };

        struct alignas(16) Constants
        {
            XMFLOAT4X4 localToWorld{};
            XMFLOAT4X4 viewProjection[2]{};
            XMFLOAT4 originAdjust[2]{};
            XMFLOAT4 eye[2]{};
            XMFLOAT4 aimForward[2]{};
            XMFLOAT4 aimRight[2]{};
            XMFLOAT4 aimUp[2]{};
            XMFLOAT4 depthPlane{};
            XMFLOAT4 depthRange{};
            XMFLOAT4 tint{ 1, 1, 1, 1 };
            XMFLOAT4 uvTransform{0,0,1,1};
            XMFLOAT4 visibility{};
        };
        static_assert(sizeof(Constants) == 432);

        struct Resources
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11VertexShader> vertex;
            ComPtr<ID3D11PixelShader> pixel;
            ComPtr<ID3D11ComputeShader> visibility;
            ComPtr<ID3D11BlendState> assistedBlend;
            ComPtr<ID3D11InputLayout> halfLayout;
            ComPtr<ID3D11InputLayout> fullLayout;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11SamplerState> sampler;
            ComPtr<ID3D11DepthStencilState> depth;
            D3D11_DEPTH_STENCIL_DESC depthDescription{};
            std::array<ComPtr<ID3D11RasterizerState>,2> rasterizers;
            std::array<D3D11_RASTERIZER_DESC,2> rasterizerDescriptions{};
        };

        struct MeshIdentity
        {
            std::uintptr_t shape{}, data{}, material{};
            std::uint64_t descriptor{}, flags{};
            std::uint32_t triangles{};
            std::uint16_t vertices{}, alphaFlags{};
            qualification::Role role{};
            RE::NiTransform local{}; // accumulated relative to the optic parent
        };
        struct Optic
        {
            RE::NiNode* parent{};
            RE::NiAVObject* inspectedNode{}; // borrowed only for this call
            std::array<RE::BSTriShape*, qualification::maximumMeshes> shapes{};
            std::array<MeshIdentity, qualification::maximumMeshes> identities{};
            std::size_t count{};
        };
        struct MeshCopy
        {
            ReticleMeshReadback vertices, indices;
            std::vector<qualification::Vertex> localVertices;
            std::vector<qualification::Vertex> decoded;
            std::vector<std::uint16_t> triangles;
            UINT stride{}, uvOffset{}, colorOffset{};
            std::array<float,4> vertexTint{1,1,1,1};
            bool fullPrecision{}, vertexReady{}, indexReady{}, hasColor{};
        };
        struct QualificationCache
        {
            std::uint64_t generation{};
            std::array<MeshIdentity, qualification::maximumMeshes> identities{};
            std::array<MeshCopy, qualification::maximumMeshes> copies{};
            std::size_t count{}, nextCopy{};
            using Status=reticle_cache::State;
            Status status{};
            bool buffersReady{}, retryReadback{};
            qualification::Frame frame{};
            ReticleVisibilityProbe visibility;
            ReticleVisibilityProbe::Result reportedVisibility{ ReticleVisibilityProbe::Result::Pending };
            std::uint64_t lastVisibilityReport{};
            std::uint64_t lastQualificationReport{};
            std::uint64_t lastRejection{};
        };

        struct SelectionInfo
        {
            std::size_t visited{}, shapes{}, namedReticles{};
            bool truncated{};
            bool operator==(const SelectionInfo&) const = default;
        };

        struct State
        {
            // Producer: ROCK animation owner. Consumer: the engine's immediate
            // render-context owner. Both use try_lock and never wait for peers.
            std::mutex sampleMutex;
            Sample sample{};
            std::atomic_uint64_t epoch{ 1 };
            std::atomic<Stage> stage{ Stage::Idle };
            std::atomic_uint64_t draws{ 0 };
            std::atomic_uint32_t hookThreads{ 0 };
            std::atomic_uint64_t reticlePasses{ 0 };
            std::atomic_uint64_t selectedPasses{ 0 };
            std::atomic_uint64_t effectPasses{ 0 };
            std::atomic_uint64_t packetReroutes{ 0 };
            std::atomic_uintptr_t rejectedShaderVtable{ 0 };
            std::array<std::atomic_uintptr_t,kMaximumReticles> renderWitness{};
            std::atomic_bool resetQualification{ false };
            std::array<std::atomic_uint64_t,kMaximumReticles> rejectedOpticGeneration{};
            std::array<std::uint64_t,kMaximumReticles> rejectedMaterialGeneration{};
            std::array<std::atomic_uint64_t,kMaximumReticles> rejectedTechniqueGeneration{};
            std::atomic_uint64_t techniqueRecoveries{};
            std::atomic_uint64_t geometryReloads{}, poseRefits{};
            ComPtr<ID3DBlob> vertexCode;
            ComPtr<ID3DBlob> pixelCode;
            ComPtr<ID3DBlob> visibilityCode;
            std::uint64_t lastStereoDiagnostic{}; // render owner only
            std::atomic_bool stereoDiagnostics{};
            std::atomic_uint64_t lastNativeStereoDiagnostic{};
            Resources gpu; // render owner only, no engine scene pointers retained
            std::array<QualificationCache,kMaximumReticles> qualifications; // same owner; value/COM data only
            std::uintptr_t contextSlot{};
            std::uintptr_t stereoSlot{};
            std::uintptr_t renderer{};
            std::uintptr_t effectShaderVtable{};
            std::uintptr_t effectMaterialVtable{};
            DrawPass original{};
            DrawBatches originalBatches{};
            ContextAction waitForPackets{};
            RunPackets runPackets{};
            RunPass runPass{};
            ContextAction restorePass{};
            DrawShape bindShape{};
            FirstPersonRoot firstPerson{};
            std::atomic<DWORD> renderThread{};
            bool attempted{};
            bool installed{};
            Stage lastReported{ Stage::Idle };
            std::uint64_t lastReportTime{};
            std::array<std::uint64_t,2> selectedGenerations{}; // animation owner only
            std::uintptr_t selectedSkeleton{};
            std::array<std::uintptr_t,kMaximumReticles> selectedReticles{};
            // The weapon slot whose attachment holds each selected sight.
            std::array<std::uint8_t,kMaximumReticles> selectedSlots{};
            std::uint64_t nextSelectionRefresh{};
            SelectionInfo lastSelectionInfo{};
        };

        State& state()
        {
            // F4SE plugins and these call hooks have process lifetime. Scene
            // state is borrowed only inside a draw; COM resources are owned.
            static State value;
            return value;
        }

        bool plausible(std::uintptr_t p) noexcept
        {
            return p >= 0x10000 && p <= 0x00007FFFFFFFFFFF && (p & 7) == 0;
        }

        bool readBytes(std::uintptr_t p, void* output, std::size_t bytes) noexcept
        {
            if (p < 0x10000 || p > 0x00007FFFFFFFFFFF - bytes) return false;
            __try {
                std::memcpy(output, reinterpret_cast<const void*>(p), bytes);
                return true;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        template<class T> bool read(std::uintptr_t p, T& value) noexcept
        {
            return readBytes(p, &value, sizeof(value));
        }

        bool executable(std::uintptr_t address) noexcept
        {
            MEMORY_BASIC_INFORMATION page{};
            if (!VirtualQuery(reinterpret_cast<const void*>(address), &page, sizeof(page)) ||
                page.State != MEM_COMMIT || (page.Protect & PAGE_GUARD)) return false;
            const auto protection = page.Protect & 0xFF;
            return protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
                protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
        }

        std::string signatureText(std::span<const std::uint8_t> bytes)
        {
            std::string text;
            for (const auto byte : bytes) {
                if (!text.empty()) text += ' ';
                text += fmt::format("{:02X}", byte);
            }
            return text;
        }

        std::uintptr_t ripAddress(std::uintptr_t instruction,
            const std::array<std::uint8_t, 3>& prefix) noexcept
        {
            std::array<std::uint8_t, 7> bytes{};
            if (!read(instruction, bytes) || !std::equal(prefix.begin(), prefix.end(), bytes.begin())) return 0;
            std::int32_t displacement{};
            std::memcpy(&displacement, bytes.data() + 3, sizeof(displacement));
            return instruction + 7 + displacement;
        }

        std::string_view materialName(RE::BSGeometry* shape) noexcept
        {
            const auto* property = shape->GetRuntimeData().properties[1].get();
            return property && property->name.c_str() ? std::string_view(property->name.c_str()) : std::string_view{};
        }

        bool effectMaterial(RE::BSGeometry* shape, std::uintptr_t& material) noexcept;

        qualification::Role shapeRole(RE::BSGeometry* shape) noexcept
        {
            const auto node=shape->name.c_str() ? std::string_view(shape->name.c_str()) : std::string_view{};
            const auto named=qualification::role(node,materialName(shape));
            if (named!=qualification::Role::Other) return named;
            std::uintptr_t material{},texture{};
            if (!effectMaterial(shape,material) || !read(material+0x48,texture) || !plausible(texture)) return named;
            // NiTexture+10 is a BSFixedString, not a raw char pointer. Its
            // pool entry is interpreted by the same accessor used by the game.
            const auto filename=reinterpret_cast<const RE::NiTexture*>(texture)->GetName();
            const auto textured=qualification::role(node,materialName(shape),filename);
            if (textured!=qualification::Role::Other) return textured;
            const auto property=reinterpret_cast<std::uintptr_t>(shape->GetRuntimeData().properties[1].get());
            std::uint64_t flags{};
            if (!read(property+0x30,flags) || !qualification::opticalGlowDot(node,filename,(flags&(1ull<<6))!=0,true)) return textured;
            // Vanilla reflex dots have anonymous inline effect materials and
            // GlowSpotLinear artwork. Their adjacent glass distinguishes them
            // from ordinary tritium markers. Full aperture qualification still
            // checks the actual geometry before any native draw is replaced.
            if (const auto* parent=shape->parent) {
                const auto& siblings=parent->GetRuntimeData().children;
                if (siblings.capacity()<=kMaximumOpticChildren) {
                    for(std::uint16_t i=0;i<siblings.capacity();++i) {
                        auto* sibling=siblings[i].get();
                        auto* geometry=sibling ? sibling->IsTriShape() : nullptr;
                        if (geometry && !geometry->GetAppCulled() &&
                            qualification::role(geometry->name.c_str() ? geometry->name.c_str() : "",materialName(geometry))==qualification::Role::Lens)
                            return qualification::Role::Reticle;
                    }
                }
            }
            return textured;
        }

        RE::NiTransform compose(const RE::NiTransform& parent, const RE::NiTransform& local) noexcept
        {
            RE::NiTransform out{};
            out.scale=parent.scale*local.scale;
            for (std::size_t i=0;i<3;++i) for (std::size_t j=0;j<3;++j)
                out.rotate.entry[i][j]=local.rotate.entry[i][0]*parent.rotate.entry[0][j]+local.rotate.entry[i][1]*parent.rotate.entry[1][j]+local.rotate.entry[i][2]*parent.rotate.entry[2][j];
            const auto& t=local.translate;
            out.translate={parent.translate.x+parent.scale*(t.x*parent.rotate.entry[0][0]+t.y*parent.rotate.entry[1][0]+t.z*parent.rotate.entry[2][0]),
                parent.translate.y+parent.scale*(t.x*parent.rotate.entry[0][1]+t.y*parent.rotate.entry[1][1]+t.z*parent.rotate.entry[2][1]),
                parent.translate.z+parent.scale*(t.x*parent.rotate.entry[0][2]+t.y*parent.rotate.entry[1][2]+t.z*parent.rotate.entry[2][2])};
            return out;
        }

        bool effectMaterial(RE::BSGeometry* shape, std::uintptr_t& material) noexcept
        {
            const auto property=reinterpret_cast<std::uintptr_t>(shape->GetRuntimeData().properties[1].get());
            std::uintptr_t table{};
            // SetupGeometry uses geometry+178 -> property+58. The effect
            // material ctor and dtor agree on the exact live vtable identity.
            return plausible(property) && read(property+0x58,material) && plausible(material) &&
                read(material,table) && table==state().effectMaterialVtable;
        }

        std::string_view nodeName(const RE::NiAVObject* node) noexcept
        {
            return node && node->name.c_str() ? std::string_view(node->name.c_str()) : std::string_view{};
        }

        // A null reason means accepted. Keep each predicate distinct: the
        // runtime scene may differ from the source NIF or its exported GLB.
        const char* collectAtParent(RE::BSGeometry* reticle, RE::NiNode* parent, Optic& optic) noexcept
        {
            optic={};optic.parent=parent;optic.inspectedNode=reticle;
            if (!parent) return "missing-optic-parent";
            optic.inspectedNode=parent;
            struct Pending { RE::NiAVObject* node; RE::NiTransform parent; };
            std::array<Pending,kMaximumOpticChildren> pending{};
            const auto& children=parent->GetRuntimeData().children;
            if (children.capacity()>pending.size()) return "parent-child-capacity";
            RE::NiTransform identity{};identity.scale=1;
            for (std::size_t i=0;i<3;++i) identity.rotate.entry[i][i]=1;
            std::size_t count=0,visited=0,lenses=0;bool found=false;
            optic.count=1;
            for (std::uint16_t i=0;i<children.capacity();++i) if (children[i]) pending[count++]={children[i].get(),identity};
            std::size_t totalTriangles=0;
            while(count) {
                const auto item=pending[--count];auto* node=item.node;optic.inspectedNode=node;
                if (node->GetAppCulled()) continue;
                if (++visited>pending.size()) return "subtree-node-limit";
                if (!fo4vr_scene::finiteTransform(node->local) || node->local.scale<=0) return "invalid-local-transform";
                const auto local=compose(item.parent,node->local);
                if (auto* branch=node->IsNode()) {
                    const auto& nested=branch->GetRuntimeData().children;
                    if (nested.capacity()>pending.size()-count) return "subtree-child-capacity";
                    for (std::uint16_t i=0;i<nested.capacity();++i) if (nested[i]) pending[count++]={nested[i].get(),local};
                    continue;
                }
                auto* shape=node->IsTriShape();
                if (!shape) continue;
                const auto role=shapeRole(shape);
                if (role==qualification::Role::Reticle && shape!=reticle) continue;
                const auto& data=shape->GetRuntimeData();const auto& mesh=shape->GetTriShapeRuntimeData();
                // Type8 is BSSubIndexTriShape: verified constructors and native
                // subindex draw use the same base counts and static buffers.
                if (data.type!=3 && data.type!=8) return "unsupported-geometry-buffers";
                if (data.skinInstance || data.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED)) return "skinned-geometry";
                if (!data.rendererData) return "missing-renderer-data";
                if (!data.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX)) return "missing-position";
                if (mesh.numVertices<3 || mesh.numVertices>qualification::maximumVertices || !mesh.numTriangles) return "mesh-counts";
                totalTriangles+=mesh.numTriangles;
                if (totalTriangles>qualification::maximumTriangles) return "triangle-budget";
                const auto property=reinterpret_cast<std::uintptr_t>(data.properties[1].get());
                std::uint64_t flags{};std::uintptr_t material{};std::uint16_t alpha{};
                if (!plausible(property) || !read(property+0x30,flags) || !read(property+0x58,material) || !plausible(material)) return "material-read";
                if (data.properties[0] && !read(reinterpret_cast<std::uintptr_t>(data.properties[0].get())+0x28,alpha)) return "alpha-property-read";
                std::size_t index{};
                if (shape==reticle) {
                    if (!effectMaterial(shape,material)) return "reticle-material-type";
                    if (!data.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_UV)) return "reticle-uv-missing";
                    found=true;index=0;
                } else {
                    if (optic.count==optic.shapes.size()) return "mesh-budget";
                    index=optic.count++;
                    if (role==qualification::Role::Lens && (alpha&0x201)) ++lenses;
                }
                optic.shapes[index]=shape;
                optic.identities[index]={reinterpret_cast<std::uintptr_t>(shape),reinterpret_cast<std::uintptr_t>(data.rendererData),
                    material,data.vertexDesc.desc,flags,mesh.numTriangles,mesh.numVertices,alpha,role,local};
            }
            optic.inspectedNode=parent;
            if (!found) return "reticle-hidden";
            if (!lenses) return "lens-count";
            return nullptr;
        }

        const char* collectOptic(RE::BSGeometry* reticle, Optic& optic) noexcept
        {
            auto* parent=reticle->parent;const char* reason="missing-optic-parent";
            Optic authoredSurface{};bool haveAuthoredSurface=false;
            // Small wrapper nodes are common around a reticle. Search outward
            // to the first assembly with a lens instead of requiring siblings.
            for (unsigned depth=0;parent && depth<6;++depth,parent=parent->parent) {
                reason=collectAtParent(reticle,parent,optic);
                if (!reason) return nullptr;
                if (std::string_view(reason)!="lens-count") break;
                if (!haveAuthoredSurface && optic.count>=2) {
                    authoredSurface=optic;haveAuthoredSurface=true;
                }
            }
            if (haveAuthoredSurface) { optic=authoredSurface;return nullptr; }
            return reason;
        }

        void reportOpticStructure(RE::BSGeometry* reticle, const Optic& optic, const Sample& sample, const char* reason)
        {
            const auto base=REL::Module::get().base();
            const auto relative=[&](std::uintptr_t p) { return p>=base ? p-base : 0; };
            logger::info("Generic reticle qualification generation={} result={} node='{}' parent='{}' reticle='{}' material='{}' expectedEffectMaterialRva=0x{:X} (native draw retained).",
                sample.generation,reason,nodeName(optic.inspectedNode),nodeName(optic.parent),nodeName(reticle),materialName(reticle),relative(state().effectMaterialVtable));
            // One bounded value snapshot per rejected generation, while the
            // render call owns the live objects. No pointers are retained.
            std::array<RE::NiAVObject*,kMaximumOpticChildren> pending{};
            pending[0]=optic.parent ? static_cast<RE::NiAVObject*>(optic.parent) : reticle;
            std::size_t count=1,visited=0;
            while (count && visited<pending.size()) {
                auto* node=pending[--count];++visited;
                if (auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    logger::info("Optic structure node='{}' culled={} childSlots={} localScale={:.6f} finiteTransform={}",nodeName(node),node->GetAppCulled(),children.capacity(),node->local.scale,fo4vr_scene::finiteTransform(node->local));
                    if (children.capacity()>pending.size()-count) {logger::info("Optic structure snapshot truncated: child capacity.");break;}
                    for (std::uint16_t i=0;i<children.capacity();++i) if (children[i]) pending[count++]=children[i].get();
                    continue;
                }
                auto* shape=node->IsTriShape();
                if (!shape) {logger::info("Optic structure node='{}' culled={} triangleShape=false",nodeName(node),node->GetAppCulled());continue;}
                const auto& data=shape->GetRuntimeData();const auto& mesh=shape->GetTriShapeRuntimeData();
                const auto property=reinterpret_cast<std::uintptr_t>(data.properties[1].get());
                std::uint64_t flags{};std::uint16_t alpha{};float propertyAlpha{};
                std::uintptr_t material{},table{},effectData{},alphaTable{};
                const bool propertyRead=plausible(property) && read(property+0x30,flags) && read(property+0x58,material) && read(property+0x28,propertyAlpha) && read(property+0x50,effectData);
                const bool materialRead=plausible(material) && read(material,table);
                const auto alphaProperty=reinterpret_cast<std::uintptr_t>(data.properties[0].get());
                const bool alphaRead=!alphaProperty || (plausible(alphaProperty) && read(alphaProperty+0x28,alpha) && read(alphaProperty,alphaTable));
                const auto role=shapeRole(shape);

                logger::info("Optic structure mesh='{}' role={} culled={} type={} skin={} renderer={} vertices={} triangles={} descriptor=0x{:X} localScale={:.6f} finiteTransform={}",
                    nodeName(node),role==qualification::Role::Reticle?"reticle":role==qualification::Role::Lens?"lens":"other",node->GetAppCulled(),data.type,bool(data.skinInstance),data.rendererData!=nullptr,mesh.numVertices,mesh.numTriangles,data.vertexDesc.desc,node->local.scale,fo4vr_scene::finiteTransform(node->local));
                logger::info("Optic material mesh='{}' path='{}' reads(property/material/alpha)={}/{}/{} flags=0x{:016X} alphaFlags=0x{:04X} blend={}->{} test={} propertyAlpha={:.6f} effectData={} materialVtableRva=0x{:X} alphaVtableRva=0x{:X}",
                    nodeName(node),materialName(shape),propertyRead,materialRead,alphaRead,flags,alpha,(alpha>>1)&15,(alpha>>5)&15,(alpha&0x200)!=0,propertyAlpha,effectData!=0,relative(table),relative(alphaTable));
                if (materialRead && table==state().effectMaterialVtable) {
                    std::array<float,4> uv{},rgba{};float emission{};std::uintptr_t texture{},textureData{},view{};
                    const bool valuesRead=read(material+0x0C,uv) && read(material+0x38,rgba) && read(material+0x74,emission);
                    const bool textureRead=read(material+0x48,texture) && plausible(texture) && read(texture+0x38,textureData) && plausible(textureData) && read(textureData,view) && plausible(view);
                    logger::info("Optic effect mesh='{}' valuesRead={} uv=({:.6f},{:.6f},{:.6f},{:.6f}) rgba=({:.6f},{:.6f},{:.6f},{:.6f}) emission={:.6f} sourceTextureReady={}",
                        nodeName(node),valuesRead,uv[0],uv[1],uv[2],uv[3],rgba[0],rgba[1],rgba[2],rgba[3],emission,textureRead);
                }
            }
            if (count) logger::info("Optic structure snapshot truncated: node limit.");
        }

        bool inCurrentSkeleton(RE::BSGeometry* geometry, const Sample& sample) noexcept
        {
            auto& s = state();
            if (reinterpret_cast<std::uintptr_t>(geometry) != sample.reticleWitness) {
                s.stage.store(Stage::WrongReticle, std::memory_order_relaxed);
                return false;
            }
            s.selectedPasses.fetch_add(1, std::memory_order_relaxed);
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* root = player ? state().firstPerson(player, true) : nullptr;
            if (!root || reinterpret_cast<std::uintptr_t>(root) != sample.skeletonWitness) {
                s.stage.store(Stage::SkeletonChanged, std::memory_order_relaxed);
                return false;
            }
            auto* node = static_cast<RE::NiAVObject*>(geometry);
            for (std::size_t i = 0; node && i < kMaximumParentDepth; ++i, node = node->parent) {
                if (node->GetAppCulled()) {
                    s.stage.store(Stage::AncestorCulled, std::memory_order_relaxed);
                    return false;
                }
                if (node == root) return true;
            }
            s.stage.store(Stage::ParentLimit, std::memory_order_relaxed);
            return false;
        }

        constexpr std::uint8_t kNoSlot = 0xFF;

        // The weapon slot of a sight: the skeleton's native equipment
        // attachment above it. Index 0 hangs under "Weapon" and index 1 under
        // "WeaponLeft", whichever hand holds it. Weapon models can carry their
        // own "Weapon" bone, so the outermost match is the attachment. Read
        // while the selection walk holds the live tree.
        std::uint8_t owningSlot(const RE::NiAVObject* node) noexcept
        {
            std::uint8_t slot=kNoSlot;
            for (unsigned depth=0;node && depth<64;++depth,node=node->parent) {
                if (!node->IsNode()) continue;
                const auto name=nodeName(node);
                if (name=="Weapon") slot=0;
                else if (name=="WeaponLeft") slot=1;
            }
            return slot;
        }

        std::array<std::uintptr_t,kMaximumReticles> selectReticles(RE::NiNode* root,
            std::array<std::uint8_t,kMaximumReticles>& slots, SelectionInfo& info) noexcept
        {
            std::array<RE::NiAVObject*,512> pending{};
            std::array<std::uintptr_t,kMaximumReticles> selected{};
            slots.fill(kNoSlot);
            std::size_t count=1,visited=0,found=0;pending[0]=root;
            while(count && visited++<pending.size()) {
                auto* node=pending[--count];if (!node) continue;
                // Include hidden variants for discovery only. A live native draw
                // and visible ancestry are still required before correction.
                if (auto* shape=node->IsTriShape()) {
                    ++info.shapes;
                    if (shapeRole(shape)==qualification::Role::Reticle) {
                        ++info.namedReticles;
                        std::uintptr_t material{};
                        if (effectMaterial(shape,material)) {
                            slots[found]=owningSlot(shape);
                            selected[found++]=reinterpret_cast<std::uintptr_t>(shape);
                            if (found==selected.size()) break;
                        }
                    }
                }
                if (auto* branch=node->IsNode()) {
                    const auto& children=branch->GetRuntimeData().children;
                    if (children.capacity()>pending.size()-count) { info.truncated=true; break; }
                    for (std::uint16_t i=0;i<children.capacity();++i) if (children[i]) pending[count++]=children[i].get();
                }
            }
            info.visited=visited;
            info.truncated=info.truncated || (count && found<selected.size());
            return selected;
        }

        XMFLOAT4 vector4(const Vec3& v, float w = 0) noexcept { return { v.x, v.y, v.z, w }; }
        Vec3 point(const RE::NiPoint3& v) noexcept { return { v.x, v.y, v.z }; }

        RE::NiPoint3 transformPoint(const RE::NiTransform& t, const RE::NiPoint3& p) noexcept
        {
            return { t.translate.x + t.scale * (p.x * t.rotate.entry[0][0] + p.y * t.rotate.entry[1][0] + p.z * t.rotate.entry[2][0]),
                t.translate.y + t.scale * (p.x * t.rotate.entry[0][1] + p.y * t.rotate.entry[1][1] + p.z * t.rotate.entry[2][1]),
                t.translate.z + t.scale * (p.x * t.rotate.entry[0][2] + p.y * t.rotate.entry[1][2] + p.z * t.rotate.entry[2][2]) };
        }

        bool sameResources(const MeshIdentity& a, const MeshIdentity& b) noexcept
        {
            if (a.shape!=b.shape || a.data!=b.data || a.material!=b.material || a.descriptor!=b.descriptor ||
                ((a.flags^b.flags)&~((1ull<<39)|(1ull<<43)))!=0 || a.triangles!=b.triangles || a.vertices!=b.vertices || a.alphaFlags!=b.alphaFlags || a.role!=b.role) return false;
            return true;
        }

        bool samePose(const MeshIdentity& a, const MeshIdentity& b) noexcept
        {
            if (a.local.scale!=b.local.scale || a.local.translate!=b.local.translate) return false;
            for (std::size_t i=0;i<3;++i) for (std::size_t j=0;j<3;++j)
                if (a.local.rotate.entry[i][j]!=b.local.rotate.entry[i][j]) return false;
            return true;
        }

        bool qualifyOptic(ID3D11Device* device, ID3D11DeviceContext* context, const Optic& optic, const Sample& sample)
        {
            auto& s=state(); auto& cache=s.qualifications[sample.reticleIndex];
            bool resourcesMatch=cache.generation==sample.generation && cache.count==optic.count;
            bool poseMatches=resourcesMatch;
            for (std::size_t i=0;resourcesMatch && i<optic.count;++i) {
                resourcesMatch=sameResources(cache.identities[i],optic.identities[i]);
                poseMatches=poseMatches && samePose(cache.identities[i],optic.identities[i]);
            }
            const auto now=GetTickCount64();
            const auto action=reticle_cache::choose(cache.status,resourcesMatch,poseMatches,cache.buffersReady,
                cache.retryReadback && now-cache.lastRejection>=500);
            if (action==reticle_cache::Action::Reuse) return true;
            if (action==reticle_cache::Action::KeepRejected) {
                s.stage.store(Stage::Unsupported,std::memory_order_relaxed);return false;
            }
            if (cache.status==QualificationCache::Status::Rejected && resourcesMatch &&
                now-cache.lastRejection<500) {
                s.stage.store(Stage::Unsupported,std::memory_order_relaxed);return false;
            }
            if (action==reticle_cache::Action::Reload) {
                s.geometryReloads.fetch_add(1,std::memory_order_relaxed);
                const auto lastReport=cache.generation==sample.generation ? cache.lastQualificationReport : 0;
                cache={}; cache.generation=sample.generation;cache.lastQualificationReport=lastReport;
                cache.identities=optic.identities;cache.count=optic.count;cache.status=QualificationCache::Status::Pending;
            }
            if (action==reticle_cache::Action::Refit) s.poseRefits.fetch_add(1,std::memory_order_relaxed);
            const auto reject=[&](const char* reason, bool retryReadback=false) {
                cache.status=QualificationCache::Status::Rejected;
                cache.lastRejection=now;
                cache.retryReadback=retryReadback;
                for (auto& copy:cache.copies) { copy.vertices.reset();copy.indices.reset(); }
                if (!cache.lastQualificationReport || now-cache.lastQualificationReport>=5000) {
                    logger::info("Generic reticle qualification generation={} result={} (native draw retained).",sample.generation,reason);
                    cache.lastQualificationReport=now;
                }
                return false;
            };
            s.stage.store(Stage::Qualifying,std::memory_order_relaxed);
            // Every mesh is copied in this one pass, so a sight's activation
            // costs the GPU's readback latency rather than a frame per mesh.
            if (cache.nextCopy<optic.count) {
                while (cache.nextCopy<optic.count) {
                    const auto i=cache.nextCopy++;
                    auto& copy=cache.copies[i];const auto& id=optic.identities[i];
                    s.bindShape(reinterpret_cast<void*>(s.renderer),optic.shapes[i]->GetRuntimeData().rendererData,0,0);
                    ComPtr<ID3D11Buffer> vb,ib;UINT offset{},indexOffset{};DXGI_FORMAT format{};
                    context->IAGetVertexBuffers(0,1,vb.GetAddressOf(),&copy.stride,&offset);
                    context->IAGetIndexBuffer(ib.GetAddressOf(),&format,&indexOffset);
                    // Always return engine and actual D3D binding to the original
                    // reticle before falling back to its native draw.
                    s.bindShape(reinterpret_cast<void*>(s.renderer),optic.shapes[0]->GetRuntimeData().rendererData,0,0);
                    copy.fullPrecision=(id.descriptor & (std::uint64_t(RE::BSGraphics::Vertex::VF_FULLPREC)<<44))!=0;
                    copy.uvOffset=UINT((id.descriptor>>6)&0x3C);
                    if (!vb || !ib || !copy.stride) return reject("buffers-not-ready",true);
                    const auto& descriptor=optic.shapes[i]->GetRuntimeData().vertexDesc;
                    copy.hasColor=i==0 && (id.flags&(1ull<<37))!=0;
                    if (copy.hasColor) {
                        copy.colorOffset=descriptor.GetAttributeOffset(RE::BSGraphics::Vertex::VA_COLOR);
                        if (!descriptor.HasFlag(RE::BSGraphics::Vertex::VF_COLORS) ||
                            copy.colorOffset<copy.uvOffset+4 || copy.colorOffset+4>copy.stride)
                            return reject("invalid-reticle-color-layout");
                    }
                    if (format!=DXGI_FORMAT_R16_UINT || copy.stride!=((id.descriptor&15)*4) ||
                        copy.stride<(copy.fullPrecision?16u:8u) || (i==0 && (copy.uvOffset<(copy.fullPrecision?16u:8u) || copy.uvOffset+4>copy.stride)) ||
                        copy.stride*id.vertices>ReticleMeshReadback::maximumBytes) return reject("unsupported-buffer-layout");
                    if (!copy.vertices.begin(device,context,vb.Get(),offset,copy.stride*id.vertices) ||
                        !copy.indices.begin(device,context,ib.Get(),indexOffset,id.triangles*6)) return reject("buffer-copy-unavailable",true);
                    copy.localVertices.resize(id.vertices);copy.decoded.resize(id.vertices);copy.triangles.resize(id.triangles*3);
                }
                return false;
            }
            using Poll=ReticleMeshReadback::Poll;
            for (std::size_t i=0;i<optic.count;++i) {
                auto& copy=cache.copies[i];
                if (!copy.vertexReady) {
                    auto colorResult=reticle_vertex_color::Result::Uniform;
                    const auto result=copy.vertices.inspect(context,[&](const std::byte* bytes) {
                        if (copy.hasColor) {
                            colorResult=reticle_vertex_color::readUniform(
                                {bytes,copy.stride*copy.decoded.size()},copy.decoded.size(),
                                copy.stride,copy.colorOffset,copy.vertexTint);
                            if (colorResult!=reticle_vertex_color::Result::Uniform) return false;
                        }
                        for (std::size_t v=0;v<copy.decoded.size();++v) {
                            const auto* data=bytes+v*copy.stride;RE::NiPoint3 p{};
                            if (copy.fullPrecision) std::memcpy(&p,data,sizeof(p));
                            else { std::array<DirectX::PackedVector::HALF,4> half{};std::memcpy(half.data(),data,8);
                                p={DirectX::PackedVector::XMConvertHalfToFloat(half[0]),DirectX::PackedVector::XMConvertHalfToFloat(half[1]),DirectX::PackedVector::XMConvertHalfToFloat(half[2])}; }
                            copy.localVertices[v].position=point(p);
                            if (i==0) { std::array<DirectX::PackedVector::HALF,2> uv{};std::memcpy(uv.data(),data+copy.uvOffset,4);
                                copy.localVertices[v].u=DirectX::PackedVector::XMConvertHalfToFloat(uv[0]);copy.localVertices[v].v=DirectX::PackedVector::XMConvertHalfToFloat(uv[1]); }
                        }
                        return true;
                    });
                    if (result==Poll::Failed) return reject(colorResult==reticle_vertex_color::Result::Varying ?
                        "varying-reticle-vertex-colour" : "vertex-readback-failed",
                        colorResult==reticle_vertex_color::Result::Uniform);
                    if (result==Poll::Pending) return false;
                    copy.vertexReady=true;copy.vertices.reset();
                }
                if (!copy.indexReady) {
                    const auto result=copy.indices.inspect(context,[&](const std::byte* bytes) { std::memcpy(copy.triangles.data(),bytes,copy.triangles.size()*2);return true; });
                    if (result==Poll::Failed) return reject("index-readback-failed",true);
                    if (result==Poll::Pending) return false;
                    copy.indexReady=true;copy.indices.reset();
                }
            }
            cache.buffersReady=true;
            cache.identities=optic.identities;
            for (std::size_t i=0;i<optic.count;++i) {
                auto& copy=cache.copies[i];
                for (std::size_t v=0;v<copy.localVertices.size();++v) {
                    copy.decoded[v]=copy.localVertices[v];
                    const auto& p=copy.localVertices[v].position;
                    copy.decoded[v].position=point(transformPoint(optic.identities[i].local,{p.x,p.y,p.z}));
                }
            }
            std::array<qualification::Mesh,qualification::maximumMeshes> meshes{};
            for (std::size_t i=0;i<optic.count;++i) {
                const auto& id=cache.identities[i];
                const bool lens=id.role==qualification::Role::Lens && (id.alphaFlags&0x201);
                meshes[i]={cache.copies[i].decoded,cache.copies[i].triangles,(id.flags&(1ull<<36))!=0,lens,(id.alphaFlags&0x201)==0};
            }
            const auto& rotation=optic.parent->world.rotate.entry;
            const auto& direction=sample.boreDirection;
            const Vec3 localForward{rotation[0][0]*direction.x+rotation[0][1]*direction.y+rotation[0][2]*direction.z,
                rotation[1][0]*direction.x+rotation[1][1]*direction.y+rotation[1][2]*direction.z,
                rotation[2][0]*direction.x+rotation[2][1]*direction.y+rotation[2][2]*direction.z};
            const auto result=qualification::qualify({meshes.data(),optic.count},cache.frame,localForward);
            if (result!=qualification::Result::Ready) return reject(qualification::name(result));
            cache.status=QualificationCache::Status::Ready;
            if (cache.copies[0].hasColor && !cache.lastQualificationReport) {
                const auto& color=cache.copies[0].vertexTint;
                logger::info("Reticle uniform vertex color generation={} rgba=({:.3f},{:.3f},{:.3f},{:.3f}).",
                    sample.generation,color[0],color[1],color[2],color[3]);
            }
            if (!cache.lastQualificationReport || now-cache.lastQualificationReport>=5000) {
                logger::info("Generic reticle qualification generation={} result=ready meshes={} reticle='{}' aperture='{}' apertureSource={}.",
                    sample.generation,optic.count,optic.shapes[0]->name.c_str(),optic.shapes[cache.frame.lensMesh]->name.c_str(),
                    cache.frame.lensMesh==0 ? "reticle-surface" : "glass");
                cache.lastQualificationReport=now;
            }
            return true;
        }

        bool materialTint(RE::BSGeometry* reticle, Constants& constants) noexcept
        {
            std::uintptr_t material{},effectData{};std::array<float,4> uv{};
            float emission{},propertyAlpha{};
            const auto property=reinterpret_cast<std::uintptr_t>(reticle->GetRuntimeData().properties[1].get());
            auto& tint=constants.tint;
            if (!effectMaterial(reticle,material) || !read(property+0x28,propertyAlpha) || !std::isfinite(propertyAlpha) ||
                !read(property+0x50,effectData) || effectData || !read(material+0x0C,uv) || !read(material+0x38,tint) ||
                !read(material+0x74,emission) || !std::isfinite(emission) || emission<0 || emission>64 ||
                !std::isfinite(tint.w) || tint.w<0 || tint.w>1) return false;
            for (float v:uv) if (!std::isfinite(v)) return false;
            if (std::abs(uv[2])<1e-6f || std::abs(uv[3])<1e-6f) return false;
            constants.uvTransform={uv[0],uv[1],uv[2],uv[3]};
            tint.w*=std::clamp(propertyAlpha,0.0f,1.0f);
            for (auto* component:{&tint.x,&tint.y,&tint.z}) {
                if (!std::isfinite(*component) || *component<0 || *component*emission>64) return false;
                *component=std::pow(*component*emission,2.2f);
            }
            const auto alphaProperty=reinterpret_cast<std::uintptr_t>(reticle->GetRuntimeData().properties[0].get());
            std::uint16_t flags{};std::uint8_t reference{};
            if (alphaProperty) {
                if (!read(alphaProperty+0x28,flags) || !read(alphaProperty+0x2A,reference)) return false;
                // Native immediate and cached effect setup use this same cutoff.
                if (flags&0x200) constants.depthRange.z=float(reference)/255.0f+0.0039215292781591415f+(reference==4 ? 1.0f/255.0f : 0);
            }
            return true;
        }

        bool fillConstants(const Optic& optic,
            const Sample& sample, Constants& constants) noexcept
        {
            auto* glass=optic.shapes[state().qualifications[sample.reticleIndex].frame.lensMesh];
            const auto& world = glass->world;
            const auto& parent=optic.parent->world;
            if (!fo4vr_scene::finiteTransform(world) || world.scale <= 0 ||
                !fo4vr_scene::finiteTransform(parent) || parent.scale<=0) return false;
            std::uintptr_t root{}, records{};
            if (!read(state().stereoSlot, root) || !plausible(root) ||
                !read(root + 0x25D0, records) || !plausible(records) ||
                !read(root + 0x2590, constants.originAdjust) ||
                !read(records + 0xD0, constants.viewProjection[0]) ||
                !read(records + 0x210 + 0xD0, constants.viewProjection[1])) return false;
            auto& matrix = constants.localToWorld;
            for (std::size_t i = 0; i < 3; ++i) for (std::size_t j = 0; j < 3; ++j)
                matrix.m[i][j] = world.rotate.entry[i][j] * world.scale;
            matrix._41 = world.translate.x; matrix._42 = world.translate.y; matrix._43 = world.translate.z; matrix._44 = 1;
            const auto& frame=state().qualifications[sample.reticleIndex].frame;
            auto& uv=constants.uvTransform;
            uv={uv.x+frame.uvBounds[0]*uv.z,uv.y+frame.uvBounds[1]*uv.w,uv.z*frame.uvBounds[2],uv.w*frame.uvBounds[3]};
            const auto direction=[&](Vec3 p) { return Vec3{
                p.x*parent.rotate.entry[0][0]+p.y*parent.rotate.entry[1][0]+p.z*parent.rotate.entry[2][0],
                p.x*parent.rotate.entry[0][1]+p.y*parent.rotate.entry[1][1]+p.z*parent.rotate.entry[2][1],
                p.x*parent.rotate.entry[0][2]+p.y*parent.rotate.entry[1][2]+p.z*parent.rotate.entry[2][2]}; };
            const auto forward=direction(frame.forward), right=direction(frame.right);
            const auto lensCenter=point(transformPoint(parent,{frame.lensCenter.x,frame.lensCenter.y,frame.lensCenter.z}));
            const auto reticleCenter=point(transformPoint(parent,{frame.reticleCenter.x,frame.reticleCenter.y,frame.reticleCenter.z}));
            constants.depthPlane = vector4(forward, forward.x * reticleCenter.x + forward.y * reticleCenter.y + forward.z * reticleCenter.z);
            for (std::size_t e = 0; e < 2; ++e) {
                Vec3 eye{};
                if(!reticle_stereo::recoverEye(constants.viewProjection[e],constants.originAdjust[e],eye))return false;
                reticle_policy::EyeAim aim{};
                const bool visible = reticle_policy::buildEyeAim(eye, lensCenter, forward, right, sample.target, aim);
                constants.eye[e] = vector4(eye, visible ? 1.0f : 0.0f);
                constants.aimForward[e] = vector4(aim.forward, 0.016f);
                constants.aimRight[e] = vector4(aim.right, frame.aspect);
                constants.aimUp[e] = vector4(aim.up);
            }
            const auto now=GetTickCount64();
            if(sample.stereoDiagnostics && now-state().lastStereoDiagnostic>=2000) {
                state().lastStereoDiagnostic=now;
                const auto& a=constants.eye[0];const auto& b=constants.eye[1];
                const float separation=std::sqrt((a.x-b.x)*(a.x-b.x)+(a.y-b.y)*(a.y-b.y)+(a.z-b.z)*(a.z-b.z));
                logger::info("Stereo aim generation={} targetHit={} target=({:.4f},{:.4f},{:.4f}) lens=({:.4f},{:.4f},{:.4f}) eyeSeparation={:.5f}",
                    sample.generation,sample.target.hit,sample.target.pointOrDirection.x,sample.target.pointOrDirection.y,sample.target.pointOrDirection.z,
                    lensCenter.x,lensCenter.y,lensCenter.z,separation);
                for(std::size_t e=0;e<2;++e) {
                    const auto& eye=constants.eye[e];const auto& origin=constants.originAdjust[e];const auto& aim=constants.aimForward[e];
                    XMFLOAT4 clip{};
                    const auto t=sample.target.pointOrDirection;
                    const auto target=sample.target.hit ? XMVectorSet(t.x-origin.x,t.y-origin.y,t.z-origin.z,1) :
                        XMVectorSet(eye.x-origin.x+t.x*1000,eye.y-origin.y+t.y*1000,eye.z-origin.z+t.z*1000,1);
                    XMStoreFloat4(&clip,XMVector4Transform(target,XMLoadFloat4x4(&constants.viewProjection[e])));
                    logger::info("Stereo eye={} valid={} eye=({:.4f},{:.4f},{:.4f}) originAdjust=({:.4f},{:.4f},{:.4f}) aim=({:.6f},{:.6f},{:.6f}) targetClip=({:.5f},{:.5f},{:.5f},{:.5f})",
                        e,eye.w,eye.x,eye.y,eye.z,origin.x,origin.y,origin.z,aim.x,aim.y,aim.z,clip.x,clip.y,clip.z,clip.w);
                }
            }
            return true;
        }

        bool createResources(ID3D11Device* device)
        {
            auto& s = state();
            if (s.gpu.device.Get() == device && s.gpu.vertex) return true;
            Resources resources;
            resources.device = device;
            auto* vs = s.vertexCode.Get();
            auto* ps = s.pixelCode.Get();
            if (!vs || !ps || FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, resources.vertex.GetAddressOf())) ||
                FAILED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, resources.pixel.GetAddressOf()))) return false;
            if (FAILED(device->CreateComputeShader(s.visibilityCode->GetBufferPointer(),
                    s.visibilityCode->GetBufferSize(), nullptr, resources.visibility.GetAddressOf()))) return false;
            D3D11_BLEND_DESC blend{};
            auto& target = blend.RenderTarget[0];
            target.BlendEnable = TRUE;
            target.SrcBlend = D3D11_BLEND_SRC_ALPHA;
            target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
            target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            target.SrcBlendAlpha = D3D11_BLEND_ZERO;
            target.DestBlendAlpha = D3D11_BLEND_ONE;
            target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            if (FAILED(device->CreateBlendState(&blend, resources.assistedBlend.GetAddressOf()))) return false;
            D3D11_INPUT_ELEMENT_DESC position{ "POSITION", 0, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
            if (FAILED(device->CreateInputLayout(&position, 1, vs->GetBufferPointer(), vs->GetBufferSize(), resources.halfLayout.GetAddressOf()))) return false;
            position.Format = DXGI_FORMAT_R32G32B32_FLOAT;
            if (FAILED(device->CreateInputLayout(&position, 1, vs->GetBufferPointer(), vs->GetBufferSize(), resources.fullLayout.GetAddressOf()))) return false;
            D3D11_BUFFER_DESC buffer{};
            buffer.ByteWidth = sizeof(Constants); buffer.Usage = D3D11_USAGE_DYNAMIC;
            buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER; buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device->CreateBuffer(&buffer, nullptr, resources.constants.GetAddressOf()))) return false;
            D3D11_SAMPLER_DESC sampler{};
            sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
            sampler.MaxLOD = D3D11_FLOAT32_MAX; sampler.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
            if (FAILED(device->CreateSamplerState(&sampler, resources.sampler.GetAddressOf()))) return false;
            s.qualifications={};
            s.gpu = std::move(resources);
            return true;
        }

        struct SavedPipeline
        {
            ID3D11DeviceContext* context;
            ComPtr<ID3D11VertexShader> vs;
            ComPtr<ID3D11PixelShader> ps;
            ComPtr<ID3D11GeometryShader> gs;
            ComPtr<ID3D11HullShader> hs;
            ComPtr<ID3D11DomainShader> ds;
            ComPtr<ID3D11InputLayout> layout;
            ComPtr<ID3D11Buffer> vb, ib, vsBuffer, psBuffer;
            ComPtr<ID3D11SamplerState> sampler;
            ComPtr<ID3D11BlendState> blend;
            ComPtr<ID3D11DepthStencilState> depth;
            ComPtr<ID3D11RasterizerState> rasterizer;
            UINT stride{}, offset{}, indexOffset{}, mask{}, stencil{};
            DXGI_FORMAT indexFormat{};
            D3D11_PRIMITIVE_TOPOLOGY topology{};
            float blendFactor[4]{};

            explicit SavedPipeline(ID3D11DeviceContext* value) : context(value)
            {
                context->VSGetShader(vs.GetAddressOf(), nullptr, nullptr);
                context->PSGetShader(ps.GetAddressOf(), nullptr, nullptr);
                context->GSGetShader(gs.GetAddressOf(), nullptr, nullptr);
                context->HSGetShader(hs.GetAddressOf(), nullptr, nullptr);
                context->DSGetShader(ds.GetAddressOf(), nullptr, nullptr);
                context->IAGetInputLayout(layout.GetAddressOf());
                context->IAGetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
                context->IAGetIndexBuffer(ib.GetAddressOf(), &indexFormat, &indexOffset);
                context->IAGetPrimitiveTopology(&topology);
                context->VSGetConstantBuffers(0, 1, vsBuffer.GetAddressOf());
                context->PSGetConstantBuffers(0, 1, psBuffer.GetAddressOf());
                context->PSGetSamplers(0, 1, sampler.GetAddressOf());
                context->OMGetBlendState(blend.GetAddressOf(), blendFactor, &mask);
                context->OMGetDepthStencilState(depth.GetAddressOf(), &stencil);
                context->RSGetState(rasterizer.GetAddressOf());
            }

            ~SavedPipeline()
            {
                context->VSSetShader(vs.Get(), nullptr, 0); context->PSSetShader(ps.Get(), nullptr, 0);
                context->GSSetShader(gs.Get(), nullptr, 0); context->HSSetShader(hs.Get(), nullptr, 0); context->DSSetShader(ds.Get(), nullptr, 0);
                context->IASetInputLayout(layout.Get());
                context->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
                context->IASetIndexBuffer(ib.Get(), indexFormat, indexOffset);
                context->IASetPrimitiveTopology(topology);
                context->VSSetConstantBuffers(0, 1, vsBuffer.GetAddressOf());
                context->PSSetConstantBuffers(0, 1, psBuffer.GetAddressOf());
                context->PSSetSamplers(0, 1, sampler.GetAddressOf());
                context->OMSetBlendState(blend.Get(), blendFactor, mask);
                context->OMSetDepthStencilState(depth.Get(), stencil);
                context->RSSetState(rasterizer.Get());
            }
        };

        bool drawCorrected(RE::BSGeometry* reticle, const Optic& optic, const Sample& sample)
        {
            auto& s = state();
            s.stage.store(Stage::NativeContext, std::memory_order_relaxed);
            ID3D11DeviceContext* context{};
            std::array<std::uint8_t, 5> mode{};
            if (!read(s.contextSlot, context) || !plausible(reinterpret_cast<std::uintptr_t>(context)) ||
                !read(s.renderer, mode) || !mode[1] || !mode[2] || mode[4] ||
                context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
            const DWORD thread = GetCurrentThreadId();
            DWORD unclaimed = 0;
            if (!s.renderThread.compare_exchange_strong(unclaimed, thread, std::memory_order_acq_rel) && unclaimed != thread) return false;
            struct ActivityEnd { ~ActivityEnd() { crash_capture::renderActivity(crash_capture::RenderActivity::Idle); } } activityEnd;
            crash_capture::renderActivity(crash_capture::RenderActivity::Qualification, reinterpret_cast<std::uintptr_t>(reticle));
            s.stage.store(Stage::Resources,std::memory_order_relaxed);
            ComPtr<ID3D11Device> device;context->GetDevice(device.GetAddressOf());
            if (!device || !createResources(device.Get()) || !qualifyOptic(device.Get(),context,optic,sample)) return false;
            crash_capture::renderActivity(crash_capture::RenderActivity::Drawing, reinterpret_cast<std::uintptr_t>(reticle));
            auto* glass=optic.shapes[s.qualifications[sample.reticleIndex].frame.lensMesh];
            auto& geometry=glass->GetRuntimeData();Constants constants;
            if (!materialTint(reticle,constants) || !fillConstants(optic,sample,constants)) {
                s.stage.store(Stage::Unsupported,std::memory_order_relaxed);
                if (s.rejectedMaterialGeneration[sample.reticleIndex]!=sample.generation) {
                    s.rejectedMaterialGeneration[sample.reticleIndex]=sample.generation;
                    logger::info("Generic reticle qualification generation={} result=unsupported-material-values reticle='{}' (native draw retained).",sample.generation,materialName(reticle));
                }
                return false;
            }
            const auto& vertexTint=s.qualifications[sample.reticleIndex].copies[0].vertexTint;
            constants.tint.x*=vertexTint[0]; constants.tint.y*=vertexTint[1];
            constants.tint.z*=vertexTint[2]; constants.tint.w*=vertexTint[3];

            // Commit the engine's staged material/viewport/depth state without
            // emitting geometry. The verified native helper accepts zero tris.
            // Bind the ORIGINAL reticle first so its cached vertex descriptor
            // and t0 texture agree with the engine's SetupGeometry call.
            if (!reticle->GetRuntimeData().rendererData) return false;
            s.bindShape(reinterpret_cast<void*>(s.renderer), reticle->GetRuntimeData().rendererData, 0, 0);
            s.bindShape(reinterpret_cast<void*>(s.renderer), geometry.rendererData, 0, 0);
            // Capture AFTER the native glass bind: restore actual D3D state to
            // the same state the engine's cache now records for that bind.
            SavedPipeline saved(context);
            s.stage.store(Stage::Depth, std::memory_order_relaxed);
            UINT viewportCount = 1;
            D3D11_VIEWPORT viewport{};
            context->RSGetViewports(&viewportCount, &viewport);
            if (viewportCount != 1 || !std::isfinite(viewport.MinDepth) ||
                !std::isfinite(viewport.MaxDepth) || viewport.MaxDepth <= viewport.MinDepth) return false;
            constants.depthRange.x=viewport.MinDepth;constants.depthRange.y=viewport.MaxDepth-viewport.MinDepth;
            ComPtr<ID3D11DepthStencilView> depthView;
            context->OMGetRenderTargets(0, nullptr, depthView.GetAddressOf());
            D3D11_DEPTH_STENCIL_DESC depth{};
            if (!depthView || !saved.depth) return false;
            saved.depth->GetDesc(&depth);
            if (!depth.DepthEnable || (depth.DepthFunc != D3D11_COMPARISON_LESS && depth.DepthFunc != D3D11_COMPARISON_LESS_EQUAL)) return false;
            depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
            depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
            if (!s.gpu.depth || std::memcmp(&depth, &s.gpu.depthDescription, sizeof(depth)) != 0) {
                ComPtr<ID3D11DepthStencilState> newDepth;
                if (FAILED(device->CreateDepthStencilState(&depth, newDepth.GetAddressOf()))) return false;
                s.gpu.depth = std::move(newDepth); s.gpu.depthDescription = depth;
            }
            D3D11_RASTERIZER_DESC raster{};
            if (saved.rasterizer) saved.rasterizer->GetDesc(&raster);
            else {raster.FillMode=D3D11_FILL_SOLID;raster.DepthClipEnable=TRUE;}
            raster.CullMode=(s.qualifications[sample.reticleIndex].identities[s.qualifications[sample.reticleIndex].frame.lensMesh].flags&(1ull<<36)) ? D3D11_CULL_NONE : D3D11_CULL_BACK;
            const auto rasterIndex=raster.CullMode==D3D11_CULL_NONE ? 1u : 0u;
            auto& rasterState=s.gpu.rasterizers[rasterIndex];
            if (!rasterState || std::memcmp(&raster,&s.gpu.rasterizerDescriptions[rasterIndex],sizeof(raster))) {
                ComPtr<ID3D11RasterizerState> replacement;
                if (FAILED(device->CreateRasterizerState(&raster,replacement.GetAddressOf()))) return false;
                rasterState=std::move(replacement);s.gpu.rasterizerDescriptions[rasterIndex]=raster;
            }
            s.stage.store(Stage::Texture, std::memory_order_relaxed);
            ComPtr<ID3D11ShaderResourceView> texture;
            context->PSGetShaderResources(0, 1, texture.GetAddressOf());
            if (!texture && !sample.visibilityAssist) return false;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(s.gpu.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
            std::memcpy(mapped.pData, &constants, sizeof(constants));
            context->Unmap(s.gpu.constants.Get(), 0);
            if (sample.visibilityAssist) {
                auto& cache = s.qualifications[sample.reticleIndex];
                const ReticleVisibilityProbe::Key key{
                    constants.uvTransform.x,constants.uvTransform.y,constants.uvTransform.z,constants.uvTransform.w,
                    constants.tint.x,constants.tint.y,constants.tint.z };
                const auto result = cache.visibility.update(device.Get(), context, texture.Get(),
                    s.gpu.visibility.Get(), s.gpu.constants.Get(), s.gpu.sampler.Get(), key);
                using Result = ReticleVisibilityProbe::Result;
                constants.visibility = { sample.brightness,
                    result == Result::Dot ? 2.0f : result == Result::Illuminate ? 1.0f : 0.0f,
                    1.0f / (std::max)(cache.visibility.peakAlpha(), 0.01f), 0 };
                const auto reportTime = GetTickCount64();
                if (result != Result::Pending && result != cache.reportedVisibility &&
                    (!cache.lastVisibilityReport || reportTime-cache.lastVisibilityReport >= 5000)) {
                    const char* visibilityMode = result == Result::Dot ? "generated-dot" :
                        result == Result::Illuminate ? "illuminated-artwork" :
                        result == Result::Original ? "original-artwork" : "analysis-unavailable";
                    logger::info("Reticle visibility generation={} reticle='{}' material='{}' mode={} peakAlpha={:.3f}.",
                        sample.generation, reticle->name.c_str(), materialName(reticle), visibilityMode, cache.visibility.peakAlpha());
                    cache.reportedVisibility = result;
                    cache.lastVisibilityReport = reportTime;
                }
                if (FAILED(context->Map(s.gpu.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
                std::memcpy(mapped.pData, &constants, sizeof(constants));
                context->Unmap(s.gpu.constants.Get(), 0);
            }

            // The glass has the same verified static vertex representation. A
            // zero-count native bind supplies its exact streamed buffers; our
            // own shaders/layout then draw its true aperture with two instances.
            context->IASetInputLayout(geometry.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_FULLPREC) ? s.gpu.fullLayout.Get() : s.gpu.halfLayout.Get());
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context->VSSetShader(s.gpu.vertex.Get(), nullptr, 0); context->PSSetShader(s.gpu.pixel.Get(), nullptr, 0);
            context->GSSetShader(nullptr, nullptr, 0); context->HSSetShader(nullptr, nullptr, 0); context->DSSetShader(nullptr, nullptr, 0);
            context->VSSetConstantBuffers(0, 1, s.gpu.constants.GetAddressOf());
            context->PSSetConstantBuffers(0, 1, s.gpu.constants.GetAddressOf());
            context->PSSetSamplers(0, 1, s.gpu.sampler.GetAddressOf());
            // Original artwork keeps native blending. Assisted symbols use a
            // defined alpha blend; SavedPipeline restores it after this draw.
            if (constants.visibility.y > 0)
                context->OMSetBlendState(s.gpu.assistedBlend.Get(), nullptr, saved.mask);
            context->OMSetDepthStencilState(s.gpu.depth.Get(), saved.stencil);
            context->RSSetState(rasterState.Get());
            if (sample.epoch != s.epoch.load(std::memory_order_acquire)) {
                s.stage.store(Stage::SampleInvalidated, std::memory_order_relaxed);
                return false;
            }
            context->DrawIndexedInstanced(glass->GetTriShapeRuntimeData().numTriangles * 3, 2, 0, 0, 0);
            s.draws.fetch_add(1, std::memory_order_relaxed);
            s.stage.store(Stage::Drawn, std::memory_order_relaxed);
            return true;
        }

        void batchHook(void* batch, std::uint8_t alphaState, void* context) noexcept
        {
            auto& s = state();
            if (render_pass_trace::watching()) {
                // The same worker-completion barrier the native entry waits on.
                const auto* traced = static_cast<PacketBatchPrefix*>(batch);
                s.waitForPackets(traced->job);
                RenderPassPrefix** passes{};
                if (traced->groupEnds && traced->groupCount && traced->groupCount <= reticle_batch::maximumPackets &&
                    read(reinterpret_cast<std::uintptr_t>(traced->job) + 0x3D0, passes) && passes)
                    render_pass_trace::checkReplay(reinterpret_cast<void* const*>(passes), traced->groupEnds[traced->groupCount - 1]);
            }
            Sample sample;
            {
                std::unique_lock lock(s.sampleMutex, std::try_to_lock);
                if (lock.owns_lock()) sample = s.sample;
                else if (!WeaponEmitterScene::filtering()) {s.originalBatches(batch,alphaState,context);return;}
            }
            const bool reticlesCurrent=std::any_of(sample.candidates.begin(),sample.candidates.end(),[](auto value){return value!=0;}) &&
                sample.epoch == s.epoch.load(std::memory_order_acquire) &&
                GetTickCount64()-sample.milliseconds<=100;
            if (!reticlesCurrent) sample.candidates={};
            if (!reticlesCurrent && !WeaponEmitterScene::filtering()) {
                s.originalBatches(batch, alphaState, context);
                return;
            }

            const auto* nativeBatch = static_cast<PacketBatchPrefix*>(batch);
            // This is the same engine worker-completion barrier as the native
            // entry. Borrow arrays only after it returns; retain no pointers.
            s.waitForPackets(nativeBatch->job);
            RenderPassPrefix** passes{};
            if (!nativeBatch->packets || !nativeBatch->groupEnds ||
                nativeBatch->groupCount > reticle_batch::maximumPackets ||
                !read(reinterpret_cast<std::uintptr_t>(nativeBatch->job) + 0x3D0, passes) || !passes) {
                s.originalBatches(batch, alphaState, context);
                return;
            }
            const auto matches = [&](std::uint32_t i) {
                const auto* pass = passes[i];
                if (!pass) return false;
                if (WeaponEmitterScene::suppressDraw(static_cast<RE::BSGeometry*>(pass->geometry))) return true;
                if (std::find(sample.candidates.begin(),sample.candidates.end(),reinterpret_cast<std::uintptr_t>(pass->geometry))==sample.candidates.end()) return false;
                std::uintptr_t shaderVtable{};
                return read(reinterpret_cast<std::uintptr_t>(pass->shader), shaderVtable) && shaderVtable == s.effectShaderVtable;
            };
            const auto emit = [&](std::uint32_t begin, std::uint32_t end, bool immediate) {
                if (!immediate && nativeBatch->packets[begin]) {
                    // Native cached submission binds its shader set and clears
                    // the context's immediate technique/material cache itself.
                    s.runPackets(nativeBatch->packets + begin, end - begin, context);
                } else {
                    if (immediate) s.packetReroutes.fetch_add(1, std::memory_order_relaxed);
                    for (auto i = begin; i < end; ++i) {
                        if (passes[i] && WeaponEmitterScene::suppressDraw(static_cast<RE::BSGeometry*>(passes[i]->geometry))) continue;
                        if (!immediate) { (void)s.runPass(passes[i], alphaState, context); continue; }
                        const auto result = reticle_pass::submit(*passes[i],
                            [&](RenderPassPrefix* original) { return s.runPass(original, alphaState, context) != 0; },
                            [&](RenderPassPrefix* replacement) {
                                CorrectionOnlyPass correction(replacement);
                                (void)s.runPass(replacement, alphaState, context);
                                return correction.drawn;
                            },
                            [&] {
                                s.restorePass(context);
                                if (nativeBatch->packets[i]) s.runPackets(nativeBatch->packets+i, 1, context);
                            });
                        if (result == reticle_pass::Result::Corrected)
                            s.techniqueRecoveries.fetch_add(1, std::memory_order_relaxed);
                        if (result != reticle_pass::Result::Native) {
                            const auto candidate = std::find(sample.candidates.begin(), sample.candidates.end(),
                                reinterpret_cast<std::uintptr_t>(passes[i]->geometry));
                            const auto index = std::size_t(candidate-sample.candidates.begin());
                            const auto generation = index < kMaximumReticles ? sample.aims[index].generation : 0;
                            if (index < kMaximumReticles && s.rejectedTechniqueGeneration[index].exchange(
                                    generation,std::memory_order_relaxed) != generation) {
                                auto* geometry = static_cast<RE::BSGeometry*>(passes[i]->geometry);
                                logger::info("Reticle native technique rejected generation={} technique=0x{:X} recoveryTechnique=0x{:X} reticle='{}' material='{}'. Correction-only setup attempted; pending/unsupported correction retains the original packet.",
                                    generation, passes[i]->technique, reticle_pass::texturedTechnique,
                                    nodeName(geometry), materialName(geometry));
                            }
                        }
                    }
                    s.restorePass(context);
                }
            };
            if (!reticle_batch::route({ nativeBatch->groupEnds, nativeBatch->groupCount },
                nativeBatch->packetCount, matches, emit)) s.originalBatches(batch, alphaState, context);
        }

        void reportNativeMarkerStereo(RE::BSGeometry* geometry) noexcept
        {
            auto& s=state();
            if(!s.stereoDiagnostics.load(std::memory_order_relaxed) || nodeName(geometry)!="ROCK_LaserSurfaceSpot")return;
            const auto now=GetTickCount64();auto previous=s.lastNativeStereoDiagnostic.load(std::memory_order_relaxed);
            if(now-previous<2000 || !s.lastNativeStereoDiagnostic.compare_exchange_strong(previous,now))return;
            std::uintptr_t root{},records{};std::array<XMFLOAT4,2> origins{};
            if(!read(s.stereoSlot,root) || !plausible(root) || !read(root+0x25D0,records) || !plausible(records) || !read(root+0x2590,origins))return;
            const auto point=geometry->world.translate;
            for(std::size_t e=0;e<2;++e) {
                XMFLOAT4X4 matrix;Vec3 eye{};
                if(!read(records+e*0x210+0xD0,matrix) || !reticle_stereo::recoverEye(matrix,origins[e],eye))continue;
                XMFLOAT4 clip{};
                XMStoreFloat4(&clip,XMVector4Transform(XMVectorSet(point.x-origins[e].x,point.y-origins[e].y,point.z-origins[e].z,1),XMLoadFloat4x4(&matrix)));
                logger::info("Native laser eye={} eyeWorld=({:.4f},{:.4f},{:.4f}) markerWorld=({:.4f},{:.4f},{:.4f}) clip=({:.5f},{:.5f},{:.5f},{:.5f})",
                    e,eye.x,eye.y,eye.z,point.x,point.y,point.z,clip.x,clip.y,clip.z,clip.w);
            }
        }

        void drawHook(void* pass, void* context) noexcept
        {
            auto& s = state();
            // One atomic per participating thread, rather than an atomic for
            // every opaque mesh. Other counters apply only to the selected reticle.
            static thread_local bool entered = false;
            if (!entered) {
                s.hookThreads.fetch_add(1, std::memory_order_relaxed);
                entered = true;
            }
            if (s.renderThread.load(std::memory_order_relaxed)==GetCurrentThreadId() &&
                s.resetQualification.exchange(false,std::memory_order_acq_rel)) {
                crash_capture::renderActivity(crash_capture::RenderActivity::QualificationReset);
                s.qualifications={};
                crash_capture::renderActivity(crash_capture::RenderActivity::Idle);
            }
            bool replaced = false;
            try {
                const auto* nativePass = static_cast<RenderPassPrefix*>(pass);
                auto* geometry = static_cast<RE::BSGeometry*>(nativePass->geometry);
                if(geometry)reportNativeMarkerStereo(geometry);
                if (WeaponEmitterScene::suppressDraw(geometry)) return;
                if (geometry && std::any_of(s.renderWitness.begin(),s.renderWitness.end(),[&](const auto& witness){return witness.load(std::memory_order_relaxed)==reinterpret_cast<std::uintptr_t>(geometry);})) {
                    s.reticlePasses.fetch_add(1, std::memory_order_relaxed);
                    Sample sample;
                    bool copied = false;
                    {
                        std::unique_lock lock(s.sampleMutex, std::try_to_lock);
                        copied = lock.owns_lock();
                        if (copied) {
                            sample=s.sample;
                            const auto match=std::find(sample.candidates.begin(),sample.candidates.end(),reinterpret_cast<std::uintptr_t>(geometry));
                            if (match==sample.candidates.end()) copied=false;
                            else {
                                sample.reticleWitness=*match;sample.reticleIndex=std::size_t(match-sample.candidates.begin());
                                const auto& aim=sample.aims[sample.reticleIndex];
                                sample.generation=aim.generation;sample.target=aim.target;sample.boreDirection=aim.boreDirection;
                            }
                        }
                    }
                    if (!copied) {
                        s.stage.store(Stage::SampleBusy, std::memory_order_relaxed);
                    } else if (!sample.generation) {
                        s.stage.store(Stage::NoSample, std::memory_order_relaxed);
                    } else if (sample.epoch != s.epoch.load(std::memory_order_acquire)) {
                        s.stage.store(Stage::SampleInvalidated, std::memory_order_relaxed);
                    } else if (GetTickCount64() - sample.milliseconds > 100) {
                        s.stage.store(Stage::SampleStale, std::memory_order_relaxed);
                    } else if (inCurrentSkeleton(geometry, sample)) {
                        std::uintptr_t shaderVtable{};
                        if (!read(reinterpret_cast<std::uintptr_t>(nativePass->shader), shaderVtable) ||
                            shaderVtable != s.effectShaderVtable) {
                            s.rejectedShaderVtable.store(shaderVtable, std::memory_order_relaxed);
                            s.stage.store(Stage::OtherShader, std::memory_order_relaxed);
                        } else {
                            s.effectPasses.fetch_add(1, std::memory_order_relaxed);
                            Optic optic;
                            if (const auto* rejection=collectOptic(geometry, optic); !rejection) {
                                replaced = drawCorrected(geometry, optic, sample);
                            } else {
                                s.stage.store(Stage::OpticChanged, std::memory_order_relaxed);
                                if (s.rejectedOpticGeneration[sample.reticleIndex].exchange(sample.generation,std::memory_order_relaxed)!=sample.generation)
                                    reportOpticStructure(geometry,optic,sample,rejection);
                            }
                        }
                    }
                }
            } catch (...) {
                s.stage.store(Stage::Exception, std::memory_order_relaxed);
            }
            // No native visibility/material writes: failure immediately keeps
            // the original draw, and relinquishing the feature needs no restore.
            if (currentCorrectionOnly && currentCorrectionOnly->pass == pass)
                currentCorrectionOnly->drawn = replaced;
            else if (!replaced) s.original(pass, context);
        }
    }

    void ReticleRenderer::setStereoDiagnostics(bool enabled) noexcept {
        state().stereoDiagnostics.store(enabled,std::memory_order_relaxed);
    }
    RE::NiNode* ReticleRenderer::firstPersonRoot() noexcept {
        auto& s=state();auto* player=RE::PlayerCharacter::GetSingleton();
        return s.installed && s.firstPerson && player ? s.firstPerson(player,true) : nullptr;
    }
    bool ReticleRenderer::isEffectShape(RE::BSGeometry* shape) noexcept {
        std::uintptr_t material{};return shape && state().installed && effectMaterial(shape,material);
    }

    bool ReticleRenderer::start() noexcept
    {
        auto& s = state();
        if (s.attempted) return s.installed;
        s.attempted = true;
        try {
            ComPtr<ID3DBlob> errors;
            const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& output) {
                errors.Reset();
                const auto hr = D3DCompile(reticle_shaders::source, sizeof(reticle_shaders::source) - 1,
                    "ROCK_Emitters_Reticle", nullptr, nullptr, entry, profile,
                    D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                    output.GetAddressOf(), errors.GetAddressOf());
                if (FAILED(hr)) logger::error("Reticle shader {} failed: {}", entry,
                    errors ? static_cast<const char*>(errors->GetBufferPointer()) : "no compiler diagnostic");
                return SUCCEEDED(hr);
            };
            if (!compile("VSMain", "vs_5_0", s.vertexCode) || !compile("PSMain", "ps_5_0", s.pixelCode) ||
                !compile("CSVisibility", "cs_5_0", s.visibilityCode)) {
                s.stage.store(Stage::ShaderCompile); return false;
            }
            const auto base = REL::Module::get().base();
            bool valid = true;
            const auto checkSignature = [&](std::uintptr_t rva, std::span<const std::uint8_t> expected) {
                std::array<std::uint8_t, 32> actual{};
                const bool readable = expected.size() <= actual.size() && readBytes(base + rva, actual.data(), expected.size());
                const bool matches = readable && std::equal(expected.begin(), expected.end(), actual.begin());
                if (!matches) {
                    valid = false;
                    logger::error("Reticle native check failed at Fallout4VR.exe+0x{:X}: expected=[{}] actual=[{}].",
                        rva, signatureText(expected), readable ? signatureText({ actual.data(), expected.size() }) : "unreadable");
                }
            };
            const auto checkBytes = [&](std::uintptr_t rva, std::initializer_list<std::uint8_t> expected) {
                checkSignature(rva, { expected.begin(), expected.size() });
            };
            const auto resolveRip = [&](std::uintptr_t rva, const std::array<std::uint8_t, 3>& prefix) {
                checkSignature(rva, prefix);
                const auto resolved = ripAddress(base + rva, prefix);
                if (!resolved) valid = false;
                return resolved;
            };
            s.contextSlot = resolveRip(0x1D8E859, { 0x48, 0x8B, 0x15 });
            s.stereoSlot = resolveRip(0x1D8E7DA, { 0x48, 0x8B, 0x1D });
            s.renderer = resolveRip(0x2890DA6, { 0x48, 0x8D, 0x0D });
            s.effectMaterialVtable = resolveRip(0x289447E, { 0x48, 0x8D, 0x05 });
            s.effectShaderVtable = resolveRip(0x28CE595, { 0x48, 0x8D, 0x05 });
            const auto materialWitness = resolveRip(0x28945DF, { 0x48, 0x8D, 0x05 });
            const auto shaderWitness = resolveRip(0x28D6BDA, { 0x48, 0x8D, 0x05 });
            if (s.effectMaterialVtable != materialWitness || s.effectShaderVtable != shaderWitness) {
                valid = false;
                logger::error("Reticle vtable witnesses disagree: material=0x{:X}/0x{:X}, shader=0x{:X}/0x{:X}.",
                    s.effectMaterialVtable, materialWitness, s.effectShaderVtable, shaderWitness);
            }
            // These two entries are overwritten by us. The draw entry may carry
            // one verified foreign detour, which we chain through; otherwise
            // both prologues must remain exact. RunPass below is never overwritten.
            const auto drawEntry = reticle_draw_hook::inspect(base + kDrawPass, readBytes, executable);
            if (!drawEntry.valid) {
                checkSignature(kDrawPass, reticle_draw_hook::entrySignature);
                valid = false;
            } else if (drawEntry.detour) {
                logger::info("Reticle draw compatibility: chaining through existing E9 detour at Fallout4VR.exe+0x{:X} -> 0x{:X}; native tail verified.",
                    kDrawPass, drawEntry.detour);
            }
            // The batch entry's prologue, or another plugin's jump there, which
            // the batch hook then chains through instead of the copied prologue.
            const auto batchEntry =
                RPS::Runtime::HookChain::resolveEntry(base + kDrawBatches, reticle_draw_hook::batchEntrySignature);
            if (batchEntry.foreign()) {
                logger::info("Reticle batch compatibility: chaining through {}'s detour at Fallout4VR.exe+0x{:X}.",
                    batchEntry.owner, kDrawBatches);
            } else {
                checkSignature(kDrawBatches, reticle_draw_hook::batchEntrySignature);
            }
            const auto runPassEntry = reticle_run_pass::inspect(base + kRunPass, readBytes, executable);
            if (!runPassEntry.valid) {
                valid = false;
                checkSignature(kRunPass, reticle_run_pass::entrySignature);
                logger::error("Reticle RunPass entry is not a supported executable native call at Fallout4VR.exe+0x{:X}.", kRunPass);
            } else if (runPassEntry.detour) {
                logger::info("Reticle RunPass compatibility: preserving existing E9 detour at Fallout4VR.exe+0x{:X} -> 0x{:X}; native tail verified.",
                    kRunPass, runPassEntry.detour);
            }
            // Check every witness even after a failure so one run identifies
            // all conflicts instead of reporting only a generic rejection.
            checkBytes(kWaitForPackets, { 0x40,0x56,0x48,0x83,0xEC,0x40,0x33,0xC0 });
            checkBytes(kRunPackets, { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10 });
            checkBytes(kRestorePass, { 0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0xD9 });
            checkBytes(0x28CF0E1, { 0xF3,0x0F,0x10,0x47,0x38,0xF3,0x0F,0x59,0x47,0x74 });
            checkBytes(0x28CEF3A, { 0x8B,0x47,0x0C,0x89,0x02 });
            checkBytes(0x1D9A695, { 0x48,0xC1,0xE8,0x06 });
            checkBytes(0x28CEEFA, { 0x4C,0x8B,0x47,0x48 });
            checkBytes(0x28CEF0B, { 0x4D,0x8B,0x40,0x38 });
            checkBytes(0x27DC180, { 0x4D,0x8B,0x10 });
            checkBytes(0x1C24D45, {0x48,0x8D,0x4B,0x10});
            checkBytes(0x1C241F6, {0x48,0x8D,0x4B,0x10});
            checkBytes(0x1D568EF, {0xC6,0x83,0x98,0x01,0x00,0x00,0x08});
            checkBytes(0x1D569AD, {0xC6,0x83,0x98,0x01,0x00,0x00,0x08});
            checkBytes(0x28D1247, {0x0F,0xB6,0x41,0x2A});
            checkBytes(0x28D4E1D, {0x0F,0xB6,0x41,0x2A});
            checkBytes(0x2890396, {0x44,0x89,0x4B,0x48});
            checkBytes(0x2890683, {0x41,0xB8,0x58,0,0,0});
            checkBytes(0x279F61B, {0x83,0xC8,0x04});
            const std::array<std::uint8_t, 12> expectedRoot{ 0x84,0xD2,0x74,0x08,0x48,0x8B,0x81,0xE8,0x0F,0,0,0xC3 };
            checkSignature(kFirstPersonRoot, expectedRoot);
            if (!valid) {
                s.stage.store(Stage::HookMismatch);
                logger::error("Corrected reticles disabled: FO4VR native draw signature mismatch.");
                return false;
            }
            s.bindShape = reinterpret_cast<DrawShape>(base + kDrawShape);
            s.waitForPackets = reinterpret_cast<ContextAction>(base + kWaitForPackets);
            s.runPackets = reinterpret_cast<RunPackets>(base + kRunPackets);
            s.runPass = reinterpret_cast<RunPass>(base + kRunPass);
            s.restorePass = reinterpret_cast<ContextAction>(base + kRestorePass);
            s.firstPerson = reinterpret_cast<FirstPersonRoot>(base + kFirstPersonRoot);
            auto& trampoline = F4SE::GetTrampoline();
            if (drawEntry.detour) {
                s.original = reinterpret_cast<DrawPass>(drawEntry.detour);
            } else {
                const auto thunk = reticle_draw_hook::originalThunk(base + kDrawPass + reticle_draw_hook::displacedBytes);
                auto* originalCode = trampoline.allocate(thunk.size());
                std::memcpy(originalCode, thunk.data(), thunk.size());
                FlushInstructionCache(GetCurrentProcess(), originalCode, thunk.size());
                s.original = reinterpret_cast<DrawPass>(originalCode);
            }
            if (batchEntry.foreign()) {
                s.originalBatches = reinterpret_cast<DrawBatches>(batchEntry.callee);
            } else {
                const auto batchThunk = reticle_draw_hook::batchOriginalThunk(base + kDrawBatches + reticle_draw_hook::batchDisplacedBytes);
                auto* originalBatchCode = trampoline.allocate(batchThunk.size());
                std::memcpy(originalBatchCode, batchThunk.data(), batchThunk.size());
                FlushInstructionCache(GetCurrentProcess(), originalBatchCode, batchThunk.size());
                s.originalBatches = reinterpret_cast<DrawBatches>(originalBatchCode);
            }
            (void)trampoline.write_branch<6>(base + kDrawPass, drawHook);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(base + kDrawPass), 6);
            (void)trampoline.write_branch<5>(base + kDrawBatches, batchHook);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(base + kDrawBatches), 5);
            s.installed = true;
            logger::info("Generic reticle draw and cached-batch hooks installed; selected effect passes use native setup/draw/restore. Effect vtable=0x{:X}.", s.effectShaderVtable);
            return true;
        } catch (const std::exception& error) {
            logger::error("Corrected reticle startup failed: {}", error.what());
        } catch (...) {
            logger::error("Corrected reticle startup failed.");
        }
        return false;
    }

    ReticleFramePublication ReticleRenderer::beginFrame() noexcept
    {
        return ReticleFramePublication{ state().epoch };
    }

    void ReticleRenderer::publish(ReticleFramePublication& frame, const ReticleAims& aims,
        bool visibilityAssist, float brightness, bool stereoDiagnostics) noexcept
    {
        auto& s = state();
        if (!s.installed || !frame.current()) return;
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* root = player ? s.firstPerson(player, true) : nullptr;
        const auto skeletonWitness = reinterpret_cast<std::uintptr_t>(root);
        const std::array<std::uint64_t,2> generations{ aims[0].generation, aims[1].generation };
        const bool identityChanged=s.selectedGenerations != generations || s.selectedSkeleton != skeletonWitness;
        const auto now=GetTickCount64();
        if (identityChanged || now>=s.nextSelectionRefresh) {
            SelectionInfo info{};
            std::array<std::uint8_t,kMaximumReticles> slots{};
            slots.fill(kNoSlot);
            const auto selected=root ? selectReticles(root,slots,info) : std::array<std::uintptr_t,kMaximumReticles>{};
            const bool changed=selected!=s.selectedReticles || slots!=s.selectedSlots;
            s.selectedReticles=selected;
            s.selectedSlots=slots;
            s.selectedGenerations = generations;
            s.selectedSkeleton = skeletonWitness;
            s.nextSelectionRefresh=now+500;
            if (identityChanged || changed || info!=s.lastSelectionInfo) {
                const auto inSlot=[&](std::uint8_t slot){ std::size_t n{};
                    for (std::size_t i=0;i<kMaximumReticles;++i) n+=selected[i] && slots[i]==slot;
                    return n; };
                logger::info("Corrected reticle selection generations={}/{} candidates={} slot0={} slot1={} root='{}' visited={} shapes={} namedReticles={} truncated={}.",
                    generations[0],generations[1],std::count_if(selected.begin(),selected.end(),[](auto value){return value!=0;}),
                    inSlot(0),inSlot(1),nodeName(root),info.visited,info.shapes,info.namedReticles,info.truncated);
                if (identityChanged || changed)
                    s.stage.store(selected[0] ? Stage::AwaitingPass : Stage::NoSample, std::memory_order_relaxed);
            }
            s.lastSelectionInfo=info;
        }
        // A sight takes its own weapon's aim; one in an unaimed slot stays native.
        std::array<std::uintptr_t,kMaximumReticles> candidates{};
        std::array<ReticleAim,kMaximumReticles> candidateAims{};
        for (std::size_t i=0;i<kMaximumReticles;++i) {
            const auto slot=s.selectedSlots[i];
            if (!s.selectedReticles[i] || slot>=aims.size() || !aims[slot].generation || !aims[slot].aimed) continue;
            candidates[i]=s.selectedReticles[i];
            candidateAims[i]=aims[slot];
        }
        std::unique_lock lock(s.sampleMutex, std::try_to_lock);
        if (!lock.owns_lock()) return;
        if (!root || !frame.current() ||
            std::none_of(candidates.begin(),candidates.end(),[](auto value){return value!=0;})) {
            // No aimed sight: retire the previous weapons' witnesses now.
            s.sample.candidates={};
            for (auto& witness:s.renderWitness) witness.store(0,std::memory_order_relaxed);
            return;
        }
        s.sample = { {}, 0, candidateAims, frame.epoch(),
            GetTickCount64(), skeletonWitness, 0, candidates, 0, {}, visibilityAssist, brightness, stereoDiagnostics };
        for (std::size_t i=0;i<kMaximumReticles;++i) s.renderWitness[i].store(candidates[i],std::memory_order_relaxed);
        (void)frame.accept();
    }

    void ReticleRenderer::clear() noexcept
    {
        state().epoch.fetch_add(1, std::memory_order_acq_rel);
        state().resetQualification.store(true,std::memory_order_release);
    }

    void ReticleRenderer::report() noexcept
    {
        auto& s = state();
        const auto stage = s.stage.load(std::memory_order_relaxed);
        const auto now = GetTickCount64();
        if ((stage != s.lastReported || s.selectedReticles[0]) && now - s.lastReportTime >= 5000) {
            logger::info("Corrected reticle stage={} generations={}/{} hookThreads={} reticlePasses={} selectedPasses={} effectPasses={} draws={} packetReroutes={} techniqueRecoveries={} geometryReloads={} poseRefits={} lastRejectedShader=0x{:X}.",
                stageName(stage), s.selectedGenerations[0], s.selectedGenerations[1], s.hookThreads.load(std::memory_order_relaxed),
                s.reticlePasses.load(std::memory_order_relaxed), s.selectedPasses.load(std::memory_order_relaxed),
                s.effectPasses.load(std::memory_order_relaxed), s.draws.load(std::memory_order_relaxed),
                s.packetReroutes.load(std::memory_order_relaxed), s.techniqueRecoveries.load(std::memory_order_relaxed),
                s.geometryReloads.load(std::memory_order_relaxed),s.poseRefits.load(std::memory_order_relaxed),
                s.rejectedShaderVtable.load(std::memory_order_relaxed));
            s.lastReported = stage; s.lastReportTime = now;
        }
    }
}
