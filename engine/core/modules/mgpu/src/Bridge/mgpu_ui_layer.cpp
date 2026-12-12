// Second-GPU renderer of the UI layer, see include/nau/mgpu/bridge/mgpu_ui_layer.h.
// The transfer (slots, shared heap, copy queue of GPU0) repeats the one of the shadow atlas (mgpu_shadows.cpp).
// No Nau headers here: the Mgpu headers below leak global `using namespace` directives and macros.

#include "nau/mgpu/bridge/mgpu_ui_layer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx12.h"

#include "nau/mgpu/Utils/d3dUtil.h"
#include "nau/mgpu/Utils/d3dx12.h"
#include "nau/mgpu/Graphics/GCommandList.h"
#include "nau/mgpu/Graphics/GCommandQueue.h"
#include "nau/mgpu/Graphics/GDescriptor.h"
#include "nau/mgpu/Graphics/GDescriptorHeap.h"
#include "nau/mgpu/Graphics/GDevice.h"
#include "nau/mgpu/Graphics/GResource.h"
#include "nau/mgpu/Common/GCrossAdapterResource.h"

#include "bridge_common.h"
#include "nau/gpu_profiler/d3d12_timestamp_source.h"
#include "ui_blur_shader.h"

namespace nau::mgpu::ui_layer
{
    namespace gfx = nau::PEPEngine::Graphics;

    namespace
    {
        constexpr uint32_t kSlotCount = SLOT_COUNT;

        // The copy into Nau's texture (DRV3D_COMMAND_D3D12_COPY_FROM_EXTERNAL_RESOURCE) needs exactly the format
        // drv3d_DX12 created that texture with: TEXFMT_R8G8B8A8 | TEXCF_RTARGET without sRGB flags is
        // R8G8B8A8_UNORM (checked: the driver refused R8G8B8A8_TYPELESS for it). UNORM: the UI is written without sRGB
        // conversion, as into Nau's ui_layer.
        constexpr DXGI_FORMAT kLayerFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        constexpr DXGI_FORMAT kLayerViewFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

        // Vertex/index buffers Dear ImGui's backend keeps in a ring. The bridge starts a layer only when GPU1 has
        // finished the previous one, so one is in flight at a time; three leave room.
        constexpr int kImGuiFramesInFlight = 3;
    }

    struct LayerRenderer::Impl
    {
        using Clock = std::chrono::steady_clock;

        enum class SlotState
        {
            Free,
            Rendering, // submitted to GPU1
            Drawn, // finished on GPU1, in the shared heap
            Transferring, // shared heap -> local memory of GPU0, on its copy queue
            Ready, // in local memory of GPU0, not handed out yet
            Handed // given to Nau, waits for release()
        };

        struct Slot
        {
            SlotState state = SlotState::Free;
            std::shared_ptr<GCrossAdapterResource> shared; // shared heap, placed resource on each GPU
            std::shared_ptr<gfx::GResource> local; // copy in local memory of GPU0, handed to Nau
            uint32_t width = 0;
            uint32_t height = 0;
            uint64_t fenceValue = 0; // graphics queue of GPU1
            uint64_t transferFenceValue = 0; // copy queue of GPU0
            uint64_t sequence = 0;
            uint64_t userToken = 0;
            bool blurred = false;
            Clock::time_point submitted;
            Clock::time_point drawn;
            float latencyMs = 0;
        };

        bool ready = false;
        std::string error;
        std::string primaryName;
        std::string secondaryName;

        std::shared_ptr<gfx::GDevice> primaryDevice; // GPU0, Nau's adapter
        std::shared_ptr<gfx::GDevice> secondaryDevice; // GPU1

        // QueueMode::Own / OwnHigh: queues of this bridge only. Empty with QueueMode::Shared (the devices' queues,
        // shared with the shadow and DOF bridges).
        QueueMode queueMode = QueueMode::Shared;
        std::shared_ptr<gfx::GCommandQueue> ownGraphics1;
        std::shared_ptr<gfx::GCommandQueue> ownCopy0;

        // The layer on GPU1. One is enough: the work of all slots is ordered on one queue.
        std::shared_ptr<gfx::GResource> layer;
        gfx::GDescriptor layerRtv;
        uint32_t layerWidth = 0;
        uint32_t layerHeight = 0;

        std::shared_ptr<gfx::GResource> blurredLayer;
        gfx::GDescriptor blurredLayerRtv;
        gfx::GDescriptor layerSrv;
        ComPtr<ID3D12RootSignature> blurSignature;
        ComPtr<ID3D12PipelineState> blurPipeline;
        gpu_profiler::D3D12TimestampSource blurTimestamps;

        std::array<Slot, kSlotCount> slots;
        uint64_t nextSequence = 0;
        RendererStats stats;

        // Dear ImGui's D3D12 backend on GPU1 (one Dear ImGui context, one backend: Nau draws the same frame on GPU0
        // with its own renderer when the layer is off).
        bool imguiReady = false;
        gfx::GDescriptor fontDescriptor; // shader-visible SRV of the font atlas on GPU1
        ImTextureID gpu1FontTexId = nullptr; // what the backend expects in ImDrawCmd::TextureId
        std::vector<ImTextureID> savedTexIds; // Nau's texture ids while GPU1 draws the frame

        std::shared_ptr<gfx::GCommandQueue> GraphicsQueue1() const
        {
            return ownGraphics1 ? ownGraphics1 : secondaryDevice->GetCommandQueue(gfx::GQueueType::Graphics);
        }

        std::shared_ptr<gfx::GCommandQueue> CopyQueue0() const
        {
            return ownCopy0 ? ownCopy0 : primaryDevice->GetCommandQueue(gfx::GQueueType::Copy);
        }

        bool Initialize(const char* nauAdapterName, const QueueMode mode)
        {
            try
            {
                if (!bridge::detail::SelectDevices(nauAdapterName, primaryDevice, secondaryDevice, error))
                {
                    return false;
                }
                primaryName = bridge::detail::ToUtf8(primaryDevice->GetName());
                secondaryName = bridge::detail::ToUtf8(secondaryDevice->GetName());

                queueMode = mode;
                if (mode != QueueMode::Shared)
                {
                    const D3D12_COMMAND_QUEUE_PRIORITY priority =
                        mode == QueueMode::OwnHigh ? D3D12_COMMAND_QUEUE_PRIORITY_HIGH : D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
                    ownGraphics1 = std::make_shared<gfx::GCommandQueue>(secondaryDevice, D3D12_COMMAND_LIST_TYPE_DIRECT, priority);
                    ownGraphics1->GetD3D12CommandQueue()->SetName(L"MgpuUiLayer Graphics Queue (GPU1)");
                    ownCopy0 = std::make_shared<gfx::GCommandQueue>(primaryDevice, D3D12_COMMAND_LIST_TYPE_COPY, priority);
                    ownCopy0->GetD3D12CommandQueue()->SetName(L"MgpuUiLayer Copy Queue (GPU0)");
                }

                gpu_profiler::GpuProfiler::instance().setGpuName(gpu_profiler::SecondaryGpu, secondaryName.c_str());
                blurTimestamps.init(secondaryDevice->GetDXDevice().Get(), GraphicsQueue1()->GetD3D12CommandQueue().Get(),
                                    gpu_profiler::SecondaryGpu, "gfx1.ui");

                stats = {};
                ready = true;
                error.clear();
                return true;
            }
            catch (const std::exception& e)
            {
                error = std::string("exception during initialize: ") + e.what();
            }
            catch (...)
            {
                error = "unknown exception during initialize (see the D3D12 debug output)";
            }

            Release();
            return false;
        }

        // The render target on GPU1; recreated when the window size changes (waits for GPU1: the previous layer may
        // still be in use).
        void EnsureLayer(const uint32_t width, const uint32_t height)
        {
            if (layer && layerWidth == width && layerHeight == height)
            {
                return;
            }

            if (layer)
            {
                GraphicsQueue1()->Flush();
            }

            blurredLayer.reset();
            const D3D12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(kLayerFormat, width, height, 1, 1, 1, 0,
                                                                          D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
            D3D12_CLEAR_VALUE clear = {};
            clear.Format = kLayerViewFormat; // transparent black, the colour the layer is cleared to every frame
            layer = std::make_shared<gfx::GResource>(secondaryDevice, desc, L"MgpuUiLayer Layer", &clear);

            if (layerRtv.IsNull())
            {
                layerRtv = secondaryDevice->AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1);
            }
            D3D12_RENDER_TARGET_VIEW_DESC rtvDesc = {};
            rtvDesc.Format = kLayerViewFormat;
            rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            layer->CreateRenderTargetView(&rtvDesc, &layerRtv);

            layerWidth = width;
            layerHeight = height;
        }

        void EnsureBlurResources()
        {
            auto device = secondaryDevice->GetDXDevice();
            if (!blurPipeline)
            {
                CD3DX12_DESCRIPTOR_RANGE range(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
                CD3DX12_ROOT_PARAMETER parameter;
                parameter.InitAsDescriptorTable(1, &range, D3D12_SHADER_VISIBILITY_PIXEL);
                const CD3DX12_ROOT_SIGNATURE_DESC signature(1, &parameter);
                ComPtr<ID3DBlob> serialized;
                ThrowIfFailed(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1,
                                                          serialized.GetAddressOf(), nullptr));
                ThrowIfFailed(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                                           IID_PPV_ARGS(blurSignature.ReleaseAndGetAddressOf())));

                bridge::detail::SourceShader vs(kUiBlurShader, gfx::VertexShader, "VSMain", "vs_5_1");
                bridge::detail::SourceShader ps(kUiBlurShader, gfx::PixelShader, "PSMain", "ps_5_1");
                vs.LoadAndCompile();
                ps.LoadAndCompile();

                D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
                desc.pRootSignature = blurSignature.Get();
                desc.VS = vs.GetShaderResource();
                desc.PS = ps.GetShaderResource();
                desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
                desc.SampleMask = UINT_MAX;
                desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
                desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
                desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
                desc.DepthStencilState.DepthEnable = FALSE;
                desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
                desc.NumRenderTargets = 1;
                desc.RTVFormats[0] = kLayerViewFormat;
                desc.SampleDesc.Count = 1;
                ThrowIfFailed(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(blurPipeline.ReleaseAndGetAddressOf())));
            }

            if (!blurredLayer)
            {
                if (layerSrv.IsNull())
                {
                    layerSrv = secondaryDevice->AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1);
                }
                if (blurredLayerRtv.IsNull())
                {
                    blurredLayerRtv = secondaryDevice->AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1);
                }
                const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(kLayerFormat, layerWidth, layerHeight, 1, 1, 1, 0,
                                                               D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
                D3D12_CLEAR_VALUE clear = {};
                clear.Format = kLayerViewFormat;
                blurredLayer = std::make_shared<gfx::GResource>(secondaryDevice, desc, L"MgpuUiLayer Blurred Layer", &clear);
                device->CreateShaderResourceView(layer->GetD3D12Resource().Get(), nullptr, layerSrv.GetCPUHandle());
                device->CreateRenderTargetView(blurredLayer->GetD3D12Resource().Get(), nullptr, blurredLayerRtv.GetCPUHandle());
            }
        }

        void DrawBlur(const std::shared_ptr<gfx::GCommandList>& cmdList)
        {
            NAU_GPU_TIMER_SRC(blurTimestamps.id(), "ui_blur_gpu1");
            cmdList->TransitionBarrier(*layer, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            cmdList->TransitionBarrier(*blurredLayer, D3D12_RESOURCE_STATE_RENDER_TARGET);
            cmdList->FlushResourceBarriers();
            cmdList->SetRenderTargets(1, &blurredLayerRtv, 0, nullptr, 0);
            cmdList->SetDescriptorsHeap(&layerSrv);

            auto* raw = cmdList->GetGraphicsCommandList().Get();
            raw->SetGraphicsRootSignature(blurSignature.Get());
            raw->SetPipelineState(blurPipeline.Get());
            raw->SetGraphicsRootDescriptorTable(0, layerSrv.GetGPUHandle());
            const CD3DX12_VIEWPORT viewport(0.0f, 0.0f, static_cast<float>(layerWidth), static_cast<float>(layerHeight));
            const CD3DX12_RECT scissor(0, 0, static_cast<LONG>(layerWidth), static_cast<LONG>(layerHeight));
            raw->RSSetViewports(1, &viewport);
            raw->RSSetScissorRects(1, &scissor);
            raw->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            raw->DrawInstanced(3, 1, 0, 0);
        }

        void EnsureSlot(Slot& slot, const uint32_t width, const uint32_t height)
        {
            if (slot.shared && slot.width == width && slot.height == height)
            {
                return;
            }

            // GCrossAdapterResource replaces the flags with ALLOW_CROSS_ADAPTER and the layout with ROW_MAJOR.
            D3D12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(kLayerFormat, width, height, 1, 1);
            const auto index = static_cast<size_t>(&slot - slots.data());
            slot.shared = std::make_shared<GCrossAdapterResource>(desc, primaryDevice, secondaryDevice,
                                                                  L"MgpuUiLayer Shared " + std::to_wstring(index));
            // Nau copies from local memory: reading the shared heap (system memory) is left to the copy queue of GPU0,
            // so it does not take time from Nau's graphics queue. A new description: GCrossAdapterResource has changed
            // `desc`.
            const D3D12_RESOURCE_DESC localDesc = CD3DX12_RESOURCE_DESC::Tex2D(kLayerFormat, width, height, 1, 1);
            slot.local = std::make_shared<gfx::GResource>(primaryDevice, localDesc, L"MgpuUiLayer Local " + std::to_wstring(index));
            slot.width = width;
            slot.height = height;
        }

        // Dear ImGui's backend keeps one device in static state and takes over io.Fonts->TexID when it uploads its own
        // font atlas. Nau's renderer uses that field for its own texture on GPU0, so it is given back right away and
        // the id of GPU1 is kept here; the frame's draw commands get it in DrawImGui().
        bool EnsureImGui()
        {
            if (imguiReady)
            {
                return true;
            }
            if (ImGui::GetCurrentContext() == nullptr)
            {
                return false; // Nau has not initialized Dear ImGui yet
            }

            if (fontDescriptor.IsNull())
            {
                fontDescriptor = secondaryDevice->AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1);
            }

            ImGuiIO& io = ImGui::GetIO();
            const ImTextureID nauFontTexId = io.Fonts->TexID;
            if (!ImGui_ImplDX12_Init(secondaryDevice->GetDXDevice().Get(), kImGuiFramesInFlight, kLayerViewFormat,
                                     fontDescriptor.GetDescriptorHeap()->GetDirectxHeap(), fontDescriptor.GetCPUHandle(),
                                     fontDescriptor.GetGPUHandle()))
            {
                error = "ImGui_ImplDX12_Init failed on GPU1";
                return false;
            }
            // Uploads the font atlas to GPU1 (blocking, once) and sets io.Fonts->TexID to its descriptor.
            if (!ImGui_ImplDX12_CreateDeviceObjects())
            {
                error = "ImGui_ImplDX12_CreateDeviceObjects failed on GPU1";
                ImGui_ImplDX12_Shutdown();
                io.Fonts->SetTexID(nauFontTexId);
                return false;
            }
            gpu1FontTexId = io.Fonts->TexID;
            io.Fonts->SetTexID(nauFontTexId);

            imguiReady = true;
            return true;
        }

        void ShutdownImGui()
        {
            if (!imguiReady)
            {
                return;
            }
            imguiReady = false;
            gpu1FontTexId = nullptr;

            // Shutdown clears io.Fonts->TexID, which belongs to Nau's renderer here.
            if (ImGui::GetCurrentContext() != nullptr)
            {
                ImGuiIO& io = ImGui::GetIO();
                const ImTextureID nauFontTexId = io.Fonts->TexID;
                ImGui_ImplDX12_Shutdown();
                io.Fonts->SetTexID(nauFontTexId);
            }
            else
            {
                ImGui_ImplDX12_Shutdown();
            }
        }

        // Every draw command of the frame is drawn with the font atlas of GPU1: the sample's windows use no other
        // texture. The ids of Nau are put back after the frame is recorded.
        void ReplaceTextureIds(ImDrawData* drawData)
        {
            savedTexIds.clear();
            for (int list = 0; list < drawData->CmdListsCount; ++list)
            {
                ImVector<ImDrawCmd>& commands = drawData->CmdLists[list]->CmdBuffer;
                for (int command = 0; command < commands.Size; ++command)
                {
                    savedTexIds.push_back(commands[command].TextureId);
                    commands[command].TextureId = gpu1FontTexId;
                }
            }
        }

        void RestoreTextureIds(ImDrawData* drawData)
        {
            size_t index = 0;
            for (int list = 0; list < drawData->CmdListsCount; ++list)
            {
                ImVector<ImDrawCmd>& commands = drawData->CmdLists[list]->CmdBuffer;
                for (int command = 0; command < commands.Size && index < savedTexIds.size(); ++command)
                {
                    commands[command].TextureId = savedTexIds[index++];
                }
            }
        }

        // The render target is already set and cleared by Submit(); the backend sets the viewport, the scissor of
        // every command, the pipeline and the buffers of this frame itself.
        void DrawImGui(const std::shared_ptr<gfx::GCommandList>& cmdList, ImDrawData* drawData)
        {
            cmdList->SetDescriptorsHeap(&fontDescriptor);
            ReplaceTextureIds(drawData);
            ImGui_ImplDX12_NewFrame();
            ImGui_ImplDX12_RenderDrawData(drawData, cmdList->GetGraphicsCommandList().Get());
            RestoreTextureIds(drawData);
        }

        Slot* FreeSlot()
        {
            for (Slot& slot : slots)
            {
                if (slot.state == SlotState::Free)
                {
                    return &slot;
                }
            }
            return nullptr;
        }

        bool Submit(const FrameDesc& frame)
        {
            if (!ready || frame.width == 0 || frame.height == 0)
            {
                return false;
            }

            // GPU1 starts a new layer only when it has finished the previous one (as for the shadows).
            CollectFinished();
            const bool rendering = std::any_of(slots.begin(), slots.end(), [](const Slot& item)
            {
                return item.state == SlotState::Rendering;
            });
            Slot* slot = rendering ? nullptr : FreeSlot();
            if (slot == nullptr)
            {
                ++stats.skippedBusy;
                return false;
            }

            try
            {
                EnsureLayer(frame.width, frame.height);
                EnsureSlot(*slot, frame.width, frame.height);
                if (frame.blur)
                {
                    EnsureBlurResources();
                }

                auto queue = GraphicsQueue1();
                auto cmdList = queue->GetCommandList();

                cmdList->TransitionBarrier(*layer, D3D12_RESOURCE_STATE_RENDER_TARGET);
                cmdList->FlushResourceBarriers();
                cmdList->SetRenderTargets(1, &layerRtv, 0, nullptr, 0);
                const FLOAT transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                cmdList->ClearRenderTarget(&layerRtv, 0, transparent);

                auto* drawData = static_cast<ImDrawData*>(const_cast<void*>(frame.imguiDrawData));
                if (drawData != nullptr && drawData->CmdListsCount > 0 && EnsureImGui())
                {
                    DrawImGui(cmdList, drawData);
                }
                else
                {
                    // Stage A content: one test rectangle, when the caller passes no ImGui frame.
                    const uint32_t x = std::min(frame.fillRect[0], frame.width);
                    const uint32_t y = std::min(frame.fillRect[1], frame.height);
                    const uint32_t right = std::min(frame.fillRect[0] + frame.fillRect[2], frame.width);
                    const uint32_t bottom = std::min(frame.fillRect[1] + frame.fillRect[3], frame.height);
                    if (right > x && bottom > y)
                    {
                        const D3D12_RECT rect = {static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(right),
                                                 static_cast<LONG>(bottom)};
                        cmdList->ClearRenderTarget(&layerRtv, 0, frame.fillColor, &rect, 1);
                    }
                }

                if (frame.blur)
                {
                    blurTimestamps.setCommandList(cmdList->GetGraphicsCommandList().Get());
                    DrawBlur(cmdList);
                    blurTimestamps.resolve();
                    blurTimestamps.setCommandList(nullptr);
                }

                // Transfer the output of the blur pass when requested, using the same cross-adapter resource.
                gfx::GResource& output = frame.blur ? *blurredLayer : *layer;
                cmdList->CopyResource(slot->shared->GetSharedResource(), output);
                cmdList->TransitionBarrier(output, D3D12_RESOURCE_STATE_COMMON);
                cmdList->TransitionBarrier(slot->shared->GetSharedResource(), D3D12_RESOURCE_STATE_COMMON);
                cmdList->FlushResourceBarriers();

                slot->fenceValue = queue->ExecuteCommandList(cmdList);
                if (frame.blur)
                {
                    blurTimestamps.submitted();
                }
                slot->state = SlotState::Rendering;
                slot->sequence = ++nextSequence;
                slot->userToken = frame.userToken;
                slot->blurred = frame.blur;
                slot->submitted = Clock::now();
                ++stats.submitted;

                if (frame.waitForResult)
                {
                    // Synchronous mode: GPU1 draws, then the copy queue of GPU0 moves the layer, both waited for here.
                    queue->WaitForFenceValue(slot->fenceValue);
                    slot->state = SlotState::Drawn;
                    StartTransfer(*slot);
                    if (slot->state == SlotState::Transferring)
                    {
                        CopyQueue0()->WaitForFenceValue(slot->transferFenceValue);
                        CollectFinished();
                    }
                }
                return true;
            }
            catch (const std::exception& e)
            {
                error = std::string("exception during submit: ") + e.what();
            }
            catch (...)
            {
                error = "unknown exception during submit (see the D3D12 debug output)";
            }

            blurTimestamps.setCommandList(nullptr);
            ++stats.failed;
            return false;
        }

        // GPU0 copies the newest layer of GPU1 when its copy queue is free.
        void StartTransfer(Slot& slot)
        {
            try
            {
                auto queue = CopyQueue0();
                auto cmdList = queue->GetCommandList();
                const gfx::GResource& prime = slot.shared->GetPrimeResource();
                cmdList->CopyResource(*slot.local, prime);
                cmdList->TransitionBarrier(*slot.local, D3D12_RESOURCE_STATE_COMMON);
                cmdList->TransitionBarrier(prime, D3D12_RESOURCE_STATE_COMMON);
                cmdList->FlushResourceBarriers();
                slot.transferFenceValue = queue->ExecuteCommandList(cmdList);
                slot.state = SlotState::Transferring;
                slot.drawn = Clock::now();
            }
            catch (const std::exception& e)
            {
                error = std::string("exception during the transfer to GPU0: ") + e.what();
                slot.state = SlotState::Free;
                ++stats.failed;
            }
        }

        void CollectFinished()
        {
            auto graphics1 = GraphicsQueue1();
            auto copy0 = CopyQueue0();
            bool transferring = false;
            for (Slot& slot : slots)
            {
                if (slot.state == SlotState::Rendering && graphics1->IsFinish(slot.fenceValue))
                {
                    slot.state = SlotState::Drawn;
                }
                else if (slot.state == SlotState::Transferring)
                {
                    if (copy0->IsFinish(slot.transferFenceValue))
                    {
                        const Clock::time_point now = Clock::now();
                        slot.state = SlotState::Ready;
                        slot.latencyMs = std::chrono::duration<float, std::milli>(now - slot.submitted).count();
                        stats.lastLatencyMs = slot.latencyMs;
                        stats.lastTransferMs = std::chrono::duration<float, std::milli>(now - slot.drawn).count();
                        ++stats.completed;
                    }
                    else
                    {
                        transferring = true;
                    }
                }
            }

            if (transferring)
            {
                return;
            }

            // Only the newest drawn layer is worth the transfer; older ones are superseded.
            Slot* newest = nullptr;
            for (Slot& slot : slots)
            {
                if (slot.state == SlotState::Drawn && (newest == nullptr || slot.sequence > newest->sequence))
                {
                    newest = &slot;
                }
            }
            if (newest == nullptr)
            {
                return;
            }
            for (Slot& slot : slots)
            {
                if (slot.state == SlotState::Drawn && &slot != newest)
                {
                    slot.state = SlotState::Free;
                }
            }
            StartTransfer(*newest);
        }

        bool TakeReady(ReadyLayer& out)
        {
            if (!ready)
            {
                return false;
            }

            CollectFinished();

            Slot* newest = nullptr;
            for (Slot& slot : slots)
            {
                if (slot.state == SlotState::Ready && (newest == nullptr || slot.sequence > newest->sequence))
                {
                    newest = &slot;
                }
            }
            if (newest == nullptr)
            {
                return false;
            }

            // Older finished layers are superseded by the newest one.
            for (Slot& slot : slots)
            {
                if (slot.state == SlotState::Ready && &slot != newest)
                {
                    slot.state = SlotState::Free;
                }
            }

            newest->state = SlotState::Handed;
            out.slot = static_cast<uint32_t>(newest - slots.data());
            out.resource = newest->local->GetD3D12Resource().Get();
            out.width = newest->width;
            out.height = newest->height;
            out.userToken = newest->userToken;
            out.latencyMs = newest->latencyMs;
            out.blurred = newest->blurred;
            return true;
        }

        void ReleaseSlot(const uint32_t index)
        {
            if (index < kSlotCount && slots[index].state == SlotState::Handed)
            {
                slots[index].state = SlotState::Free;
            }
        }

        void Release()
        {
            ready = false;
            ShutdownImGui();

            // Waits for all work in flight on both GPUs: the bridge's own queues first, then the devices' queues.
            if (ownGraphics1)
            {
                ownGraphics1->Flush();
            }
            if (ownCopy0)
            {
                ownCopy0->Flush();
            }
            if (primaryDevice)
            {
                primaryDevice->Flush();
            }
            if (secondaryDevice)
            {
                secondaryDevice->Flush();
            }

            for (Slot& slot : slots)
            {
                slot = Slot();
            }
            blurTimestamps.shutdown();
            ownGraphics1.reset();
            ownCopy0.reset();
            queueMode = QueueMode::Shared;
            fontDescriptor = gfx::GDescriptor();
            savedTexIds.clear();
            layerRtv = gfx::GDescriptor();
            layer.reset();
            blurredLayer.reset();
            blurredLayerRtv = gfx::GDescriptor();
            layerSrv = gfx::GDescriptor();
            blurPipeline.Reset();
            blurSignature.Reset();
            layerWidth = 0;
            layerHeight = 0;
            primaryDevice.reset();
            secondaryDevice.reset();
        }
    };

    LayerRenderer::LayerRenderer() : m_impl(std::make_unique<Impl>())
    {
    }

    LayerRenderer::~LayerRenderer()
    {
        shutdown();
    }

    bool LayerRenderer::initialize(const char* nauAdapterName, const QueueMode queueMode)
    {
        if (m_impl->ready)
        {
            return true;
        }
        return m_impl->Initialize(nauAdapterName, queueMode);
    }

    bool LayerRenderer::isReady() const
    {
        return m_impl->ready;
    }

    void LayerRenderer::shutdown()
    {
        if (m_impl)
        {
            m_impl->Release();
        }
    }

    bool LayerRenderer::submit(const FrameDesc& frame)
    {
        return m_impl->Submit(frame);
    }

    bool LayerRenderer::takeReady(ReadyLayer& out)
    {
        return m_impl->TakeReady(out);
    }

    void LayerRenderer::release(const uint32_t slot)
    {
        m_impl->ReleaseSlot(slot);
    }

    const char* LayerRenderer::lastError() const
    {
        return m_impl->error.c_str();
    }

    const char* LayerRenderer::primaryAdapterName() const
    {
        return m_impl->primaryName.c_str();
    }

    const char* LayerRenderer::secondaryAdapterName() const
    {
        return m_impl->secondaryName.c_str();
    }

    const RendererStats& LayerRenderer::stats() const
    {
        return m_impl->stats;
    }
}
