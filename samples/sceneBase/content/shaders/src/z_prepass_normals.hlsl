// Copyright 2026 N-GINN LLC. All rights reserved.

#include "common_types.hlsli"
#include "shader_defines.h"

struct PrepassVertex
{
    float3 position : POSITION;
    float3 normal : NORMAL;
};

struct SkinnedPrepassVertex
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float4 boneWeights : BLENDWEIGHT;
    uint4 boneIndices : BLENDINDICES;
};

struct PrepassVertexOutput
{
    precise float4 position : SV_Position;
    nointerpolation uint4 uid : TEXCOORD0;
    float3 viewNormal : TEXCOORD1;
};

GLOBAL_CBUFFER(SceneBuffer) : register(b0)
{
    float4x4 vp;
    float4x4 prepassView;
    float4 instanceBaseID;
    matrix BonesTransforms[NAU_MAX_SKINNING_BONES_COUNT];
    matrix BonesNormalTransforms[NAU_MAX_SKINNING_BONES_COUNT];
};

StructuredBuffer<InstanceData> instanceBuffer : register(t0);

PrepassVertexOutput zprepassInstancedVSMain(PrepassVertex input, uint instID : SV_InstanceID)
{
    PrepassVertexOutput output;

    const uint instIdx = instanceBaseID.x + instID;
    output.uid = instanceBuffer[instIdx].uid;
    output.position = mul(mul(vp, instanceBuffer[instIdx].worldMatrix), float4(input.position, 1.0f));
    float3 worldNormal = mul((float3x3)instanceBuffer[instIdx].normalMatrix, input.normal);
    output.viewNormal = normalize(mul((float3x3)prepassView, worldNormal));

    return output;
}

PrepassVertexOutput zprepassSkinnedVSMain(SkinnedPrepassVertex input, uint instID : SV_InstanceID)
{
    PrepassVertexOutput output;

    const uint instIdx = instanceBaseID.x + instID;
    output.uid = instanceBuffer[instIdx].uid;

    float4 skinnedPos = float4(0.0, 0.0, 0.0, 0.0);
    float3 skinnedNormal = float3(0.0, 0.0, 0.0);

    [unroll]
    for (int i = 0; i < 4; i++)
    {
        const uint boneIndex = input.boneIndices[i];
        if (boneIndex < NAU_MAX_SKINNING_BONES_COUNT)
        {
            skinnedPos += input.boneWeights[i] * mul(BonesTransforms[boneIndex], float4(input.position, 1.0));
            skinnedNormal += input.boneWeights[i] * mul((float3x3)BonesNormalTransforms[boneIndex], input.normal);
        }
    }

    output.position = mul(vp, skinnedPos);
    output.viewNormal = normalize(mul((float3x3)prepassView, skinnedNormal));

    return output;
}

struct PsOutputZPrepass
{
    uint4 uid : SV_Target0;
    float2 normal : SV_Target1;
};

PsOutputZPrepass zprepassNormalsPSMain(PrepassVertexOutput input)
{
    PsOutputZPrepass output;
    output.uid = input.uid;
    float3 normal = normalize(input.viewNormal);
    float lengthSquared = dot(normal.xy, normal.xy);
    // Both poles must stay finite, including the back-facing (0, 0, -1) normal.
    float2 direction = lengthSquared > 0.0 ? normal.xy * rsqrt(lengthSquared) : float2(1.0, 0.0);
    output.normal = direction * sqrt(saturate(0.5 - normal.z * 0.5)) * 0.5 + 0.5;
    return output;
}
