#pragma once

#include "runtime/ReticleMeshReadback.h"
#include "runtime/ReticleQualification.h"
#include <cmath>

namespace rock_emitters
{
    // Test the alpha of the actual GPU texture (including BC compression).
    // This never renders into the scene or changes any native material.
    class ReticleLensProbe
    {
        template<class T> using ComPtr=Microsoft::WRL::ComPtr<T>;
        ComPtr<ID3D11ComputeShader> _shader;
        ComPtr<ID3D11Buffer> _coordinates, _result;
        ComPtr<ID3D11UnorderedAccessView> _resultView;
        ComPtr<ID3D11SamplerState> _sampler;
    public:
        inline static constexpr char source[]=R"(
Texture2D<float4> lens : register(t0);
SamplerState lensSampler : register(s0);
RWStructuredBuffer<float> result : register(u0);
cbuffer Probes : register(b0) { float4 uv[32]; float4 options; };
[numthreads(1,1,1)] void CSMain() {
    float maximum=0;
    for (uint i=0;i<(uint)options.x;++i) {
        float alpha=lens.SampleLevel(lensSampler,uv[i].xy,0).a;
        if (!isfinite(alpha) || alpha<0 || alpha>1) { result[0]=2; return; }
        maximum=max(maximum,alpha);
    }
    result[0]=maximum;
}
)";
        bool initialize(ID3D11Device* device, const void* code, std::size_t bytes)
        {
            if (FAILED(device->CreateComputeShader(code,bytes,nullptr,_shader.ReleaseAndGetAddressOf()))) return false;
            D3D11_BUFFER_DESC buffer{};
            buffer.ByteWidth=33*16;buffer.Usage=D3D11_USAGE_DEFAULT;buffer.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(device->CreateBuffer(&buffer,nullptr,_coordinates.ReleaseAndGetAddressOf()))) return false;
            buffer.ByteWidth=4;buffer.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
            buffer.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;buffer.StructureByteStride=4;
            if (FAILED(device->CreateBuffer(&buffer,nullptr,_result.ReleaseAndGetAddressOf()))) return false;
            D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
            view.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;view.Buffer.NumElements=1;
            if (FAILED(device->CreateUnorderedAccessView(_result.Get(),&view,_resultView.ReleaseAndGetAddressOf()))) return false;
            D3D11_SAMPLER_DESC sampler{};
            sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
            sampler.MaxLOD=D3D11_FLOAT32_MAX;
            return SUCCEEDED(device->CreateSamplerState(&sampler,_sampler.ReleaseAndGetAddressOf()));
        }
        bool begin(ID3D11Device* device, ID3D11DeviceContext* context,
            ID3D11ShaderResourceView* lens, const reticle_qualification::Frame& frame,
            ReticleMeshReadback& readback)
        {
            if (!lens || !frame.lensSamples || frame.lensSamples>frame.lensUv.size()) return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{};lens->GetDesc(&desc);
            if (desc.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D) return false;
            std::array<std::array<float,4>,33> values{};
            for (std::size_t i=0;i<frame.lensSamples;++i) {values[i][0]=frame.lensUv[i][0];values[i][1]=frame.lensUv[i][1];}
            values[32][0]=static_cast<float>(frame.lensSamples);
            context->UpdateSubresource(_coordinates.Get(),0,nullptr,values.data(),0,0);
            ComPtr<ID3D11ComputeShader> shader;
            std::array<ID3D11ClassInstance*,256> classes{};UINT classCount=UINT(classes.size());
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11ShaderResourceView> resource;
            ComPtr<ID3D11UnorderedAccessView> output;
            ComPtr<ID3D11SamplerState> sampler;
            context->CSGetShader(shader.GetAddressOf(),classes.data(),&classCount);
            context->CSGetConstantBuffers(0,1,constants.GetAddressOf());
            context->CSGetShaderResources(0,1,resource.GetAddressOf());
            context->CSGetUnorderedAccessViews(0,1,output.GetAddressOf());
            context->CSGetSamplers(0,1,sampler.GetAddressOf());
            context->CSSetShader(_shader.Get(),nullptr,0);
            context->CSSetConstantBuffers(0,1,_coordinates.GetAddressOf());
            context->CSSetShaderResources(0,1,&lens);
            context->CSSetUnorderedAccessViews(0,1,_resultView.GetAddressOf(),nullptr);
            context->CSSetSamplers(0,1,_sampler.GetAddressOf());
            context->Dispatch(1,1,1);
            ID3D11UnorderedAccessView* empty{};
            context->CSSetUnorderedAccessViews(0,1,&empty,nullptr);
            context->CSSetShader(shader.Get(),classes.data(),classCount);
            for (UINT i=0;i<classCount;++i) if (classes[i]) classes[i]->Release();
            context->CSSetConstantBuffers(0,1,constants.GetAddressOf());
            context->CSSetShaderResources(0,1,resource.GetAddressOf());
            context->CSSetUnorderedAccessViews(0,1,output.GetAddressOf(),nullptr);
            context->CSSetSamplers(0,1,sampler.GetAddressOf());
            return readback.begin(device,context,_result.Get(),0,4);
        }
        static bool transmissive(float textureAlpha, float materialAlpha) noexcept
        {
            return std::isfinite(textureAlpha) && textureAlpha>=0 && textureAlpha<=1 &&
                std::isfinite(materialAlpha) && materialAlpha>=0 && materialAlpha<=1 &&
                textureAlpha*materialAlpha<.95f;
        }
    };
}
