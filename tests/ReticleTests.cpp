#include "runtime/ReticlePolicy.h"
#include "runtime/ReticleShaders.h"
#include "runtime/ReticleDrawHook.h"
#include "runtime/ReticleFramePublication.h"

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
    };
    static_assert(sizeof(Parameters) == 400);

    void shaderTests()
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

        const auto render = [&](float rightEyeX, float sceneDepth, bool hit, float minimumDepth = 0.0f, float maximumDepth = 1.0f) {
            Parameters parameters{};
            XMStoreFloat4x4(&parameters.model, XMMatrixIdentity());
            parameters.plane = { 0,1,0,11 }; parameters.tint = { 1,0,0,1 };
            parameters.depthRange = { minimumDepth, maximumDepth - minimumDepth, 0, 0 };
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
                parameters.forward[e] = { aim.forward.x,aim.forward.y,aim.forward.z,0.016f };
                parameters.right[e] = { aim.right.x,aim.right.y,aim.right.z,0 };
                parameters.up[e] = { aim.up.x,aim.up.y,aim.up.z,0 };
                const auto inverse = XMMatrixInverse(nullptr, XMLoadFloat4x4(&parameters.cameras[e]));
                const auto recovered = XMVector4Transform(XMVectorSet(0,0,1,0), inverse);
                expect(std::abs(XMVectorGetX(recovered) / XMVectorGetW(recovered) - eye.x) < 1e-4f, "recover eye from inverse perspective matrix");
            }
            context->UpdateSubresource(constants.Get(), 0, nullptr, &parameters, 0, 0);
            const float black[4]{};
            context->ClearRenderTargetView(target.Get(), black); context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH, sceneDepth, 0);
            context->DrawInstanced(6, 2, 0, 0);
            context->CopyResource(readback.Get(), output.Get());
            D3D11_MAPPED_SUBRESOURCE pixels{};
            require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &pixels), "read rendered eyes");
            std::array<unsigned, 2> counts{};
            for (unsigned y = 0; y < 256; ++y) for (unsigned x = 0; x < 512; ++x) {
                const auto* row = static_cast<const unsigned char*>(pixels.pData) + y * pixels.RowPitch;
                if (row[x * 4] != 0) ++counts[x / 256];
            }
            context->Unmap(readback.Get(), 0);
            return counts;
        };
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
    }
}

int main()
{
    try {
        publicationTests(); drawEntryTests(); geometryTests(); shaderTests();
        std::cout << "Reticle publication, draw-entry ABI, geometry and WARP rendering: " << checks << " checks passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
