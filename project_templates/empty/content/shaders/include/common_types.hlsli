// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

struct InstanceData
{
    float4x4 worldMatrix;
    float4x4 normalMatrix;
    uint4 uid;
    uint isHighlighted;
    uint3 dummy;
};

struct PixelData
{
    uint4 uid;
    float depth;
};

/// Computes the same clip position for the depth prepass and the G-buffer.
float4 transformStaticPosition(float3 position, float4x4 world, float4x4 viewProjection)
{
    precise float4 worldPosition = mul(world, float4(position, 1.0f));
    precise float4 clipPosition = mul(viewProjection, worldPosition);
    return clipPosition;
}
