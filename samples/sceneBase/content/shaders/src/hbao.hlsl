// Copyright 2026 N-GINN LLC. All rights reserved.
#include "hbao_common.hlsli"

// The GPU1 compute pass binds an R8_UNORM UAV at u0.
RWTexture2D<float> hbaoOutput : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 dispatchId : SV_DispatchThreadID)
{
    if (any(dispatchId.xy >= uint2(aoSizes.xy)))
    {
        return;
    }

    hbaoOutput[dispatchId.xy] = computeHbao(dispatchId.xy);
}

float PSMain(float4 position : SV_Position) : SV_Target
{
    return computeHbao(uint2(position.xy));
}
