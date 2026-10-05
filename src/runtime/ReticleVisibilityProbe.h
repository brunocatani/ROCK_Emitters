#pragma once

#include <array>
#include <algorithm>
#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>

namespace rock_emitters
{
    // Render-owner-only, bounded first-use analysis of the actual loaded SRV.
    // Retains COM resources and value settings, never engine objects. Polling
    // neither waits for nor flushes the GPU. Device/optic reset destroys it.
    class ReticleVisibilityProbe
    {
        template<class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    public:
        enum class Result { Pending, Original, Illuminate, Dot, Failed };
        using Key = std::array<float, 7>; // effective UV transform and material RGB

        Result update(ID3D11Device* device, ID3D11DeviceContext* context,
            ID3D11ShaderResourceView* source, ID3D11ComputeShader* shader,
            ID3D11Buffer* constants, ID3D11SamplerState* sampler, const Key& key)
        {
            // Complete the outstanding copy before reusing its storage, even
            // if an animated material has already changed again.
            if (_result == Result::Pending && _queued) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                const auto hr = context->Map(_readback.Get(), 0, D3D11_MAP_READ,
                    D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
                if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return Result::Pending;
                if (FAILED(hr)) _result = Result::Failed;
                else {
                    const auto* values = static_cast<const std::uint32_t*>(mapped.pData);
                    _peakAlpha = float(values[2]) / 65535.0f;
                    _result = values[0] == 0 ? Result::Dot :
                        (double(values[1]) < double(values[0]) * 0.25 || _peakAlpha < 0.35f ?
                            Result::Illuminate : Result::Original);
                    context->Unmap(_readback.Get(), 0);
                }
                _queued = false;
            }
            if (_seen && _source.Get() == source && _key == key) return _result;
            _seen = true; _source = source; _key = key; _peakAlpha = 1.0f;
            if (!source) return _result = Result::Dot;
            _result = Result::Failed;
            D3D11_SHADER_RESOURCE_VIEW_DESC view{};
            source->GetDesc(&view);
            if (view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return _result;
            ComPtr<ID3D11Resource> resource;
            ComPtr<ID3D11Texture2D> texture;
            source->GetResource(resource.GetAddressOf());
            if (!resource || FAILED(resource.As(&texture))) return _result;
            D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
            if (view.Texture2D.MostDetailedMip >= desc.MipLevels) return _result;
            const auto width = (std::max)(1u, desc.Width >> view.Texture2D.MostDetailedMip);
            const auto height = (std::max)(1u, desc.Height >> view.Texture2D.MostDetailedMip);
            // 4096^2 * 255 fits the unsigned coverage/brightness counters.
            if (width > 4096 || height > 4096 || !shader || !create(device)) return _result;
            {
                SavedCompute saved(context);
                const UINT zeros[4]{};
                context->ClearUnorderedAccessViewUint(_view.Get(), zeros);
                context->CSSetShader(shader, nullptr, 0);
                context->CSSetShaderResources(0, 1, &source);
                context->CSSetConstantBuffers(0, 1, &constants);
                context->CSSetSamplers(0, 1, &sampler);
                context->CSSetUnorderedAccessViews(0, 1, _view.GetAddressOf(), nullptr);
                context->Dispatch((width + 15) / 16, (height + 15) / 16, 1);
            }
            context->CopyResource(_readback.Get(), _output.Get());
            _queued = true;
            return _result = Result::Pending;
        }

        [[nodiscard]] float peakAlpha() const noexcept { return _peakAlpha; }

    private:
        struct SavedCompute
        {
            ID3D11DeviceContext* context;
            ComPtr<ID3D11ComputeShader> shader;
            ComPtr<ID3D11ShaderResourceView> source;
            ComPtr<ID3D11UnorderedAccessView> output;
            ComPtr<ID3D11Buffer> constants;
            ComPtr<ID3D11SamplerState> sampler;
            std::array<ID3D11ClassInstance*, 256> instances{};
            UINT count{ UINT(instances.size()) };
            explicit SavedCompute(ID3D11DeviceContext* value) : context(value)
            {
                context->CSGetShader(shader.GetAddressOf(), instances.data(), &count);
                context->CSGetShaderResources(0, 1, source.GetAddressOf());
                context->CSGetUnorderedAccessViews(0, 1, output.GetAddressOf());
                context->CSGetConstantBuffers(0, 1, constants.GetAddressOf());
                context->CSGetSamplers(0, 1, sampler.GetAddressOf());
            }
            ~SavedCompute()
            {
                context->CSSetUnorderedAccessViews(0, 1, output.GetAddressOf(), nullptr);
                context->CSSetShaderResources(0, 1, source.GetAddressOf());
                context->CSSetConstantBuffers(0, 1, constants.GetAddressOf());
                context->CSSetSamplers(0, 1, sampler.GetAddressOf());
                context->CSSetShader(shader.Get(), instances.data(), count);
                for (auto* instance : instances) if (instance) instance->Release();
            }
        };

        bool create(ID3D11Device* device)
        {
            if (_output && _view && _readback) return true;
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = 16; desc.StructureByteStride = 4;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            if (FAILED(device->CreateBuffer(&desc, nullptr, _output.ReleaseAndGetAddressOf())) ||
                FAILED(device->CreateUnorderedAccessView(_output.Get(), nullptr, _view.ReleaseAndGetAddressOf()))) return false;
            desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0;
            desc.MiscFlags = 0; desc.StructureByteStride = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            return SUCCEEDED(device->CreateBuffer(&desc, nullptr, _readback.ReleaseAndGetAddressOf()));
        }

        ComPtr<ID3D11ShaderResourceView> _source;
        ComPtr<ID3D11Buffer> _output, _readback;
        ComPtr<ID3D11UnorderedAccessView> _view;
        Key _key{};
        Result _result{ Result::Pending };
        float _peakAlpha{ 1.0f };
        bool _seen{}, _queued{};
    };
}
