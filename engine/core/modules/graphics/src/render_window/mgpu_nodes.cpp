// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#if defined(NAU_ENABLE_MGPU)

#include <atomic>

#include "nau/render/mgpu_transfer_stage.h"
#include "render_window_impl.h"

namespace nau::render
{
    namespace
    {
        std::atomic<MgpuTransferStageFactory> g_stageFactory{nullptr};
    }

    void setMgpuTransferStageFactory(MgpuTransferStageFactory factory)
    {
        g_stageFactory.store(factory);
    }

    void RenderWindowImpl::createMgpuNodes()
    {
        const MgpuTransferStageFactory factory = g_stageFactory.load();
        if (m_swapchain != DEFAULT_SWAPID || !factory)
        {
            return;
        }

        const auto stage = eastl::make_shared<MgpuTransferStage>(factory());
        m_mgpuNode = dabfg::register_node(m_mainPass.name("mgpu_transfer").c_str(), DABFG_PP_NODE_SRC,
            [this, stage](dabfg::Registry registry)
        {
            registry.orderMeAfter(m_mainPass.name("post_fx_nodes").c_str());
            registry.orderMeAfter(m_mainPass.name("debug_render").c_str());
            registry.orderMeAfter(m_mainPass.name("draw_outline").c_str());
            registry.orderMeAfter(m_mainPass.name("composite_preview").c_str());
            registry.orderMeBefore(m_mainPass.name("nau_gui").c_str());
            registry.orderMeBefore(m_mainPass.name("debug_gui").c_str());
            registry.executionHas(dabfg::SideEffects::External);

            return [this, stage]
            {
                if (BaseTexture* backBuffer = d3d::get_back_buffer_rt(m_swapchain))
                {
                    (*stage)(*backBuffer);
                }
            };
        });
    }
}

#endif
