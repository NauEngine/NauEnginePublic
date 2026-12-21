// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

cbuffer PlasmaParams : register(b0)
{
    uint phase;
    uint width;
    uint height;
    uint waves;
};

RWTexture2D<unorm float4> output : register(u0);

[RootSignature("RootConstants(num32BitConstants=4, b0), DescriptorTable(UAV(u0))")]
[numthreads(8, 8, 1)]
void GeneratePlasma(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= width || id.y >= height)
    {
        return;
    }

    const float twoPi = 6.28318530718;
    const float t = (float)(phase % 120) * (twoPi / 120.0);
    const float2 uv = float2((float)id.x / (float)width, (float)id.y / (float)height);

    float3 sum = 0.0;
    for (uint i = 0; i < waves; ++i)
    {
        const float frequency = 1.0 + (float)(i % 7) * 0.35;
        const float angle = (float)i * 2.39996323;
        const float w = twoPi * frequency * dot(uv, float2(cos(angle), sin(angle)));
        sum += float3(sin(w + t), sin(1.3 * w + 2.0 * t), sin(0.7 * w - t));
    }

    const float3 color = 0.5 + 0.5 * sin(sum * (3.0 / sqrt((float)max(waves, 1u))));
    output[id.xy] = float4(color, 1.0);
}
