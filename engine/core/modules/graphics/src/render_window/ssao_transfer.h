// ssao_transfer.h
//
// Copyright 2026 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once

#if defined(NAU_ENABLE_MGPU)

#include "graphics_assets/shader_asset.h"

namespace nau::render
{
    /** @brief Runs SSAO on the secondary adapter. Only the render thread accesses the channel. */
    class ISsaoTransfer
    {
    public:
        virtual ~ISsaoTransfer() = default;

        /**
         * @brief Creates a transfer channel for one half-resolution SSAO target.
         * @param width AO width in pixels.
         * @param height AO height in pixels.
         * @param shader Compute shader with an embedded DX12 root signature.
         * @return A channel or an error if offload is unavailable.
         */
        static Result<eastl::unique_ptr<ISsaoTransfer>> create(uint32_t width, uint32_t height, const Shader& shader);

        /**
         * @brief Queues a depth copy and dispatches the newest completed input when the GPU is free.
         * @param depth Half-resolution reversed-Z depth.
         * @param projection Camera projection for this depth image.
         * @param inverseProjection Inverse of the same projection.
         * @return An error if the caller must stop using this channel.
         */
        virtual Result<> submit(BaseTexture& depth, const math::Matrix4& projection, const math::Matrix4& inverseProjection) = 0;

        /**
         * @brief Polls for a completed result without waiting for the secondary GPU.
         * @param target Persistent AO texture that retains the most recent result between frames.
         * @return True for a usable result, false for local rendering, or an error on transfer failure.
         */
        virtual Result<bool> receive(BaseTexture& target) = 0;
    };
}  // namespace nau::render

#endif
