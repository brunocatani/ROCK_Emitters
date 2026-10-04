#pragma once

namespace rock_emitters::reticle_shaders
{
    inline constexpr char source[] = R"(
cbuffer Optic : register(b0) {
    row_major float4x4 localToWorld;
    row_major float4x4 viewProjection[2];
    float4 originAdjust[2];
    float4 eye[2];
    float4 aimForward[2];
    float4 aimRight[2];
    float4 aimUp[2];
    float4 depthPlane;
    float4 depthRange;
    float4 tint;
    float4 uvTransform;
};
Texture2D reticle : register(t0);
SamplerState reticleSampler : register(s0);
struct VertexInput {
    float4 position : POSITION;
    uint instance : SV_InstanceID;
};
struct PixelInput {
    float4 position : SV_POSITION;
    float3 world : TEXCOORD0;
    nointerpolation uint eyeIndex : TEXCOORD1;
    float edge : SV_ClipDistance0;
};
PixelInput VSMain(VertexInput input) {
    PixelInput output;
    uint e = input.instance & 1;
    float4 world = mul(float4(input.position.xyz, 1), localToWorld);
    float4 clipPos = mul(float4(world.xyz - originAdjust[e].xyz, 1), viewProjection[e]);
    output.world = world.xyz;
    output.eyeIndex = e;
    output.edge = min(clipPos.w, e == 0 ? clipPos.w - clipPos.x : clipPos.w + clipPos.x);
    output.position = clipPos;
    output.position.x = clipPos.x * 0.5 + (e == 0 ? -0.5 : 0.5) * clipPos.w;
    return output;
}
struct PixelOutput { float4 color : SV_TARGET; float depth : SV_DEPTH; };
PixelOutput PSMain(PixelInput input) {
    uint e = input.eyeIndex;
    clip(eye[e].w - 0.5);
    float3 ray = input.world - eye[e].xyz;
    float forwardDistance = dot(ray, aimForward[e].xyz);
    clip(forwardDistance - 0.000001);
    float2 uv = float2(dot(ray, aimRight[e].xyz) / aimRight[e].w, -dot(ray, aimUp[e].xyz));
    uv = 0.5 + uv / (forwardDistance * aimForward[e].w * 2);
    clip(min(min(uv.x, uv.y), min(1 - uv.x, 1 - uv.y)));
    float4 color = reticle.Sample(reticleSampler, uvTransform.xy+uv*uvTransform.zw) * tint;
    clip(color.a - max(0.001,depthRange.z));
    // The authored reticle plane lies beyond the tube's front aperture. Use
    // its depth along this eye ray so the entire housing can occlude the
    // symbol, while coverage still comes from the actual rear glass mesh.
    float planeDenominator = dot(ray, depthPlane.xyz);
    clip(planeDenominator - 0.000001);
    float t = (depthPlane.w - dot(eye[e].xyz, depthPlane.xyz)) / planeDenominator;
    clip(t);
    float3 depthPoint = eye[e].xyz + t * ray;
    float4 projected = mul(float4(depthPoint - originAdjust[e].xyz, 1), viewProjection[e]);
    clip(projected.w - 0.000001);
    PixelOutput output;
    output.color = color;
    float ndcDepth = projected.z / projected.w;
    clip(ndcDepth);
    clip(1 - ndcDepth);
    output.depth = depthRange.x + ndcDepth * depthRange.y;
    return output;
}
)";
}
