// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "nau/mgpu/bridge/mgpu_bridge.h"

#include <EASTL/algorithm.h>
#include <EASTL/array.h>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <process.h>

#include "drv3d_DX12/device.h"
#include "nau/platform/windows/diag/win_error.h"
#include "nau/string/string.h"

namespace nau::mgpu::bridge
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        using CommandListPtr = VersionedPtr<ID3D12GraphicsCommandList>;
        using ProducerStream = drv3d_dx12::CommandStreamSet<CommandListPtr, D3D12_COMMAND_LIST_TYPE_COMPUTE>;
        using ConsumerStream = drv3d_dx12::CommandStreamSet<CommandListPtr, D3D12_COMMAND_LIST_TYPE_COPY>;

        constexpr auto SUBRESOURCE = drv3d_dx12::SubresourceIndex::make(0);

        Result<> check(HRESULT result, const char* operation)
        {
            if (FAILED(result))
            {
                return NauMakeErrorT(diag::WinCodeError)(eastl::string{operation}, static_cast<unsigned>(result));
            }
            return ResultSuccess;
        }

        template <typename TObject>
        Result<> openShared(ID3D12Device& source, TObject& object, ID3D12Device& destination, ComPtr<TObject>& opened)
        {
            HANDLE handle = nullptr;
            if (Result<> created = check(source.CreateSharedHandle(&object, nullptr, GENERIC_ALL, nullptr, &handle),
                    "Create shared handle"); !created)
            {
                return created;
            }
            const HandlePointer sharedHandle{handle};
            return check(destination.OpenSharedHandle(sharedHandle.get(), COM_ARGS(&opened)), "Open shared handle");
        }

        Result<drv3d_dx12::DeviceQueue> createQueue(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type)
        {
            D3D12_COMMAND_QUEUE_DESC desc = {};
            desc.Type = type;
            ComPtr<ID3D12CommandQueue> queue;
            if (Result<> created = check(device.CreateCommandQueue(&desc, COM_ARGS(&queue)), "Create MGPU command queue"); !created)
            {
                return created.getError();
            }
            return drv3d_dx12::DeviceQueue{eastl::move(queue)};
        }

        template <typename TStream>
        Result<CommandListPtr> beginCommands(TStream& stream, ID3D12Device& device)
        {
            if (!stream.frameReset())
            {
                return NauMakeError("Could not reset the MGPU command allocator");
            }

            CommandListPtr list = stream.allocateList(&device);
            if (!list)
            {
                return NauMakeError("Could not obtain the MGPU command list");
            }
            return list;
        }

        struct SharedTexture
        {
            ComPtr<ID3D12Heap> producerHeap;
            ComPtr<ID3D12Heap> consumerHeap;
            ComPtr<ID3D12Resource> producer;
            ComPtr<ID3D12Resource> consumer;

            Result<> initialize(ID3D12Device& secondary, ID3D12Device& primary, D3D12_RESOURCE_DESC desc)
            {
                desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
                const D3D12_RESOURCE_ALLOCATION_INFO secondaryAllocation = secondary.GetResourceAllocationInfo(0, 1, &desc);
                const D3D12_RESOURCE_ALLOCATION_INFO primaryAllocation = primary.GetResourceAllocationInfo(0, 1, &desc);
                const uint64_t size = eastl::max(secondaryAllocation.SizeInBytes, primaryAllocation.SizeInBytes);
                const uint64_t alignment = eastl::max(secondaryAllocation.Alignment, primaryAllocation.Alignment);
                if (size == std::numeric_limits<uint64_t>::max() || size == 0 || alignment == 0)
                {
                    return NauMakeError("An adapter rejected the cross-adapter texture description");
                }
                const CD3DX12_HEAP_DESC heap((size + alignment - 1) & ~(alignment - 1), D3D12_HEAP_TYPE_DEFAULT, alignment,
                    D3D12_HEAP_FLAG_SHARED | D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER);

                if (Result<> created = check(primary.CreateHeap(&heap, COM_ARGS(&consumerHeap)), "Create cross-adapter heap"); !created)
                {
                    return created;
                }
                if (Result<> opened = openShared(primary, *consumerHeap.Get(), secondary, producerHeap); !opened)
                {
                    return opened;
                }
                if (Result<> placed = check(secondary.CreatePlacedResource(producerHeap.Get(), 0, &desc,
                        D3D12_RESOURCE_STATE_COMMON, nullptr, COM_ARGS(&producer)), "Place producer texture"); !placed)
                {
                    return placed;
                }
                return check(primary.CreatePlacedResource(consumerHeap.Get(), 0, &desc,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, COM_ARGS(&consumer)), "Place consumer texture");
            }
        };

        struct QueueCompletion
        {
            drv3d_dx12::AsyncProgress progress;
            uint64_t lastSignal = 0;
            bool needsSignal = false;
            Clock::time_point nextRetry;

            bool signal(drv3d_dx12::DeviceQueue& queue)
            {
                if (!progress.enqueueAdvance(queue))
                {
                    nextRetry = Clock::now() + std::chrono::milliseconds(20);
                    return false;
                }
                lastSignal = progress.expectedProgress();
                needsSignal = false;
                return true;
            }

            bool isRetired(ID3D12Device& device, drv3d_dx12::DeviceQueue& queue)
            {
                if (FAILED(device.GetDeviceRemovedReason()))
                {
                    return true;
                }
                if (needsSignal && (Clock::now() < nextRetry || !signal(queue)))
                {
                    return false;
                }
                return lastSignal == 0 || progress.currentProgress() >= lastSignal;
            }
        };
    }  // namespace

    struct TransferBridge::Impl
    {
        enum class SlotState
        {
            available,
            submitted,
            acquired
        };

        struct Slot
        {
            SharedTexture shared;
            ProducerStream producerCommands;
            ConsumerStream consumerCommands;
            TransferRequest request{};
            ComPtr<ID3D12Resource> source;
            ComPtr<ID3D12Resource> destination;
            Clock::time_point started;
            uint64_t completion = 0;
            SlotState state = SlotState::available;
        };

        class RetirementQueue;
        static RetirementQueue& retirementQueue();

        Result<> initialize(ID3D12Device* primary, TextureDesc desc)
        {
            if (!desc.width || !desc.height || desc.format == DXGI_FORMAT_UNKNOWN)
            {
                return NauMakeError("The MGPU texture requires nonzero dimensions and a DXGI format");
            }
            if (Result<> selected = selectDevices(primary); !selected)
            {
                return selected;
            }

            D3D12_FEATURE_DATA_FORMAT_INFO format{desc.format, 0};
            if (FAILED(m_primaryDevice->CheckFeatureSupport(D3D12_FEATURE_FORMAT_INFO, &format, sizeof(format))) || format.PlaneCount != 1 ||
                FAILED(m_secondaryDevice->CheckFeatureSupport(D3D12_FEATURE_FORMAT_INFO, &format, sizeof(format))) || format.PlaneCount != 1)
            {
                return NauMakeError("The MGPU texture format must have one plane on both adapters");
            }
            m_desc = CD3DX12_RESOURCE_DESC::Tex2D(desc.format, desc.width, desc.height, 1, 1);

            Result<drv3d_dx12::DeviceQueue> producer = createQueue(*m_secondaryDevice.Get(), D3D12_COMMAND_LIST_TYPE_COMPUTE);
            if (!producer)
            {
                return producer.getError();
            }
            Result<drv3d_dx12::DeviceQueue> consumer = createQueue(*m_primaryDevice.Get(), D3D12_COMMAND_LIST_TYPE_COPY);
            if (!consumer)
            {
                return consumer.getError();
            }
            m_producerQueue = eastl::move(*producer);
            m_consumerQueue = eastl::move(*consumer);

            if (!m_producerProgress.progress.reset(m_secondaryDevice.Get(), L"MGPU producer completion") ||
                !m_consumerProgress.progress.reset(m_primaryDevice.Get(), L"MGPU consumer completion"))
            {
                return NauMakeError("Could not create the MGPU queue completion fences");
            }
            if (Result<> created = check(m_primaryDevice->CreateFence(0, D3D12_FENCE_FLAG_SHARED | D3D12_FENCE_FLAG_SHARED_CROSS_ADAPTER,
                    COM_ARGS(&m_consumerFence)), "Create cross-adapter fence"); !created)
            {
                return created;
            }
            if (Result<> opened = openShared(*m_primaryDevice.Get(), *m_consumerFence.Get(), *m_secondaryDevice.Get(), m_producerFence); !opened)
            {
                return opened;
            }

            const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
            for (Slot& slot : m_slots)
            {
                if (Result<> shared = slot.shared.initialize(*m_secondaryDevice.Get(), *m_primaryDevice.Get(), m_desc); !shared)
                {
                    return shared;
                }
                if (Result<> created = check(m_primaryDevice->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &m_desc,
                        D3D12_RESOURCE_STATE_COMMON, nullptr, COM_ARGS(&slot.destination)), "Create primary MGPU texture"); !created)
                {
                    return created;
                }
                slot.producerCommands.init(m_secondaryDevice.Get());
                slot.consumerCommands.init(m_primaryDevice.Get());
                if (!slot.producerCommands.pool || !slot.consumerCommands.pool)
                {
                    return NauMakeError("Could not create the MGPU command allocators");
                }
            }
            m_accepting = true;
            return ResultSuccess;
        }

        Result<bool> submit(const TransferRequest& request)
        {
            if (!m_accepting || !request.producer)
            {
                return NauMakeError("The MGPU bridge requires an initialized channel and a producer");
            }
            const auto available = eastl::find_if(m_slots.begin(), m_slots.end(), [](const Slot& slot)
            {
                return slot.state == SlotState::available;
            });
            if (available == m_slots.end())
            {
                return false;
            }

            Slot& slot = *available;
            slot.request = request;
            slot.started = Clock::now();
            if (Result<> started = start(slot); !started)
            {
                m_accepting = false;
                return started.getError();
            }
            slot.state = SlotState::submitted;
            m_submitted[(m_first + m_pending) % SLOT_COUNT] = static_cast<size_t>(available - m_slots.begin());
            ++m_pending;
            return true;
        }

        Result<eastl::optional<TransferFrame>> pump()
        {
            if (!m_accepting)
            {
                return NauMakeError("The MGPU bridge has stopped");
            }
            if (Result<> secondary = check(m_secondaryDevice->GetDeviceRemovedReason(), "MGPU secondary device"); !secondary)
            {
                m_accepting = false;
                return secondary.getError();
            }
            const uint64_t completed = m_consumerProgress.progress.currentProgress();
            if (completed == std::numeric_limits<uint64_t>::max())
            {
                m_accepting = false;
                return NauMakeError("The MGPU primary device was removed");
            }

            if (m_pending == 0)
            {
                return eastl::optional<TransferFrame>{};
            }
            const size_t index = m_submitted[m_first];
            Slot& slot = m_slots[index];
            if (slot.completion > completed)
            {
                return eastl::optional<TransferFrame>{};
            }

            TransferFrame frame{
                slot.request.id,
                index,
                slot.destination,
                std::chrono::duration<float, std::milli>(Clock::now() - slot.started).count()
            };
            slot.source.Reset();
            slot.request = {};
            slot.state = SlotState::acquired;
            m_first = (m_first + 1) % SLOT_COUNT;
            --m_pending;
            return eastl::optional<TransferFrame>{eastl::move(frame)};
        }

        Result<> releaseFrame(size_t index)
        {
            if (index >= m_slots.size() || m_slots[index].state != SlotState::acquired)
            {
                return NauMakeError("The MGPU slot is not held by a consumer");
            }
            m_slots[index].state = SlotState::available;
            return ResultSuccess;
        }

        bool isRetired()
        {
            if (m_lastConsumerWait && FAILED(m_secondaryDevice->GetDeviceRemovedReason()) &&
                SUCCEEDED(m_primaryDevice->GetDeviceRemovedReason()) &&
                m_consumerFence->GetCompletedValue() < m_lastConsumerWait &&
                SUCCEEDED(m_consumerFence->Signal(m_lastConsumerWait)))
            {
                m_lastConsumerWait = 0;
            }
            const bool producerDone = m_producerProgress.isRetired(*m_secondaryDevice.Get(), m_producerQueue);
            const bool consumerDone = m_consumerProgress.isRetired(*m_primaryDevice.Get(), m_consumerQueue);
            return producerDone && consumerDone;
        }

        ComPtr<ID3D12Device> m_primaryDevice;
        ComPtr<ID3D12Device> m_secondaryDevice;
        eastl::string m_primaryName;
        eastl::string m_secondaryName;

    private:
        Result<> selectDevices(ID3D12Device* primary)
        {
            ComPtr<IDXGIFactory4> factory;
            if (Result<> created = check(CreateDXGIFactory1(COM_ARGS(&factory)), "Create DXGI factory"); !created)
            {
                return created;
            }
            ComPtr<IDXGIFactory6> preferenceFactory;
            factory->QueryInterface(COM_ARGS(&preferenceFactory));
            m_primaryDevice = primary;
            if (m_primaryDevice)
            {
                ComPtr<IDXGIAdapter1> adapter;
                if (Result<> found = check(factory->EnumAdapterByLuid(m_primaryDevice->GetAdapterLuid(), COM_ARGS(&adapter)),
                        "Find the primary adapter by LUID"); !found)
                {
                    return found;
                }
                DXGI_ADAPTER_DESC1 desc = {};
                if (Result<> described = check(adapter->GetDesc1(&desc), "Get primary adapter description"); !described)
                {
                    return described;
                }
                if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                {
                    return NauMakeError("MGPU requires a hardware primary adapter");
                }
                m_primaryName = nau::string{desc.Description}.tostring();
            }

            for (UINT index = 0;; ++index)
            {
                ComPtr<IDXGIAdapter1> adapter;
                const HRESULT found = preferenceFactory ? preferenceFactory->EnumAdapterByGpuPreference(
                    index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, COM_ARGS(&adapter)) : factory->EnumAdapters1(index, &adapter);
                if (found == DXGI_ERROR_NOT_FOUND)
                {
                    return NauMakeError("MGPU requires two distinct hardware DX12 adapters");
                }
                if (Result<> enumerated = check(found, "Enumerate DXGI adapters"); !enumerated)
                {
                    return enumerated;
                }
                DXGI_ADAPTER_DESC1 desc = {};
                if (Result<> described = check(adapter->GetDesc1(&desc), "Get DXGI adapter description"); !described)
                {
                    return described;
                }
                if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                {
                    continue;
                }
                if (!m_primaryDevice)
                {
                    if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, COM_ARGS(&m_primaryDevice))))
                    {
                        m_primaryName = nau::string{desc.Description}.tostring();
                    }
                    continue;
                }

                const LUID primaryLuid = m_primaryDevice->GetAdapterLuid();
                if (desc.AdapterLuid.LowPart == primaryLuid.LowPart && desc.AdapterLuid.HighPart == primaryLuid.HighPart)
                {
                    continue;
                }
                if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, COM_ARGS(&m_secondaryDevice))))
                {
                    m_secondaryName = nau::string{desc.Description}.tostring();
                    return ResultSuccess;
                }
            }
        }

        Result<ID3D12CommandList*> recordProducer(Slot& slot)
        {
            Result<CommandListPtr> list = beginCommands(slot.producerCommands, *m_secondaryDevice.Get());
            if (!list)
            {
                return list.getError();
            }
            Result<TransferSource> output = slot.request.producer->record(*list->get(), slot.request.id);
            if (!output)
            {
                return output.getError();
            }
            slot.source = eastl::move(output->texture);
            if (!slot.source)
            {
                return NauMakeError("The MGPU producer returned an empty texture");
            }
            const D3D12_RESOURCE_DESC desc = slot.source->GetDesc();
            ComPtr<ID3D12Device> sourceDevice;
            if (FAILED(slot.source->GetDevice(COM_ARGS(&sourceDevice))) || sourceDevice.Get() != m_secondaryDevice.Get() ||
                desc.Dimension != m_desc.Dimension || desc.Width != m_desc.Width || desc.Height != m_desc.Height ||
                desc.Format != m_desc.Format || desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1)
            {
                return NauMakeError("The producer texture does not match the MGPU channel or secondary device");
            }

            drv3d_dx12::ComputeCommandList<CommandListPtr> commands{*list};
            drv3d_dx12::BarrierBatcher barriers;
            if (output->state != D3D12_RESOURCE_STATE_COPY_SOURCE)
            {
                barriers.transition(slot.source.Get(), SUBRESOURCE, output->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            }
            barriers.transition(slot.shared.producer.Get(), SUBRESOURCE, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            barriers.execute(commands);
            commands.copyResource(slot.shared.producer.Get(), slot.source.Get());
            if (slot.request.capture)
            {
                slot.request.capture->recordSource(*list->get(), *slot.source.Get());
            }
            barriers.transition(slot.shared.producer.Get(), SUBRESOURCE, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            if (output->state != D3D12_RESOURCE_STATE_COPY_SOURCE)
            {
                barriers.transition(slot.source.Get(), SUBRESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE, output->state);
            }
            barriers.execute(commands);
            if (Result<> closed = check(list->get()->Close(), "Close MGPU producer commands"); !closed)
            {
                return closed.getError();
            }
            return list->get();
        }

        Result<ID3D12CommandList*> recordConsumer(Slot& slot)
        {
            Result<CommandListPtr> list = beginCommands(slot.consumerCommands, *m_primaryDevice.Get());
            if (!list)
            {
                return list.getError();
            }
            drv3d_dx12::CopyCommandList<CommandListPtr> commands{*list};
            drv3d_dx12::BarrierBatcher barriers;
            barriers.transition(slot.shared.consumer.Get(), SUBRESOURCE, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            barriers.transition(slot.destination.Get(), SUBRESOURCE, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            barriers.execute(commands);
            commands.copyResource(slot.destination.Get(), slot.shared.consumer.Get());

            D3D12_RESOURCE_STATES destinationState = D3D12_RESOURCE_STATE_COPY_DEST;
            if (slot.request.capture)
            {
                barriers.transition(slot.destination.Get(), SUBRESOURCE, destinationState, D3D12_RESOURCE_STATE_COPY_SOURCE);
                barriers.execute(commands);
                slot.request.capture->recordDestination(*list->get(), *slot.destination.Get());
                destinationState = D3D12_RESOURCE_STATE_COPY_SOURCE;
            }
            barriers.transition(slot.shared.consumer.Get(), SUBRESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            barriers.transition(slot.destination.Get(), SUBRESOURCE, destinationState, D3D12_RESOURCE_STATE_COMMON);
            barriers.execute(commands);
            if (Result<> closed = check(list->get()->Close(), "Close MGPU consumer commands"); !closed)
            {
                return closed.getError();
            }
            return list->get();
        }

        Result<> start(Slot& slot)
        {
            Result<ID3D12CommandList*> producer = recordProducer(slot);
            if (!producer)
            {
                return producer.getError();
            }
            Result<ID3D12CommandList*> consumer = recordConsumer(slot);
            if (!consumer)
            {
                return consumer.getError();
            }

            const uint64_t transfer = ++m_transfer;
            m_producerProgress.needsSignal = true;
            m_producerQueue.enqueueCommands(1, &*producer);
            const bool sharedSignal = m_producerQueue.enqueueProgressUpdate(m_producerFence.Get(), transfer);
            const bool producerSignal = m_producerProgress.signal(m_producerQueue);
            if (!sharedSignal || !producerSignal)
            {
                return NauMakeError("Could not signal MGPU producer completion");
            }
            m_consumerProgress.needsSignal = true;
            if (!m_consumerQueue.syncWith(m_consumerFence.Get(), transfer))
            {
                return NauMakeError("Could not wait for the MGPU cross-adapter fence on the primary queue");
            }
            m_lastConsumerWait = transfer;
            m_consumerQueue.enqueueCommands(1, &*consumer);
            if (!m_consumerProgress.signal(m_consumerQueue))
            {
                return NauMakeError("Could not signal MGPU consumer completion");
            }
            slot.completion = m_consumerProgress.lastSignal;
            return ResultSuccess;
        }

        Impl* m_nextRetired = nullptr;
        D3D12_RESOURCE_DESC m_desc{};
        drv3d_dx12::DeviceQueue m_producerQueue;
        drv3d_dx12::DeviceQueue m_consumerQueue;
        QueueCompletion m_producerProgress;
        QueueCompletion m_consumerProgress;
        ComPtr<ID3D12Fence> m_producerFence;
        ComPtr<ID3D12Fence> m_consumerFence;
        eastl::array<Slot, SLOT_COUNT> m_slots;
        eastl::array<size_t, SLOT_COUNT> m_submitted{};
        size_t m_first = 0;
        size_t m_pending = 0;
        uint64_t m_transfer = 0;
        uint64_t m_lastConsumerWait = 0;
        bool m_accepting = false;
    };

    class TransferBridge::Impl::RetirementQueue
    {
    public:
        ~RetirementQueue()
        {
            {
                std::lock_guard lock(m_mutex);
                m_stopping = true;
            }
            m_changed.notify_one();
            if (m_worker)
            {
                WaitForSingleObject(m_worker.get(), INFINITE);
            }
        }

        Result<> start()
        {
            std::lock_guard lock(m_mutex);
            if (!m_worker)
            {
                m_worker.reset(reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, runWorker, this, 0, nullptr)));
                if (!m_worker)
                {
                    return NauMakeError("Could not start the MGPU retirement worker (errno {})", errno);
                }
            }
            return ResultSuccess;
        }

        void push(eastl::unique_ptr<Impl> impl)
        {
            {
                std::lock_guard lock(m_mutex);
                impl->m_nextRetired = m_incoming;
                m_incoming = impl.release();
            }
            m_changed.notify_one();
        }

    private:
        static unsigned __stdcall runWorker(void* queue)
        {
            static_cast<RetirementQueue*>(queue)->run();
            return 0;
        }

        void run()
        {
            Impl* pending = nullptr;
            for (;;)
            {
                bool stopping;
                {
                    std::unique_lock lock(m_mutex);
                    const auto changed = [this] { return m_stopping || m_incoming; };
                    if (pending)
                    {
                        m_changed.wait_for(lock, std::chrono::milliseconds(5), changed);
                    }
                    else
                    {
                        m_changed.wait(lock, changed);
                    }
                    stopping = m_stopping;
                    while (m_incoming)
                    {
                        Impl* next = m_incoming;
                        m_incoming = next->m_nextRetired;
                        next->m_nextRetired = pending;
                        pending = next;
                    }
                }

                Impl** current = &pending;
                while (*current)
                {
                    Impl* impl = *current;
                    if (impl->isRetired())
                    {
                        *current = impl->m_nextRetired;
                        delete impl;
                    }
                    else
                    {
                        current = &impl->m_nextRetired;
                    }
                }
                if (stopping)
                {
                    return;
                }
            }
        }

        std::mutex m_mutex;
        std::condition_variable m_changed;
        Impl* m_incoming = nullptr;
        bool m_stopping = false;
        HandlePointer m_worker;
    };

    TransferBridge::Impl::RetirementQueue& TransferBridge::Impl::retirementQueue()
    {
        static RetirementQueue queue;
        return queue;
    }

    TransferBridge::TransferBridge()
    {
        (void)Impl::retirementQueue();
    }

    TransferBridge::~TransferBridge()
    {
        shutdown();
    }

    Result<> TransferBridge::initialize(ID3D12Device* primaryDevice, TextureDesc desc)
    {
        if (m_impl)
        {
            return NauMakeError("Shut down the MGPU bridge before reinitializing it");
        }
        eastl::unique_ptr<Impl> impl = eastl::make_unique<Impl>();
        if (Result<> initialized = impl->initialize(primaryDevice, desc); !initialized)
        {
            return initialized;
        }
        if (Result<> started = Impl::retirementQueue().start(); !started)
        {
            return started;
        }
        m_impl = eastl::move(impl);
        return ResultSuccess;
    }

    ID3D12Device* TransferBridge::primaryDevice() const
    {
        return m_impl ? m_impl->m_primaryDevice.Get() : nullptr;
    }

    ID3D12Device* TransferBridge::secondaryDevice() const
    {
        return m_impl ? m_impl->m_secondaryDevice.Get() : nullptr;
    }

    const char* TransferBridge::primaryAdapterName() const
    {
        return m_impl ? m_impl->m_primaryName.c_str() : "";
    }

    const char* TransferBridge::secondaryAdapterName() const
    {
        return m_impl ? m_impl->m_secondaryName.c_str() : "";
    }

    Result<TransferInput> TransferBridge::createInput(TextureDesc desc) const
    {
        if (!m_impl || !desc.width || !desc.height || desc.format == DXGI_FORMAT_UNKNOWN)
        {
            return NauMakeError("Invalid MGPU input texture or uninitialized bridge");
        }

        SharedTexture shared;
        const D3D12_RESOURCE_DESC texture = CD3DX12_RESOURCE_DESC::Tex2D(desc.format, desc.width, desc.height, 1, 1);
        if (Result<> created = shared.initialize(*secondaryDevice(), *primaryDevice(), texture); !created)
        {
            return created.getError();
        }

        // Keep both heaps alive until the renderer retires its last copy.
        if (Result<> retained = check(shared.consumer->SetPrivateDataInterface(__uuidof(ID3D12Heap), shared.consumerHeap.Get()),
                "Retain the primary input heap"); !retained)
        {
            return retained.getError();
        }
        if (Result<> retained = check(shared.producer->SetPrivateDataInterface(__uuidof(ID3D12Heap), shared.producerHeap.Get()),
                "Retain the secondary input heap"); !retained)
        {
            return retained.getError();
        }
        return TransferInput{eastl::move(shared.consumer), eastl::move(shared.producer)};
    }

    Result<bool> TransferBridge::submit(const TransferRequest& request)
    {
        return m_impl ? m_impl->submit(request) : Result<bool>{NauMakeError("The MGPU bridge is not initialized")};
    }

    Result<eastl::optional<TransferFrame>> TransferBridge::pump()
    {
        if (!m_impl)
        {
            return NauMakeError("The MGPU bridge is not initialized");
        }
        return m_impl->pump();
    }

    Result<> TransferBridge::releaseFrame(size_t slot)
    {
        if (!m_impl)
        {
            return NauMakeError("The MGPU bridge is not initialized");
        }
        return m_impl->releaseFrame(slot);
    }

    void TransferBridge::shutdown()
    {
        if (m_impl)
        {
            Impl::retirementQueue().push(eastl::move(m_impl));
        }
    }
}  // namespace nau::mgpu::bridge
