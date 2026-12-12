// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include <cstring>

#include "nau/3d/dag_drv3d.h"
#include "nau/diag/logging.h"
#include "render/daBfg/bfg.h"
#include "render_window_impl.h"

namespace nau::render
{
#if defined(NAU_ENABLE_MGPU)
    namespace
    {
        void copyText(char* destination, const size_t capacity, const char* source)
        {
            std::strncpy(destination, source != nullptr ? source : "", capacity - 1);
            destination[capacity - 1] = '\0';
        }
    }  // namespace
#endif

    void RenderWindowImpl::createMgpuNodes()
    {
#if defined(NAU_ENABLE_MGPU)
        // The node has its own handle and does not belong to a render stage, so disabling a stage does not remove it.
        // While the Mgpu path is switched off the node returns at once.
        m_mgpuNode = dabfg::register_node(nau::utils::format("{}_{}", "mgpu_transfer", m_swapchain).c_str(), DABFG_PP_NODE_SRC, [this](dabfg::Registry registry)
        {
            registry.orderMeAfter(nau::utils::format("{}_{}", "post_fx_nodes", m_swapchain).c_str());
            registry.executionHas(dabfg::SideEffects::External);

            return [this]()
            {
                updateMgpuTransfer();
            };
        });
#endif
    }

#if defined(NAU_ENABLE_MGPU)

    void RenderWindowImpl::releaseMgpuTransfer()
    {
        m_mgpuTransfer.bridge.shutdown();
        m_mgpuTransfer.targetTexture.close();
        m_mgpuTransfer.stagingTexture.close();
        m_mgpuTransfer.initAttempted = false;
        m_mgpuTransfer.hasImage = false;
        m_mgpuTransfer.frameCounter = 0;
        m_mgpuTransfer.reportedFailures = 0;
        m_mgpuTransfer.imagesSinceReport = 0;
        m_mgpuTransfer.imagesPerSecond = 0;
    }

    void RenderWindowImpl::publishMgpuStatus() const
    {
        const MgpuTransferState& state = m_mgpuTransfer;
        const nau::mgpu::bridge::TransferStats& stats = state.bridge.stats();

        nau::mgpu::bridge::Status status;
        status.ready = state.bridge.isReady();
        copyText(status.primaryAdapter, sizeof(status.primaryAdapter), state.bridge.primaryAdapterName());
        copyText(status.secondaryAdapter, sizeof(status.secondaryAdapter), state.bridge.secondaryAdapterName());
        copyText(status.lastError, sizeof(status.lastError), state.bridge.lastError());
        status.imagesPerSecond = state.imagesPerSecond;
        status.latencyMs = stats.lastLatencyMs;
        status.imagesOk = stats.imagesOk;
        status.imagesFailed = stats.imagesFailed;
        nau::mgpu::bridge::publishStatus(status);
    }

    void RenderWindowImpl::uploadMgpuImage()
    {
        MgpuTransferState& state = m_mgpuTransfer;
        const nau::mgpu::bridge::TransferInfo& info = state.bridge.info();

        if (!state.stagingTexture)
        {
            state.stagingTexture = dag::create_tex(nullptr, static_cast<int>(info.width), static_cast<int>(info.height), TEXFMT_R8G8B8A8 | TEXCF_SYSMEM | TEXCF_DYNAMIC | TEXCF_READABLE | TEXCF_LINEAR_LAYOUT, 1, "mgpu_transfer_staging");
        }
        if (!state.targetTexture)
        {
            state.targetTexture = dag::create_tex(nullptr, static_cast<int>(info.width), static_cast<int>(info.height), TEXFMT_R8G8B8A8 | TEXCF_UPDATE_DESTINATION, 1, "mgpu_transfer_tex");
        }

        if (!state.stagingTexture || !state.targetTexture)
        {
            NAU_LOG_ERROR("mgpu transfer: could not create the textures of the engine");
            return;
        }

        void* locked = nullptr;
        int stride = 0;
        if (!state.stagingTexture.get()->lockimg(&locked, stride, 0, TEXLOCK_WRITE | TEXLOCK_RAWDATA))
        {
            NAU_LOG_ERROR("mgpu transfer: could not lock the staging texture");
            return;
        }

        const uint8_t* source = static_cast<const uint8_t*>(state.bridge.pixels());
        uint8_t* destination = static_cast<uint8_t*>(locked);
        for (uint32_t y = 0; y < info.height; ++y)
        {
            std::memcpy(destination + static_cast<size_t>(y) * stride, source + static_cast<size_t>(y) * info.rowPitch, info.rowPitch);
        }
        state.stagingTexture.get()->unlockimg();

        if (!state.targetTexture.get()->update(state.stagingTexture.get()))
        {
            NAU_LOG_ERROR("mgpu transfer: could not update the display texture");
            return;
        }
        state.hasImage = true;
    }

    void RenderWindowImpl::updateMgpuTransfer()
    {
        MgpuTransferState& state = m_mgpuTransfer;

        if (!nau::mgpu::bridge::isEnabled())
        {
            if (state.initAttempted)
            {
                releaseMgpuTransfer();
                publishMgpuStatus();
                NAU_LOG_INFO("mgpu transfer: switched off, only the scene is shown");
            }
            return;
        }

        if (!state.initAttempted)
        {
            state.initAttempted = true;
            state.lastReport = std::chrono::steady_clock::now();

            if (state.bridge.initialize(static_cast<ID3D12Device*>(d3d::get_device())))
            {
                NAU_LOG_INFO("mgpu transfer: ready, primary adapter '{}', secondary adapter '{}'", state.bridge.primaryAdapterName(), state.bridge.secondaryAdapterName());
            }
            else
            {
                NAU_LOG_WARNING("mgpu transfer: not available, only the scene is shown: {}", state.bridge.lastError());
            }
            publishMgpuStatus();
        }

        if (!state.bridge.isReady())
        {
            return;
        }

        const uint32_t frame = state.frameCounter++;
        if (state.bridge.pump(frame))
        {
            uploadMgpuImage();
            ++state.imagesSinceReport;
        }

        const nau::mgpu::bridge::TransferStats& stats = state.bridge.stats();
        if (stats.imagesFailed != state.reportedFailures)
        {
            NAU_LOG_ERROR("mgpu transfer: {} image(s) failed: {} (received {:016x}, produced {:016x})", stats.imagesFailed - state.reportedFailures, state.bridge.lastError(), state.bridge.info().checksum, state.bridge.info().expectedChecksum);
            state.reportedFailures = stats.imagesFailed;
        }
        if (!state.bridge.isReady())
        {
            state.hasImage = false;
            publishMgpuStatus();
            return;
        }

        // The scene and the image of the secondary adapter take turns on screen. A scene frame leaves the back buffer
        // as it is, an image frame covers it with the newest image.
        const bool imageFrame = (frame / MGPU_ALTERNATE_PERIOD_FRAMES) % 2 == 1;
        if (imageFrame && state.hasImage)
        {
            if (!d3d::stretch_rect(state.targetTexture.get(), d3d::get_back_buffer_rt(m_swapchain)))
            {
                NAU_LOG_ERROR("mgpu transfer: could not copy the image to the back buffer");
            }
        }

        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        const float elapsed = std::chrono::duration<float>(now - state.lastReport).count();
        if (elapsed >= MGPU_REPORT_PERIOD_SECONDS)
        {
            state.imagesPerSecond = static_cast<float>(state.imagesSinceReport) / elapsed;
            state.imagesSinceReport = 0;
            state.lastReport = now;
            publishMgpuStatus();

            NAU_LOG_INFO("mgpu transfer: {:.1f} images per second from '{}', latency {:.1f} ms, {} ok, {} failed", state.imagesPerSecond, state.bridge.secondaryAdapterName(), stats.lastLatencyMs, stats.imagesOk, stats.imagesFailed);
        }
    }

#endif
}  // namespace nau::render
