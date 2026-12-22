// Copyright 2026 N-GINN LLC. All rights reserved.
// Fourteen-sample SSAO following Bogdanov M.K.'s Shaders/Common/Ssao.hlsl.
#include "ssao_common.hlsli"

static const float RADIUS = 0.5;
static const float FADE_START = 0.2;
static const float FADE_END = 1.0;
static const float SURFACE_EPSILON = 0.05;

static const float3 SAMPLE_DIRECTIONS[14] = {
    float3(1, 1, 1), float3(-1, -1, -1), float3(-1, 1, 1), float3(1, -1, -1),
    float3(1, 1, -1), float3(-1, -1, 1), float3(-1, 1, -1), float3(1, -1, 1),
    float3(-1, 0, 0), float3(1, 0, 0), float3(0, -1, 0), float3(0, 1, 0),
    float3(0, 0, -1), float3(0, 0, 1)
};

float evaluateSsao(float2 position)
{
    float2 centerUv = position / aoSizes.xy;
    int2 pixel = min(int2(centerUv * aoSizes.zw), int2(aoSizes.zw)-1);
    float depth = depthAtPixel(pixel);
    if (depth <= 0.0)
    {
        return 1.0;
    }
    uint width, height;
    aoDepth.GetDimensions(width, height);
    float2 size = float2(width, height);
    float3 center = reconstructViewPosition(centerUv, depth);
    float3 normal = reconstructNormal(pixel);
    float3 random = randomDirection(uint2(pixel));
    float occlusion = 0.0;
    [unroll]
    for (uint index = 0; index < 14; ++index)
    {
        float sampleLength = 0.25 + 0.75 * float(aoHash(index + 17u) & 65535u) / 65535.0;
        float3 offset = reflect(normalize(SAMPLE_DIRECTIONS[index]), random) * sampleLength;
        offset *= dot(offset, normal) >= 0.0 ? 1.0 : -1.0;
        float3 samplePoint = center + RADIUS * offset;
        float4 projected = mul(aoProjection, float4(samplePoint, 1.0));
        // Reject samples behind the eye, before the near plane, or outside the image.
        if (projected.w <= 0.0 || projected.z < 0.0 || projected.z > projected.w)
        {
            continue;
        }
        float2 uv = projected.xy / projected.w * float2(0.5, -0.5) + 0.5;
        if (any(uv < 0.0) || any(uv >= 1.0))
        {
            continue;
        }
        int2 neighbor = int2(uv * size);
        float neighborDepth = depthAtPixel(neighbor);
        if (neighborDepth <= 0.0)
        {
            continue;
        }
        // Reconstruct at the actual sampled pixel center to avoid planar self-occlusion.
        float3 occluder = reconstructViewPosition((float2(neighbor) + 0.5) / size, neighborDepth);
        float3 delta = occluder - center;
        float distanceSquared = dot(delta, delta);
        // Reject the receiver's plane, including when it is tilted away from the eye.
        // A camera-Z test loses the farther face of a concave corner.
        float surfaceDistance = dot(normal, delta);
        if (surfaceDistance > SURFACE_EPSILON && distanceSquared > 1e-8)
        {
            float distance = sqrt(distanceSquared);
            float fade = saturate((FADE_END - distance) / max(FADE_END - FADE_START, 1e-5));
            occlusion += surfaceDistance / distance * fade;
        }
    }
    return pow(saturate(1.0 - occlusion / 14.0), 6.0);
}

float PSMain(float4 position : SV_Position) : SV_Target
{
    return evaluateSsao(position.xy);
}

RWTexture2D<unorm float> aoOutput : register(u0);

[RootSignature("RootConstants(num32BitConstants=40, b0), DescriptorTable(SRV(t1), UAV(u0))")]
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (all(id.xy < uint2(aoSizes.xy)))
    {
        aoOutput[id.xy] = evaluateSsao(float2(id.xy) + 0.5);
    }
}
