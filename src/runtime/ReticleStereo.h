#pragma once
#include "runtime/ReticlePolicy.h"
#include <DirectXMath.h>
#include <cmath>

namespace rock_emitters::reticle_stereo {
    // Native projection records operate in their corresponding floating-origin
    // frame. Recover each eye independently; never use one eye for both slots.
    inline bool recoverEye(const DirectX::XMFLOAT4X4& matrix,
        const DirectX::XMFLOAT4& origin, reticle_policy::Vec3& eye) noexcept {
        using namespace DirectX;
        eye={};
        for(const auto& row:matrix.m)for(float value:row)
            if(!std::isfinite(value)||std::abs(value)>1.0e8f)return false;
        if(!std::isfinite(origin.x)||!std::isfinite(origin.y)||!std::isfinite(origin.z))return false;
        XMVECTOR determinant{};
        const auto inverse=XMMatrixInverse(&determinant,XMLoadFloat4x4(&matrix));
        if(!std::isfinite(XMVectorGetX(determinant))||std::abs(XMVectorGetX(determinant))<1.0e-9f)return false;
        const auto homogeneous=XMVector4Transform(XMVectorSet(0,0,1,0),inverse);
        const float w=XMVectorGetW(homogeneous);
        if(!std::isfinite(w)||std::abs(w)<1.0e-8f)return false;
        eye={XMVectorGetX(homogeneous)/w+origin.x,XMVectorGetY(homogeneous)/w+origin.y,XMVectorGetZ(homogeneous)/w+origin.z};
        return std::isfinite(eye.x)&&std::isfinite(eye.y)&&std::isfinite(eye.z);
    }
}
