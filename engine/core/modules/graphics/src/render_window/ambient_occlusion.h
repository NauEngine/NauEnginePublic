// ambient_occlusion.h
//
// Copyright 2026 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once

#include "graphics_assets/material_asset.h"
#include "nau/render/render_window.h"
#include "ssao_transfer.h"

namespace nau::render
{
    /** @brief Half-resolution SSAO for the main camera. */
    class AmbientOcclusion final : public DeviceResetEventHandler
    {
    public:
        AmbientOcclusion() = default;
        AmbientOcclusion(const AmbientOcclusion&) = delete;
        AmbientOcclusion(AmbientOcclusion&&) = delete;
        AmbientOcclusion& operator=(const AmbientOcclusion&) = delete;
        AmbientOcclusion& operator=(AmbientOcclusion&&) = delete;
        ~AmbientOcclusion() override;

        /** @brief Returns whether the project enables SSAO at startup. */
        static bool isRequested();

        /** @brief Returns the configured display mode, defaulting to lighting. */
        static AmbientOcclusionMode getInitialMode();

        /**
         * @brief Loads SSAO materials and validates their pipelines before binding resources.
         * @return An error if the main view cannot render SSAO.
         */
        async::Task<> loadAssets();

        /**
         * @brief Downsamples the current frame's depth and optionally queues it for transfer.
         * @param projection Reversed-Z projection of the main camera.
         * @param depth Full-resolution depth texture, valid through the debug pass.
         * @param mode Display mode for this frame.
         */
        void prepare(const math::Matrix4& projection, BaseTexture& depth, AmbientOcclusionMode mode);

        /**
         * @brief Resolves SSAO for deferred lighting and applies the available depth-aware filter.
         * @return True only when this frame uses a secondary GPU result.
         */
        bool resolve();

        /** @brief Displays the reconstructed AO map in the supplied render target. */
        void drawDebug(BaseTexture& target);

        /** @brief Returns whether a valid AO map should replace the lit view. */
        bool isDebugView() const;

        /** @brief Discards the current frame's depth reference and result validity. */
        void invalidate();

        /** @brief Binds the clamp sampler to each deferred lighting pipeline. */
        void configureResolveSampler(MaterialAssetView& material) const;

        /**
         * @brief Binds SSAO inputs and disables their contribution if no result is available.
         * @param fallbackAo Placeholder texture for the AO slot.
         * @param fallbackDepth Placeholder texture for the depth slot.
         */
        void bindResolveInputs(BaseTexture& fallbackAo, BaseTexture& fallbackDepth) const;

    private:
#if defined(NAU_ENABLE_MGPU)
        void disableTransfer(const char* reason);
#endif
        void preRecovery() override;
        void recovery() override;
        bool prepareTargets(BaseTexture& depth);
        void releaseTargets();
        void draw(BaseTexture& target, MaterialAssetView& material, const char* pipeline, BaseTexture& depth, BaseTexture* source = nullptr);

#if defined(NAU_ENABLE_MGPU)
        ShaderAssetView::Ptr m_computeShader;
        eastl::unique_ptr<ISsaoTransfer> m_transfer;
        bool m_transferFailed = false;
#endif
        bool m_blurAvailable = false;
        bool m_registered = false;
        bool m_recovering = false;
        MaterialAssetView::Ptr m_rawMaterial;
        MaterialAssetView::Ptr m_postMaterial;
        d3d::SamplerHandle m_linearClamp = {};
        BaseTexture* m_fullDepth = nullptr;
        BaseTexture* m_halfDepth = nullptr;
        BaseTexture* m_result = nullptr;
        BaseTexture* m_blurredResult = nullptr;
        math::Matrix4 m_projection;
        math::Matrix4 m_inverseProjection;
        uint32_t m_width = 0;
        uint32_t m_height = 0;
        AmbientOcclusionMode m_mode = AmbientOcclusionMode::off;
        bool m_valid = false;
    };
}  // namespace nau::render
