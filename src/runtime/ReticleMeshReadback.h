#pragma once

#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstddef>

namespace rock_emitters
{
    // One bounded asynchronous copy. Poll never flushes or waits for the GPU.
    // Only COM resources are retained; no engine object or mapped pointer is.
    class ReticleMeshReadback
    {
    public:
        static constexpr UINT maximumBytes = 1024 * 1024;
        enum class Poll { Pending, Ready, Failed };
        bool begin(ID3D11Device* device, ID3D11DeviceContext* context,
            ID3D11Buffer* source, UINT offset, UINT bytes)
        {
            if (!source || !bytes || bytes > maximumBytes) return false;
            D3D11_BUFFER_DESC original{};
            source->GetDesc(&original);
            // Snapshot the already-bound native buffer. A dynamic allocation
            // is valid too; usage is not evidence of skinned/deforming geometry.
            if (offset > original.ByteWidth || bytes > original.ByteWidth-offset) return false;
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth=bytes; desc.Usage=D3D11_USAGE_STAGING;
            desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateBuffer(&desc,nullptr,_buffer.ReleaseAndGetAddressOf()))) return false;
            D3D11_BOX box{offset,0,0,offset+bytes,1,1};
            context->CopySubresourceRegion(_buffer.Get(),0,0,0,0,source,0,&box);
            return true;
        }
        template<class Inspect> Poll inspect(ID3D11DeviceContext* context, Inspect&& inspect)
        {
            if (!_buffer) return Poll::Failed;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const auto hr=context->Map(_buffer.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);
            if (hr==DXGI_ERROR_WAS_STILL_DRAWING) return Poll::Pending;
            if (FAILED(hr)) return Poll::Failed;
            struct Unmap { ID3D11DeviceContext* context; ID3D11Buffer* buffer;
                ~Unmap() { context->Unmap(buffer,0); } } unmap{context,_buffer.Get()};
            return inspect(static_cast<const std::byte*>(mapped.pData)) ? Poll::Ready : Poll::Failed;
        }
        void reset() noexcept { _buffer.Reset(); }
    private:
        Microsoft::WRL::ComPtr<ID3D11Buffer> _buffer;
    };
}
