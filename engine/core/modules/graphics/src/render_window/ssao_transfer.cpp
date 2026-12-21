// Copyright 2026 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#if defined(NAU_ENABLE_MGPU)

#include "ssao_transfer.h"

#include <EASTL/array.h>

#include "nau/3d/dag_resPtr.h"
#include "nau/diag/logging.h"
#include "nau/directx/d3dx12.h"
#include "nau/mgpu/bridge/mgpu_bridge.h"

namespace nau::render
{
    namespace
    {
        namespace bridge = mgpu::bridge;
        constexpr size_t SLOT_COUNT = bridge::TransferBridge::SLOT_COUNT;
        constexpr uint32_t GROUP_SIZE = 8;
        constexpr uint64_t MAX_RESULT_AGE = 3;

        struct Constants
        {
            math::Matrix4 projection;
            math::Matrix4 inverseProjection;
            math::Vector4 filter;
            math::Vector4 sizes;
        };
        static_assert(sizeof(Constants) == 40 * sizeof(uint32_t));

        struct EventDeleter
        {
            void operator()(d3d::EventQuery* query) const
            {
                d3d::release_event_query(query);
            }
        };
        using Event = eastl::unique_ptr<d3d::EventQuery, EventDeleter>;

        TexPtr importTexture(ID3D12Resource* resource, const char8_t* name, int flags)
        {
            Drv3dMakeTextureParams params{};
            params.tex = resource;
            params.name = name;
            params.flg = flags;
            params.currentState = RB_NONE;
            return dag::make_texture_raw(params);
        }

        /** @brief Resources reused by serial dispatches on the bridge compute queue. */
        struct ComputePass
        {
            ComPtr<ID3D12RootSignature> signature;
            ComPtr<ID3D12PipelineState> pipeline;
            ComPtr<ID3D12DescriptorHeap> descriptors;
            ComPtr<ID3D12Resource> depth;
            ComPtr<ID3D12Resource> output;
            uint32_t width;
            uint32_t height;

            Result<> initialize(ID3D12Device& device, uint32_t textureWidth, uint32_t textureHeight, const Shader& shader)
            {
                width = textureWidth;
                height = textureHeight;
                const ReadOnlyBuffer& code = shader.bytecode;
                if (FAILED(device.CreateRootSignature(0, code.data(), code.size(), COM_ARGS(&signature))))
                {
                    return NauMakeError("Could not load the SSAO compute root signature");
                }
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = signature.Get();
                desc.CS = {code.data(), code.size()};
                if (FAILED(device.CreateComputePipelineState(&desc, COM_ARGS(&pipeline))))
                {
                    return NauMakeError("Could not create the SSAO compute pipeline");
                }

                const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
                const D3D12_RESOURCE_DESC inputDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32_FLOAT, width, height, 1, 1);
                const D3D12_RESOURCE_DESC outputDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8_UNORM, width, height, 1, 1, 1, 0,
                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                if (FAILED(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &inputDesc,
                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, COM_ARGS(&depth))) ||
                    FAILED(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &outputDesc,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, COM_ARGS(&output))))
                {
                    return NauMakeError("Could not allocate secondary SSAO textures");
                }

                D3D12_DESCRIPTOR_HEAP_DESC views{};
                views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
                views.NumDescriptors = 2;
                views.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
                if (FAILED(device.CreateDescriptorHeap(&views, COM_ARGS(&descriptors))))
                {
                    return NauMakeError("Could not allocate SSAO descriptors");
                }
                D3D12_CPU_DESCRIPTOR_HANDLE handle = descriptors->GetCPUDescriptorHandleForHeapStart();
                device.CreateShaderResourceView(depth.Get(), nullptr, handle);
                handle.ptr += device.GetDescriptorHandleIncrementSize(views.Type);
                device.CreateUnorderedAccessView(output.Get(), nullptr, nullptr, handle);
                return ResultSuccess;
            }
        };

        /** @brief Keeps both views of the input alive until the bridge retires the dispatch. */
        struct Producer final : bridge::ITransferProducer
        {
            bridge::TransferInput input;
            eastl::shared_ptr<ComputePass> pass;
            Constants constants;

            Result<bridge::TransferSource> record(ID3D12GraphicsCommandList& commands, uint64_t) override
            {
                D3D12_RESOURCE_BARRIER source = CD3DX12_RESOURCE_BARRIER::Transition(input.secondary.Get(),
                    D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
                commands.ResourceBarrier(1, &source);
                commands.CopyResource(pass->depth.Get(), input.secondary.Get());
                eastl::swap(source.Transition.StateBefore, source.Transition.StateAfter);
                commands.ResourceBarrier(1, &source);
                D3D12_RESOURCE_BARRIER depth = CD3DX12_RESOURCE_BARRIER::Transition(pass->depth.Get(),
                    D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                commands.ResourceBarrier(1, &depth);
                ID3D12DescriptorHeap* heaps[] = {pass->descriptors.Get()};
                commands.SetDescriptorHeaps(1, heaps);
                commands.SetPipelineState(pass->pipeline.Get());
                commands.SetComputeRootSignature(pass->signature.Get());
                commands.SetComputeRoot32BitConstants(0, sizeof(constants) / sizeof(uint32_t), &constants, 0);
                commands.SetComputeRootDescriptorTable(1, pass->descriptors->GetGPUDescriptorHandleForHeapStart());
                commands.Dispatch((pass->width + GROUP_SIZE - 1) / GROUP_SIZE, (pass->height + GROUP_SIZE - 1) / GROUP_SIZE, 1);
                eastl::swap(depth.Transition.StateBefore, depth.Transition.StateAfter);
                commands.ResourceBarrier(1, &depth);
                return bridge::TransferSource{pass->output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
            }
        };

        struct InputSlot
        {
            enum class State
            {
                available,
                copying,
                submitted
            };
            eastl::shared_ptr<Producer> producer;
            TexPtr image;
            Event ready;
            uint64_t frame = 0;
            State state = State::available;
        };

        struct OutputSlot
        {
            TexPtr image;
            Event lastUse;
            bool held = false;
        };

        class Channel final : public ISsaoTransfer
        {
        public:
            Channel() = default;
            Channel(const Channel&) = delete;
            Channel(Channel&&) = delete;
            Channel& operator=(const Channel&) = delete;
            Channel& operator=(Channel&&) = delete;

            ~Channel() override
            {
                if (m_frame != 0)
                {
                    NAU_LOG_INFO("SSAO: {} frames, {} rendered with GPU1 results, {} rendered locally",
                        m_frame, m_secondaryFrames, m_frame - m_secondaryFrames);
                }
            }

            Result<> initialize(uint32_t width, uint32_t height, const Shader& shader)
            {
                ID3D12Device* device = static_cast<ID3D12Device*>(d3d::get_device());
                if (!device)
                {
                    return NauMakeError("No DX12 render device");
                }
                NAU_LOG_INFO("SSAO: initializing the transfer bridge at {}x{}", width, height);
                if (Result<> initialized = m_bridge.initialize(device, {width, height, DXGI_FORMAT_R8_UNORM}); !initialized)
                {
                    return initialized;
                }
                NAU_LOG_INFO("SSAO: creating compute resources on {}", m_bridge.secondaryAdapterName());
                eastl::shared_ptr<ComputePass> pass = eastl::make_shared<ComputePass>();
                if (Result<> created = pass->initialize(*m_bridge.secondaryDevice(), width, height, shader); !created)
                {
                    return created;
                }
                if (Result<> inputs = initializeInputs(pass); !inputs)
                {
                    return inputs;
                }

                NAU_LOG_INFO("SSAO: {} renders the scene, {} computes SSAO at {}x{}",
                    m_bridge.primaryAdapterName(), m_bridge.secondaryAdapterName(), width, height);
                return ResultSuccess;
            }

            Result<> submit(BaseTexture& depth, const math::Matrix4& projection, const math::Matrix4& inverseProjection) override
            {
                ++m_frame;
                if (Result<> released = releaseCompletedOutputs(); !released)
                {
                    return released;
                }

                InputSlot* newest = takeNewestInput();
                // Keep one dispatch in flight so a slow adapter cannot build a queue of obsolete depth maps.
                if (newest && !m_pending)
                {
                    Result<bool> queued = m_bridge.submit({newest->frame, newest->producer, {}});
                    if (!queued)
                    {
                        return queued.getError();
                    }
                    if (*queued)
                    {
                        m_pending = newest;
                        newest->state = InputSlot::State::submitted;
                    }
                }

                return queueDepthCopy(depth, projection, inverseProjection);
            }

            Result<bool> receive(BaseTexture& target) override
            {
                Result<eastl::optional<bridge::TransferFrame>> completed = m_bridge.pump();
                if (!completed)
                {
                    return completed.getError();
                }
                if (const eastl::optional<bridge::TransferFrame>& latest = *completed)
                {
                    if (!m_pending || latest->id != m_pending->frame)
                    {
                        return NauMakeError("Unexpected SSAO frame ID");
                    }
                    m_pending->state = InputSlot::State::available;
                    m_pending = nullptr;
                    if (m_frame - latest->id > MAX_RESULT_AGE)
                    {
                        if (Result<> released = m_bridge.releaseFrame(latest->slot); !released)
                        {
                            return released.getError();
                        }
                        return false;
                    }
                    OutputSlot& output = m_outputs[latest->slot];
                    if (!output.image)
                    {
                        output.image = importTexture(latest->texture.Get(), u8"ssao_secondary_result", TEXFMT_R8);
                        output.lastUse.reset(d3d::create_event_query());
                    }
                    if (!output.image || !output.lastUse || !target.update(output.image.get()) ||
                        !d3d::driver_command(DRV3D_COMMAND_RELEASE_TEXTURE_TO_COMMON, output.image.get(), nullptr, nullptr) ||
                        !d3d::issue_event_query(output.lastUse.get()))
                    {
                        return NauMakeError("Could not consume the SSAO result");
                    }
                    output.held = true;
                    if (!m_lastResult)
                    {
                        NAU_LOG_INFO("SSAO: using first GPU1 result, age {} frames", m_frame - latest->id);
                    }
                    m_lastResult = latest->id;
                }
                if (!m_lastResult || m_frame - m_lastResult > MAX_RESULT_AGE)
                {
                    return false;
                }
                ++m_secondaryFrames;
                return true;
            }

        private:
            Result<> initializeInputs(const eastl::shared_ptr<ComputePass>& pass)
            {
                for (InputSlot& slot : m_inputs)
                {
                    Result<bridge::TransferInput> input = m_bridge.createInput({pass->width, pass->height, DXGI_FORMAT_R32_FLOAT});
                    if (!input)
                    {
                        return input.getError();
                    }
                    slot.producer = eastl::make_shared<Producer>();
                    slot.producer->pass = pass;
                    slot.producer->input = eastl::move(*input);
                    slot.image = importTexture(slot.producer->input.primary.Get(), u8"ssao_shared_depth", TEXCF_UPDATE_DESTINATION | TEXFMT_R32F);
                    slot.ready.reset(d3d::create_event_query());
                    if (!slot.image || !slot.ready)
                    {
                        return NauMakeError("Could not import or track the SSAO input");
                    }
                }
                return ResultSuccess;
            }

            Result<> releaseCompletedOutputs()
            {
                for (size_t index = 0; index < SLOT_COUNT; ++index)
                {
                    OutputSlot& output = m_outputs[index];
                    if (output.held && d3d::get_event_query_status(output.lastUse.get(), false))
                    {
                        if (Result<> released = m_bridge.releaseFrame(index); !released)
                        {
                            return released;
                        }
                        output.held = false;
                    }
                }
                return ResultSuccess;
            }

            /** @brief Recycles completed copies and selects the most recent depth image. */
            InputSlot* takeNewestInput()
            {
                InputSlot* newest = nullptr;
                for (InputSlot& slot : m_inputs)
                {
                    if (slot.state == InputSlot::State::copying && d3d::get_event_query_status(slot.ready.get(), true))
                    {
                        slot.state = InputSlot::State::available;
                        if (!newest || slot.frame > newest->frame)
                        {
                            newest = &slot;
                        }
                    }
                }
                return newest;
            }

            Result<> queueDepthCopy(BaseTexture& depth, const math::Matrix4& projection, const math::Matrix4& inverseProjection)
            {
                for (InputSlot& slot : m_inputs)
                {
                    if (slot.state != InputSlot::State::available)
                    {
                        continue;
                    }
                    const ComputePass& pass = *slot.producer->pass;
                    const float width = static_cast<float>(pass.width);
                    const float height = static_cast<float>(pass.height);
                    slot.producer->constants = {projection, inverseProjection, math::Vector4(0.0f), math::Vector4(width, height, width, height)};
                    if (!slot.image->update(&depth) ||
                        !d3d::driver_command(DRV3D_COMMAND_RELEASE_TEXTURE_TO_COMMON, slot.image.get(), nullptr, nullptr) ||
                        !d3d::issue_event_query(slot.ready.get()))
                    {
                        return NauMakeError("Could not enqueue the SSAO depth copy");
                    }
                    slot.frame = m_frame;
                    slot.state = InputSlot::State::copying;
                    break;
                }
                return ResultSuccess;
            }

            bridge::TransferBridge m_bridge;
            eastl::array<InputSlot, SLOT_COUNT> m_inputs;
            eastl::array<OutputSlot, SLOT_COUNT> m_outputs;
            InputSlot* m_pending = nullptr;
            uint64_t m_frame = 0;
            uint64_t m_lastResult = 0;
            uint64_t m_secondaryFrames = 0;
        };
    }  // namespace

    Result<eastl::unique_ptr<ISsaoTransfer>> ISsaoTransfer::create(uint32_t width, uint32_t height, const Shader& shader)
    {
        eastl::unique_ptr<Channel> channel = eastl::make_unique<Channel>();
        if (Result<> initialized = channel->initialize(width, height, shader); !initialized)
        {
            return initialized.getError();
        }
        return eastl::unique_ptr<ISsaoTransfer>{eastl::move(channel)};
    }
}  // namespace nau::render

#endif
