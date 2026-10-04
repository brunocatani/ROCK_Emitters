#include "PCH.h"

#include "runtime/ReticleRenderer.h"
#include "runtime/ReticleShaders.h"
#include "runtime/ReticleDrawHook.h"
#include "runtime/ReticleBatchRouting.h"
#include "runtime/ReticleQualification.h"
#include "runtime/ReticleMeshReadback.h"
#include "runtime/ReticleLensProbe.h"
#include "runtime/Fo4VrScene.h"

#include <DirectXMath.h>
#include <DirectXPackedVector.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <mutex>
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
        constexpr std::size_t kMaximumOpticChildren = 64;
        constexpr std::uint64_t kReticleShaderFlags=(1ull<<3)|(1ull<<6)|(1ull<<22)|(1ull<<31)|(1ull<<32)|(1ull<<35)|(1ull<<36)|(1ull<<39)|(1ull<<43);
        constexpr std::uint64_t kLensShaderFlags=kReticleShaderFlags|(1ull<<0)|(1ull<<7)|(1ull<<37);

        struct RenderPassPrefix
        {
            std::byte unused0[8];
            void* shader;
            std::byte unused1[8];
            RE::BSGeometry* geometry;
        };
        static_assert(offsetof(RenderPassPrefix, shader) == 8);
        static_assert(offsetof(RenderPassPrefix, geometry) == 0x18);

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
            reticle_policy::Target target{};
            std::uint64_t generation{};
            std::uint64_t epoch{};
            std::uint64_t milliseconds{};
            std::uintptr_t skeletonWitness{}; // comparison only; never dereferenced
            std::uintptr_t reticleWitness{}; // matched only against a live render pass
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
        };
        static_assert(sizeof(Constants) == 400);

        struct Resources
        {
            ComPtr<ID3D11Device> device;
            ComPtr<ID3D11VertexShader> vertex;
            ComPtr<ID3D11PixelShader> pixel;
            ComPtr<ID3D11InputLayout> halfLayout;
            ComPtr<ID3D11InputLayout> fullLayout;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11SamplerState> sampler;
            ComPtr<ID3D11DepthStencilState> depth;
            D3D11_DEPTH_STENCIL_DESC depthDescription{};
            ReticleLensProbe lensProbe;
        };

        struct MeshIdentity
        {
            std::uintptr_t shape{}, data{}, material{};
            std::uint64_t descriptor{}, flags{};
            std::uint32_t triangles{};
            std::uint16_t vertices{}, alphaFlags{};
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
            std::vector<qualification::Vertex> decoded;
            std::vector<std::uint16_t> triangles;
            UINT stride{}, uvOffset{};
            bool fullPrecision{}, vertexReady{}, indexReady{};
        };
        struct QualificationCache
        {
            std::uint64_t generation{}, epoch{};
            std::array<MeshIdentity, qualification::maximumMeshes> identities{};
            std::array<MeshCopy, qualification::maximumMeshes> copies{};
            std::size_t count{}, nextCopy{};
            enum class Status { Empty, Pending, Ready, Rejected } status{};
            qualification::Frame frame{};
            ReticleMeshReadback lensReadback;
            std::uintptr_t lensTextureWitness{};
            float maximumLensAlpha{1};
            bool geometryReady{}, probeStarted{};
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
            std::atomic_uintptr_t renderWitness{ 0 };
            std::atomic_bool resetQualification{ false };
            std::atomic_uint64_t rejectedOpticGeneration{};
            std::uint64_t rejectedMaterialGeneration{};
            ComPtr<ID3DBlob> vertexCode;
            ComPtr<ID3DBlob> pixelCode;
            ComPtr<ID3DBlob> probeCode;
            Resources gpu; // render owner only, no engine scene pointers retained
            QualificationCache qualification; // same owner; value/COM data only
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
            std::uint64_t selectedGeneration{}; // animation owner only
            std::uintptr_t selectedSkeleton{};
            std::uintptr_t selectedReticle{};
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

        qualification::Role shapeRole(RE::BSGeometry* shape) noexcept
        {
            return qualification::role(shape->name.c_str() ? shape->name.c_str() : "", materialName(shape));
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
        const char* collectOptic(RE::BSGeometry* reticle, Optic& optic) noexcept
        {
            optic={};
            optic.parent=reticle->parent;
            optic.inspectedNode=reticle;
            if (!optic.parent) return "missing-optic-parent";
            optic.inspectedNode=optic.parent;
            struct Pending { RE::NiAVObject* node; RE::NiTransform parent; };
            std::array<Pending,kMaximumOpticChildren> pending{};
            const auto& children=optic.parent->GetRuntimeData().children;
            if (children.capacity()>pending.size()) return "parent-child-capacity";
            RE::NiTransform identity{}; identity.scale=1;
            for (std::size_t i=0;i<3;++i) identity.rotate.entry[i][i]=1;
            std::size_t count=0,visited=0,lenses=0,reticles=0;
            optic.count=2;
            for (std::uint16_t i=0;i<children.capacity();++i) if (children[i]) pending[count++]={children[i].get(),identity};
            std::size_t totalTriangles=0;
            while(count) {
                const auto item=pending[--count];
                auto* node=item.node;
                optic.inspectedNode=node;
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
                if (!shape) return "non-triangle-child";
                const auto& data=shape->GetRuntimeData();
                const auto& mesh=shape->GetTriShapeRuntimeData();
                if (data.type!=3) return "non-static-geometry";
                if (data.skinInstance) return "skinned-geometry";
                if (!data.rendererData) return "missing-renderer-data";
                if (!data.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX)) return "missing-position";
                if (data.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED)) return "skinned-vertex-format";
                if (mesh.numVertices<3 || mesh.numVertices>qualification::maximumVertices) return "vertex-count";
                if (!mesh.numTriangles) return "empty-triangles";
                totalTriangles+=mesh.numTriangles;
                if (totalTriangles>qualification::maximumTriangles) return "triangle-budget";
                const auto property=reinterpret_cast<std::uintptr_t>(data.properties[1].get());
                std::uint64_t flags{}; std::uintptr_t material{};
                std::uint16_t alpha{};
                if (!plausible(property) || !read(property+0x30,flags)) return "shader-property-read";
                if (!read(property+0x58,material) || !plausible(material)) return "material-read";
                if (data.properties[0] && !read(reinterpret_cast<std::uintptr_t>(data.properties[0].get())+0x28,alpha)) return "alpha-property-read";
                const auto role=shapeRole(shape);
                std::size_t index{};
                if (role==qualification::Role::Reticle) {
                    if (shape!=reticle || ++reticles!=1) return "multiple-reticles";
                    if (!effectMaterial(shape,material)) return "reticle-material-type";
                    if (!data.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_UV)) return "reticle-uv-missing";
                    if (data.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_COLORS)) return "reticle-vertex-colour";
                    // Falloff is the original angular collimation we replace.
                    if (flags & ~kReticleShaderFlags) return "reticle-shader-flags";
                    index=0;
                } else if (role==qualification::Role::Lens) {
                    if (++lenses!=1) return "multiple-lenses";
                    if (!effectMaterial(shape,material)) return "lens-material-type";
                    if (!data.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_UV)) return "lens-uv-missing";
                    if (flags & ~kLensShaderFlags) return "lens-shader-flags";
                    index=1;
                } else {
                    // Other surfaces, including alpha masks, remain potential
                    // solid obstructions. Their native draws are never replaced.
                    if (optic.count==optic.shapes.size()) return "mesh-budget";
                    index=optic.count++;
                }
                if (index<2) {
                    const auto source=(alpha>>1)&15, destination=(alpha>>5)&15;
                    if (!(alpha&1)) return "alpha-blending-disabled";
                    if (alpha&0x200) return "alpha-test";
                    if (source!=6) return "blend-source";
                    if (destination!=0 && destination!=7) return "blend-destination";
                    if (!(flags&(1ull<<31))) return "depth-test-disabled";
                }
                optic.shapes[index]=shape;
                optic.identities[index]={reinterpret_cast<std::uintptr_t>(shape),reinterpret_cast<std::uintptr_t>(data.rendererData),
                    material,data.vertexDesc.desc,flags,mesh.numTriangles,mesh.numVertices,alpha,local};
            }
            optic.inspectedNode=optic.parent;
            if (reticles!=1) return "reticle-count";
            if (lenses!=1) return "lens-count";
            if (optic.count<=2) return "missing-surrounding-geometry";
            if ((optic.identities[0].flags ^ optic.identities[1].flags)&(1ull<<36)) return "different-face-culling";
            return nullptr;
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
                const auto unsupported=role==qualification::Role::Reticle ? flags&~kReticleShaderFlags : role==qualification::Role::Lens ? flags&~kLensShaderFlags : 0;
                logger::info("Optic structure mesh='{}' role={} culled={} type={} skin={} renderer={} vertices={} triangles={} descriptor=0x{:X} localScale={:.6f} finiteTransform={}",
                    nodeName(node),role==qualification::Role::Reticle?"reticle":role==qualification::Role::Lens?"lens":"other",node->GetAppCulled(),data.type,bool(data.skinInstance),data.rendererData!=nullptr,mesh.numVertices,mesh.numTriangles,data.vertexDesc.desc,node->local.scale,fo4vr_scene::finiteTransform(node->local));
                logger::info("Optic material mesh='{}' path='{}' reads(property/material/alpha)={}/{}/{} flags=0x{:016X} unsupportedFlags=0x{:016X} alphaFlags=0x{:04X} blend={}->{} test={} propertyAlpha={:.6f} effectData={} materialVtableRva=0x{:X} alphaVtableRva=0x{:X}",
                    nodeName(node),materialName(shape),propertyRead,materialRead,alphaRead,flags,unsupported,alpha,(alpha>>1)&15,(alpha>>5)&15,(alpha&0x200)!=0,propertyAlpha,effectData!=0,relative(table),relative(alphaTable));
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

        std::uintptr_t selectReticle(RE::NiNode* root) noexcept
        {
            // Selection runs on a weapon-generation change, never on the render
            // thread. Store a comparison witness only; the render call supplies
            // the live borrowed object. No cached address is dereferenced.
            std::array<RE::NiAVObject*, 512> pending{};
            std::size_t count = 1, visited = 0;
            pending[0] = root;
            std::uintptr_t selected{};
            while (count) {
                auto* node = pending[--count];
                if (!node || node->GetAppCulled()) continue;
                if (++visited > pending.size()) return 0;
                if (auto* shape = node->IsTriShape(); shape && shapeRole(shape) == qualification::Role::Reticle) {
                    if (selected) return 0;
                    selected = reinterpret_cast<std::uintptr_t>(shape);
                }
                if (auto* branch = node->IsNode()) {
                    const auto& children = branch->GetRuntimeData().children;
                    if (children.capacity() > pending.size() - count) return 0;
                    for (std::uint16_t i = 0; i < children.capacity(); ++i)
                        if (children[i]) pending[count++] = children[i].get();
                }
            }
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

        bool sameIdentity(const MeshIdentity& a, const MeshIdentity& b) noexcept
        {
            if (a.shape!=b.shape || a.data!=b.data || a.material!=b.material || a.descriptor!=b.descriptor ||
                ((a.flags^b.flags)&~((1ull<<39)|(1ull<<43)))!=0 || a.triangles!=b.triangles || a.vertices!=b.vertices || a.alphaFlags!=b.alphaFlags) return false;
            if (a.local.scale!=b.local.scale || a.local.translate!=b.local.translate) return false;
            for (std::size_t i=0;i<3;++i) for (std::size_t j=0;j<3;++j)
                if (a.local.rotate.entry[i][j]!=b.local.rotate.entry[i][j]) return false;
            return true;
        }

        bool qualifyOptic(ID3D11Device* device, ID3D11DeviceContext* context, const Optic& optic, const Sample& sample, ID3D11ShaderResourceView* lensTexture, float lensAlpha)
        {
            auto& s=state(); auto& cache=s.qualification;
            const bool samePublication=cache.generation==sample.generation && cache.epoch==sample.epoch;
            if (samePublication && cache.status==QualificationCache::Status::Rejected) { s.stage.store(Stage::Unsupported,std::memory_order_relaxed);return false; }
            bool matches=samePublication && cache.count==optic.count;
            for (std::size_t i=0;matches && i<optic.count;++i) matches=sameIdentity(cache.identities[i],optic.identities[i]);
            if (!matches && samePublication) {
                cache.status=QualificationCache::Status::Rejected;
                for (auto& copy:cache.copies) {copy.vertices.reset();copy.indices.reset();}
                cache.lensReadback.reset();
                logger::info("Generic reticle qualification generation={} result=changing-optic-layout (native draw retained until a fresh publication).",sample.generation);
                return false;
            }
            if (!matches) {
                cache={}; cache.generation=sample.generation; cache.epoch=sample.epoch;
                cache.identities=optic.identities;cache.count=optic.count;cache.status=QualificationCache::Status::Pending;
                cache.lensTextureWitness=reinterpret_cast<std::uintptr_t>(lensTexture);
            }
            if (cache.lensTextureWitness!=reinterpret_cast<std::uintptr_t>(lensTexture)) {
                cache.lensTextureWitness=reinterpret_cast<std::uintptr_t>(lensTexture);
                cache.lensReadback.reset();cache.probeStarted=false;
                cache.status=QualificationCache::Status::Pending;
            }
            const auto reject=[&](const char* reason) {
                cache.status=QualificationCache::Status::Rejected;
                for (auto& copy:cache.copies) { copy.vertices.reset();copy.indices.reset(); }
                cache.lensReadback.reset();
                logger::info("Generic reticle qualification generation={} result={} (native draw retained).",sample.generation,reason);
                return false;
            };
            if (cache.status==QualificationCache::Status::Ready) {
                const bool usable=ReticleLensProbe::transmissive(cache.maximumLensAlpha,lensAlpha);
                if (!usable) s.stage.store(Stage::Unsupported,std::memory_order_relaxed);
                return usable;
            }
            if (cache.status==QualificationCache::Status::Rejected) { s.stage.store(Stage::Unsupported,std::memory_order_relaxed);return false; }
            s.stage.store(Stage::Qualifying,std::memory_order_relaxed);
            if (cache.nextCopy<optic.count) {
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
                if (!vb || !ib || format!=DXGI_FORMAT_R16_UINT || copy.stride!=((id.descriptor&15)*4) ||
                    copy.stride<(copy.fullPrecision?16u:8u) || (i<2 && (copy.uvOffset<(copy.fullPrecision?16u:8u) || copy.uvOffset+4>copy.stride)) ||
                    !copy.vertices.begin(device,context,vb.Get(),offset,copy.stride*id.vertices) ||
                    !copy.indices.begin(device,context,ib.Get(),indexOffset,id.triangles*6)) return reject("unsupported-buffer-layout");
                copy.decoded.resize(id.vertices);copy.triangles.resize(id.triangles*3);
                return false;
            }
            using Poll=ReticleMeshReadback::Poll;
            for (std::size_t i=0;i<optic.count;++i) {
                auto& copy=cache.copies[i];
                if (!copy.vertexReady) {
                    const auto result=copy.vertices.inspect(context,[&](const std::byte* bytes) {
                        for (std::size_t v=0;v<copy.decoded.size();++v) {
                            const auto* data=bytes+v*copy.stride;RE::NiPoint3 p{};
                            if (copy.fullPrecision) std::memcpy(&p,data,sizeof(p));
                            else { std::array<DirectX::PackedVector::HALF,4> half{};std::memcpy(half.data(),data,8);
                                p={DirectX::PackedVector::XMConvertHalfToFloat(half[0]),DirectX::PackedVector::XMConvertHalfToFloat(half[1]),DirectX::PackedVector::XMConvertHalfToFloat(half[2])}; }
                            copy.decoded[v].position=point(transformPoint(cache.identities[i].local,p));
                            if (i<2) { std::array<DirectX::PackedVector::HALF,2> uv{};std::memcpy(uv.data(),data+copy.uvOffset,4);
                                copy.decoded[v].u=DirectX::PackedVector::XMConvertHalfToFloat(uv[0]);copy.decoded[v].v=DirectX::PackedVector::XMConvertHalfToFloat(uv[1]); }
                        }
                        return true;
                    });
                    if (result==Poll::Failed) return reject("vertex-readback-failed");
                    if (result==Poll::Pending) return false;
                    copy.vertexReady=true;copy.vertices.reset();
                }
                if (!copy.indexReady) {
                    const auto result=copy.indices.inspect(context,[&](const std::byte* bytes) { std::memcpy(copy.triangles.data(),bytes,copy.triangles.size()*2);return true; });
                    if (result==Poll::Failed) return reject("index-readback-failed");
                    if (result==Poll::Pending) return false;
                    copy.indexReady=true;copy.indices.reset();
                }
            }
            if (!cache.geometryReady) {
                std::array<qualification::Mesh,qualification::maximumMeshes> meshes{};
                for (std::size_t i=0;i<optic.count;++i) meshes[i]={cache.copies[i].decoded,cache.copies[i].triangles,(cache.identities[i].flags&(1ull<<36))!=0};
                const auto result=qualification::qualify({meshes.data(),optic.count},cache.frame);
                if (result!=qualification::Result::Ready) return reject(qualification::name(result));
                cache.geometryReady=true;
            }
            if (!cache.probeStarted) {
                if (!s.gpu.lensProbe.begin(device,context,lensTexture,cache.frame,cache.lensReadback)) return reject("lens-texture-probe-failed");
                cache.probeStarted=true;
                return false;
            }
            const auto result=cache.lensReadback.inspect(context,[&](const std::byte* bytes) {
                std::memcpy(&cache.maximumLensAlpha,bytes,4);
                return std::isfinite(cache.maximumLensAlpha) && cache.maximumLensAlpha>=0 && cache.maximumLensAlpha<=1;
            });
            if (result==Poll::Failed) return reject("lens-texture-readback-failed");
            if (result==Poll::Pending) return false;
            cache.lensReadback.reset();
            cache.status=QualificationCache::Status::Ready;
            const bool usable=ReticleLensProbe::transmissive(cache.maximumLensAlpha,lensAlpha);
            logger::info("Generic reticle qualification generation={} result={} meshes={} lensAlpha={:.4f} materialAlpha={:.4f} reticle='{}' lens='{}'.",
                sample.generation,usable?"ready":"opaque-lens",optic.count,cache.maximumLensAlpha,lensAlpha,optic.shapes[0]->name.c_str(),optic.shapes[1]->name.c_str());
            return usable;
        }

        bool lensResource(RE::BSGeometry* glass, ComPtr<ID3D11ShaderResourceView>& out) noexcept
        {
            std::uintptr_t material{},texture{},data{},view{};
            // Native SetupMaterial 28CEEFA/28CEF0B -> 27DC170; cached effect
            // setup 28D3C8C/28D3C90 agrees on NiTexture+38 and data's SRV+0.
            if (!effectMaterial(glass,material) || !read(material+0x48,texture) || !plausible(texture) ||
                !read(texture+0x38,data) || !plausible(data) || !read(data,view) || !plausible(view)) return false;
            out=reinterpret_cast<ID3D11ShaderResourceView*>(view); // owned COM ref, while the live material owns it
            return true;
        }

        bool materialTint(RE::BSGeometry* reticle, RE::BSGeometry* glass, XMFLOAT4& tint, float& lensAlpha) noexcept
        {
            std::uintptr_t material{},lens{};
            std::array<float,4> uv{},lensUv{};
            float emission{},propertyAlpha{};
            std::uintptr_t effectData{};
            const auto property=reinterpret_cast<std::uintptr_t>(reticle->GetRuntimeData().properties[1].get());
            // Offset/scale +0C..18 and RGBA +38..44 are verified against
            // native material setup and construction; no flat material cast.
            if (!effectMaterial(reticle,material) || !effectMaterial(glass,lens) ||
                !read(property+0x28,propertyAlpha) || propertyAlpha!=1 || !read(property+0x50,effectData) || effectData ||
                !read(material+0x0C,uv) || !read(material+0x38,tint) || !read(material+0x74,emission) ||
                !read(lens+0x44,lensAlpha) || !std::isfinite(lensAlpha) || lensAlpha<0 || lensAlpha>1 ||
                !read(lens+0x0C,lensUv) || lensUv!=std::array<float,4>{0,0,1,1} ||
                uv!=std::array<float,4>{0,0,1,1} || !std::isfinite(emission) || emission<0 || emission>64 ||
                !std::isfinite(tint.w) || tint.w<=0 || tint.w>1) return false;
            for (auto* component:{&tint.x,&tint.y,&tint.z}) {
                if (!std::isfinite(*component) || *component<0 || *component*emission>64) return false;
                *component=std::pow(*component*emission,2.2f);
            }
            return true;
        }

        bool fillConstants(const Optic& optic,
            const Sample& sample, Constants& constants) noexcept
        {
            auto* glass=optic.shapes[1];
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
            const auto& frame=state().qualification.frame;
            const auto direction=[&](Vec3 p) { return Vec3{
                p.x*parent.rotate.entry[0][0]+p.y*parent.rotate.entry[1][0]+p.z*parent.rotate.entry[2][0],
                p.x*parent.rotate.entry[0][1]+p.y*parent.rotate.entry[1][1]+p.z*parent.rotate.entry[2][1],
                p.x*parent.rotate.entry[0][2]+p.y*parent.rotate.entry[1][2]+p.z*parent.rotate.entry[2][2]}; };
            const auto forward=direction(frame.forward), right=direction(frame.right);
            const auto lensCenter=point(transformPoint(parent,{frame.lensCenter.x,frame.lensCenter.y,frame.lensCenter.z}));
            const auto reticleCenter=point(transformPoint(parent,{frame.reticleCenter.x,frame.reticleCenter.y,frame.reticleCenter.z}));
            constants.depthPlane = vector4(forward, forward.x * reticleCenter.x + forward.y * reticleCenter.y + forward.z * reticleCenter.z);
            for (std::size_t e = 0; e < 2; ++e) {
                for (const auto& row : constants.viewProjection[e].m) for (float f : row)
                    if (!std::isfinite(f) || std::abs(f) > 1.0e8f) return false;
                const auto& adjust = constants.originAdjust[e];
                if (!std::isfinite(adjust.x) || !std::isfinite(adjust.y) || !std::isfinite(adjust.z)) return false;
                XMVECTOR determinant{};
                const auto inverse = XMMatrixInverse(&determinant, XMLoadFloat4x4(&constants.viewProjection[e]));
                if (!std::isfinite(XMVectorGetX(determinant)) || std::abs(XMVectorGetX(determinant)) < 1.0e-9f) return false;
                // A perspective eye projects to (0,0,z,0). Recover the eye
                // from the inverse matrix, not from the floating-origin adjust.
                const auto eyeH = XMVector4Transform(XMVectorSet(0, 0, 1, 0), inverse);
                const float w = XMVectorGetW(eyeH);
                if (!std::isfinite(w) || std::abs(w) < 1.0e-8f) return false;
                const Vec3 eye{ XMVectorGetX(eyeH) / w + adjust.x, XMVectorGetY(eyeH) / w + adjust.y, XMVectorGetZ(eyeH) / w + adjust.z };
                reticle_policy::EyeAim aim{};
                const bool visible = reticle_policy::buildEyeAim(eye, lensCenter, forward, right, sample.target, aim);
                constants.eye[e] = vector4(eye, visible ? 1.0f : 0.0f);
                constants.aimForward[e] = vector4(aim.forward, 0.016f);
                constants.aimRight[e] = vector4(aim.right, frame.aspect);
                constants.aimUp[e] = vector4(aim.up);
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
            if (!s.probeCode || !resources.lensProbe.initialize(device,s.probeCode->GetBufferPointer(),s.probeCode->GetBufferSize())) return false;
            s.qualification={};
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
            s.stage.store(Stage::Geometry, std::memory_order_relaxed);
            auto* glass=optic.shapes[1];
            auto& geometry = glass->GetRuntimeData();
            if (geometry.type != 3 || geometry.skinInstance || !geometry.rendererData ||
                !geometry.vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX)) return false;
            s.stage.store(Stage::Stereo, std::memory_order_relaxed);
            Constants constants;
            float lensAlpha{};
            if (!materialTint(reticle,glass,constants.tint,lensAlpha)) {
                s.stage.store(Stage::Unsupported,std::memory_order_relaxed);
                if (s.rejectedMaterialGeneration!=sample.generation) {
                    s.rejectedMaterialGeneration=sample.generation;
                    logger::info("Generic reticle qualification generation={} result=unsupported-material-values reticle='{}' lens='{}' (native draw retained).",sample.generation,materialName(reticle),materialName(glass));
                }
                return false;
            }
            s.stage.store(Stage::Resources, std::memory_order_relaxed);
            ComPtr<ID3D11Device> device;
            context->GetDevice(device.GetAddressOf());
            if (!device || !createResources(device.Get())) return false;
            ComPtr<ID3D11ShaderResourceView> lensTexture;
            s.stage.store(Stage::Texture,std::memory_order_relaxed);
            if (!lensResource(glass,lensTexture) || !qualifyOptic(device.Get(),context,optic,sample,lensTexture.Get(),lensAlpha) ||
                !fillConstants(optic,sample,constants)) return false;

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
            constants.depthRange = { viewport.MinDepth, viewport.MaxDepth - viewport.MinDepth, 0, 0 };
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
            s.stage.store(Stage::Texture, std::memory_order_relaxed);
            ComPtr<ID3D11ShaderResourceView> texture;
            context->PSGetShaderResources(0, 1, texture.GetAddressOf());
            if (!texture) return false;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(s.gpu.constants.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
            std::memcpy(mapped.pData, &constants, sizeof(constants));
            context->Unmap(s.gpu.constants.Get(), 0);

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
            // Keep the native reticle blend mode, opacity and blend factor.
            context->OMSetDepthStencilState(s.gpu.depth.Get(), saved.stencil);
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
            Sample sample;
            {
                std::unique_lock lock(s.sampleMutex, std::try_to_lock);
                if (!lock.owns_lock()) { s.originalBatches(batch, alphaState, context); return; }
                sample = s.sample;
            }
            if (!sample.reticleWitness || sample.epoch != s.epoch.load(std::memory_order_acquire) ||
                GetTickCount64() - sample.milliseconds > 100) {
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
                if (!pass || reinterpret_cast<std::uintptr_t>(pass->geometry) != sample.reticleWitness) return false;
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
                    for (auto i = begin; i < end; ++i) (void)s.runPass(passes[i], alphaState, context);
                    s.restorePass(context);
                }
            };
            if (!reticle_batch::route({ nativeBatch->groupEnds, nativeBatch->groupCount },
                nativeBatch->packetCount, matches, emit)) s.originalBatches(batch, alphaState, context);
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
                s.resetQualification.exchange(false,std::memory_order_acq_rel)) s.qualification={};
            bool replaced = false;
            try {
                const auto* nativePass = static_cast<RenderPassPrefix*>(pass);
                auto* geometry = nativePass->geometry;
                if (geometry && reinterpret_cast<std::uintptr_t>(geometry) == s.renderWitness.load(std::memory_order_relaxed)) {
                    s.reticlePasses.fetch_add(1, std::memory_order_relaxed);
                    Sample sample;
                    bool copied = false;
                    {
                        std::unique_lock lock(s.sampleMutex, std::try_to_lock);
                        copied = lock.owns_lock();
                        if (copied) sample = s.sample;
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
                                if (s.rejectedOpticGeneration.exchange(sample.generation,std::memory_order_relaxed)!=sample.generation)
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
            if (!replaced) s.original(pass, context);
        }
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
            if (!compile("VSMain", "vs_5_0", s.vertexCode) || !compile("PSMain", "ps_5_0", s.pixelCode)) {
                s.stage.store(Stage::ShaderCompile); return false;
            }
            if (FAILED(D3DCompile(ReticleLensProbe::source,sizeof(ReticleLensProbe::source)-1,
                "ROCK_Emitters_LensProbe",nullptr,nullptr,"CSMain","cs_5_0",
                D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,s.probeCode.GetAddressOf(),errors.ReleaseAndGetAddressOf()))) {
                s.stage.store(Stage::ShaderCompile);
                logger::error("Lens qualification shader failed: {}",errors ? static_cast<const char*>(errors->GetBufferPointer()) : "no compiler diagnostic");
                return false;
            }
            const auto base = REL::Module::get().base();
            s.contextSlot = ripAddress(base + 0x1D8E859, { 0x48, 0x8B, 0x15 });
            s.stereoSlot = ripAddress(base + 0x1D8E7DA, { 0x48, 0x8B, 0x1D });
            s.renderer = ripAddress(base + 0x2890DA6, { 0x48, 0x8D, 0x0D });
            s.effectMaterialVtable = ripAddress(base + 0x289447E, { 0x48, 0x8D, 0x05 });
            s.effectShaderVtable = ripAddress(base + 0x28CE595, { 0x48, 0x8D, 0x05 });
            bool valid = s.contextSlot && s.stereoSlot && s.renderer && s.effectShaderVtable && s.effectMaterialVtable &&
                s.effectMaterialVtable == ripAddress(base + 0x28945DF, { 0x48, 0x8D, 0x05 }) &&
                s.effectShaderVtable == ripAddress(base + 0x28D6BDA, { 0x48, 0x8D, 0x05 });
            std::array<std::uint8_t, reticle_draw_hook::entrySignature.size()> entryBytes{};
            valid = valid && read(base + kDrawPass, entryBytes) && entryBytes == reticle_draw_hook::entrySignature;
            std::array<std::uint8_t, reticle_draw_hook::batchEntrySignature.size()> batchBytes{};
            valid = valid && read(base + kDrawBatches, batchBytes) && batchBytes == reticle_draw_hook::batchEntrySignature;
            const auto hasSignature = [&](std::uintptr_t rva, std::initializer_list<std::uint8_t> expected) {
                std::array<std::uint8_t, 16> actual{};
                return expected.size() <= actual.size() && readBytes(base + rva, actual.data(), expected.size()) &&
                    std::equal(expected.begin(), expected.end(), actual.begin());
            };
            valid = valid &&
                hasSignature(kWaitForPackets, { 0x40,0x56,0x48,0x83,0xEC,0x40,0x33,0xC0 }) &&
                hasSignature(kRunPackets, { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10 }) &&
                hasSignature(kRunPass, { 0x48,0x89,0x74,0x24,0x20,0x88,0x54,0x24,0x10 }) &&
                hasSignature(kRestorePass, { 0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0xD9 }) &&
                hasSignature(0x28CF0E1, { 0xF3,0x0F,0x10,0x47,0x38,0xF3,0x0F,0x59,0x47,0x74 }) &&
                hasSignature(0x28CEF3A, { 0x8B,0x47,0x0C,0x89,0x02 }) &&
                hasSignature(0x1D9A695, { 0x48,0xC1,0xE8,0x06 }) &&
                hasSignature(0x28CEEFA, { 0x4C,0x8B,0x47,0x48 }) &&
                hasSignature(0x28CEF0B, { 0x4D,0x8B,0x40,0x38 }) &&
                hasSignature(0x27DC180, { 0x4D,0x8B,0x10 });
            const std::array<std::uint8_t, 12> expectedRoot{ 0x84,0xD2,0x74,0x08,0x48,0x8B,0x81,0xE8,0x0F,0,0,0xC3 };
            std::array<std::uint8_t, 12> rootBytes{};
            valid = valid && read(base + kFirstPersonRoot, rootBytes) && rootBytes == expectedRoot;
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
            F4SE::AllocTrampoline(128);
            auto& trampoline = F4SE::GetTrampoline();
            const auto thunk = reticle_draw_hook::originalThunk(base + kDrawPass + reticle_draw_hook::displacedBytes);
            auto* originalCode = trampoline.allocate(thunk.size());
            std::memcpy(originalCode, thunk.data(), thunk.size());
            FlushInstructionCache(GetCurrentProcess(), originalCode, thunk.size());
            s.original = reinterpret_cast<DrawPass>(originalCode);
            const auto batchThunk = reticle_draw_hook::batchOriginalThunk(base + kDrawBatches + reticle_draw_hook::batchDisplacedBytes);
            auto* originalBatchCode = trampoline.allocate(batchThunk.size());
            std::memcpy(originalBatchCode, batchThunk.data(), batchThunk.size());
            FlushInstructionCache(GetCurrentProcess(), originalBatchCode, batchThunk.size());
            s.originalBatches = reinterpret_cast<DrawBatches>(originalBatchCode);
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

    void ReticleRenderer::publish(ReticleFramePublication& frame,
        std::uint64_t generation, const reticle_policy::Target& target) noexcept
    {
        auto& s = state();
        if (!s.installed || !frame.current()) return;
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* root = player ? s.firstPerson(player, true) : nullptr;
        const auto skeletonWitness = reinterpret_cast<std::uintptr_t>(root);
        if (s.selectedGeneration != generation || s.selectedSkeleton != skeletonWitness) {
            s.selectedReticle = root ? selectReticle(root) : 0;
            s.selectedGeneration = generation;
            s.selectedSkeleton = skeletonWitness;
            logger::info("Corrected reticle selection generation={} candidate={}", generation, s.selectedReticle != 0);
            if (s.selectedReticle) s.stage.store(Stage::AwaitingPass, std::memory_order_relaxed);
        }
        std::unique_lock lock(s.sampleMutex, std::try_to_lock);
        if (!lock.owns_lock() || !root || !s.selectedReticle || !frame.current()) return;
        s.sample = { target, generation, frame.epoch(),
            GetTickCount64(), skeletonWitness, s.selectedReticle };
        s.renderWitness.store(s.selectedReticle,std::memory_order_relaxed);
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
        if ((stage != s.lastReported || s.selectedReticle) && now - s.lastReportTime >= 5000) {
            logger::info("Corrected reticle stage={} generation={} hookThreads={} reticlePasses={} selectedPasses={} effectPasses={} draws={} packetReroutes={} lastRejectedShader=0x{:X}.",
                stageName(stage), s.selectedGeneration, s.hookThreads.load(std::memory_order_relaxed),
                s.reticlePasses.load(std::memory_order_relaxed), s.selectedPasses.load(std::memory_order_relaxed),
                s.effectPasses.load(std::memory_order_relaxed), s.draws.load(std::memory_order_relaxed),
                s.packetReroutes.load(std::memory_order_relaxed), s.rejectedShaderVtable.load(std::memory_order_relaxed));
            s.lastReported = stage; s.lastReportTime = now;
        }
    }
}
