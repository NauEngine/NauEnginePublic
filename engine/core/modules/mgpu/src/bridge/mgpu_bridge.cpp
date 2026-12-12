// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "nau/mgpu/bridge/mgpu_bridge.h"

#include "nau/platform/windows/windows_headers.h"
#include "drv3d_DX12/device.h"
#include "nau/utils/dag_hash.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iterator>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <utf8.h>

#include "mgpu_plasma_bytecode.h"

namespace nau::mgpu::bridge
{
    namespace
    {
        using namespace drv3d_dx12;
        using Clock = std::chrono::steady_clock;
        using CommandListPtr = VersionedPtr<ID3D12GraphicsCommandList>;

        constexpr uint32_t WIDTH = 640;
        constexpr uint32_t HEIGHT = 360;
        constexpr uint32_t BYTES_PER_PIXEL = 4;
        constexpr uint32_t PLASMA_WAVES = 64;
        constexpr uint32_t GROUP_SIZE = 8;
        constexpr size_t SLOT_COUNT = 3;
        constexpr DXGI_FORMAT FORMAT = DXGI_FORMAT_R8G8B8A8_UNORM;

        std::atomic<bool> g_enabled{false};
        std::mutex g_statusMutex;
        Status g_status;

        void check(HRESULT result, const char* operation)
        {
            if (FAILED(result))
            {
                const char* const description = dxgi_error_code_to_string(result);
                throw std::runtime_error(fmt::format("{} failed (0x{:08X}) {}", operation, static_cast<uint32_t>(result), description));
            }
        }

        template <class T>
        void openShared(ID3D12Device& source, T& object, ID3D12Device& destination, ComPtr<T>& opened)
        {
            HANDLE handle = nullptr;
            check(source.CreateSharedHandle(&object, nullptr, GENERIC_ALL, nullptr, &handle), "CreateSharedHandle");
            const HandlePointer sharedHandle{handle};
            check(destination.OpenSharedHandle(sharedHandle.get(), COM_ARGS(&opened)), "OpenSharedHandle");
        }

        std::string adapterName(const DXGI_ADAPTER_DESC1& desc)
        {
            const std::wstring_view name = desc.Description;
            std::string utf8Name;
            utf8::utf16to8(name.begin(), name.end(), std::back_inserter(utf8Name));
            return utf8Name;
        }

        DeviceQueue createQueue(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type)
        {
            D3D12_COMMAND_QUEUE_DESC desc = {};
            desc.Type = type;
            ComPtr<ID3D12CommandQueue> queue;
            check(device.CreateCommandQueue(&desc, COM_ARGS(&queue)), "CreateCommandQueue");
            return DeviceQueue{eastl::move(queue)};
        }

        template <D3D12_COMMAND_LIST_TYPE Type>
        CommandListPtr beginCommands(CommandStreamSet<CommandListPtr, Type>& stream, ID3D12Device* device)
        {
            if (!stream.frameReset())
            {
                throw std::runtime_error("could not reset the MGPU command allocator");
            }

            CommandListPtr list = stream.allocateList(device);
            if (!list)
            {
                throw std::runtime_error("could not obtain the MGPU command list");
            }

            return list;
        }

        ComPtr<ID3D12Resource> createResource(ID3D12Device& device, const D3D12_RESOURCE_DESC& desc,
            D3D12_HEAP_TYPE heapType, D3D12_RESOURCE_STATES state)
        {
            const CD3DX12_HEAP_PROPERTIES heap(heapType);
            ComPtr<ID3D12Resource> resource;
            check(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, COM_ARGS(&resource)),
                "CreateCommittedResource");
            return resource;
        }

        // The two placed textures address the same bytes. Each adapter needs its own heap and texture interface.
        struct SharedTexture
        {
            ComPtr<ID3D12Heap> producerHeap;
            ComPtr<ID3D12Heap> consumerHeap;
            ComPtr<ID3D12Resource> producer;
            ComPtr<ID3D12Resource> consumer;

            void initialize(ID3D12Device& secondary, ID3D12Device& primary, D3D12_RESOURCE_DESC desc)
            {
                desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
                const auto secondaryAllocation = secondary.GetResourceAllocationInfo(0, 1, &desc);
                const auto primaryAllocation = primary.GetResourceAllocationInfo(0, 1, &desc);
                const UINT64 sizeInBytes = std::max(secondaryAllocation.SizeInBytes, primaryAllocation.SizeInBytes);
                if (sizeInBytes == std::numeric_limits<UINT64>::max())
                {
                    throw std::runtime_error("one of the adapters rejected the cross-adapter texture description");
                }
                const CD3DX12_HEAP_DESC heap(sizeInBytes, D3D12_HEAP_TYPE_DEFAULT, 0,
                    D3D12_HEAP_FLAG_SHARED | D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER);

                check(primary.CreateHeap(&heap, COM_ARGS(&consumerHeap)), "Create cross-adapter heap");
                openShared(primary, *consumerHeap.Get(), secondary, producerHeap);
                check(secondary.CreatePlacedResource(producerHeap.Get(), 0, &desc,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, COM_ARGS(&producer)), "Place producer texture");
                check(primary.CreatePlacedResource(consumerHeap.Get(), 0, &desc,
                    D3D12_RESOURCE_STATE_COMMON, nullptr, COM_ARGS(&consumer)), "Place consumer texture");
            }
        };

        uint64_t fnv1a(const std::vector<uint8_t>& data)
        {
            uint64_t hash = FNV1Params<64>::offset_basis;
            for (const uint8_t byte : data)
            {
                hash = fnv1a_step<64>(byte, hash);
            }
            return hash;
        }

        bool looksLikePlasma(const std::vector<uint8_t>& image)
        {
            uint8_t lo[3] = {255, 255, 255};
            uint8_t hi[3] = {0, 0, 0};
            for (size_t i = 0; i < image.size(); i += BYTES_PER_PIXEL * 97)
            {
                if (image[i + 3] != 255)
                {
                    return false;
                }
                for (size_t c = 0; c < 3; ++c)
                {
                    lo[c] = std::min(lo[c], image[i + c]);
                    hi[c] = std::max(hi[c], image[i + c]);
                }
            }
            return hi[0] - lo[0] > 32 || hi[1] - lo[1] > 32 || hi[2] - lo[2] > 32;
        }
    }  // namespace

    void setEnabled(bool enabled)
    {
        g_enabled.store(enabled);
    }

    bool isEnabled()
    {
        return g_enabled.load();
    }

    void publishStatus(const Status& status)
    {
        std::lock_guard lock(g_statusMutex);
        g_status = status;
    }

    Status getStatus()
    {
        std::lock_guard lock(g_statusMutex);
        Status status = g_status;
        status.linked = true;
        status.enabled = g_enabled.load();
        return status;
    }

    struct TransferBridge::Impl
    {
        struct Slot
        {
            SharedTexture shared;
            ComPtr<ID3D12Resource> receivedReadback;
            ComPtr<ID3D12Resource> producedReadback;
            CommandStreamSet<CommandListPtr, D3D12_COMMAND_LIST_TYPE_COMPUTE> producerCommands;
            CommandStreamSet<CommandListPtr, D3D12_COMMAND_LIST_TYPE_COPY> consumerCommands;
            uint64_t completion = 0;
            Clock::time_point started;
        };

        bool ready = false;
        std::string error;
        std::string primaryName;
        std::string secondaryName;

        ComPtr<ID3D12Device> primaryDevice;
        ComPtr<ID3D12Device2> secondaryDevice;
        DeviceQueue primaryQueue;
        DeviceQueue secondaryQueue;
        AsyncProgress primaryProgress;
        AsyncProgress secondaryProgress;
        ComPtr<ID3D12Fence> producerFence;
        ComPtr<ID3D12Fence> consumerFence;

        ComPtr<ID3D12Resource> sourceTexture;
        ManagedDescriptorHeapBase plasmaDescriptors;
        ComputePipelineSignature plasmaSignature;
        ComPtr<ID3D12PipelineState> plasmaPipeline;
        BarrierBatcher barriers;

        std::array<Slot, SLOT_COUNT> slots;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
        UINT64 transferSize = 0;

        std::vector<uint8_t> pixels;
        std::vector<uint8_t> receivedPixels;
        std::vector<uint8_t> producedPixels;
        TransferInfo info;
        TransferStats stats;

        void selectDevices(ID3D12Device* engineDevice)
        {
            ComPtr<IDXGIFactory4> factory;
            check(CreateDXGIFactory1(COM_ARGS(&factory)), "CreateDXGIFactory1");
            ComPtr<IDXGIFactory6> preferenceFactory;
            factory->QueryInterface(COM_ARGS(&preferenceFactory));
            primaryDevice = engineDevice;
            if (primaryDevice)
            {
                ComPtr<IDXGIAdapter1> adapter;
                check(factory->EnumAdapterByLuid(primaryDevice->GetAdapterLuid(), COM_ARGS(&adapter)), "Find Nau's adapter by LUID");
                DXGI_ADAPTER_DESC1 desc = {};
                check(adapter->GetDesc1(&desc), "Get Nau's adapter description");
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
                {
                    throw std::runtime_error("MGPU requires a hardware primary adapter");
                }
                primaryName = adapterName(desc);
            }

            for (UINT index = 0;; ++index)
            {
                ComPtr<IDXGIAdapter1> adapter;
                const HRESULT enumerated = preferenceFactory ? preferenceFactory->EnumAdapterByGpuPreference(
                    index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, COM_ARGS(&adapter)) : factory->EnumAdapters1(index, &adapter);
                if (enumerated == DXGI_ERROR_NOT_FOUND)
                {
                    break;
                }
                check(enumerated, "EnumAdapters1");
                DXGI_ADAPTER_DESC1 desc = {};
                check(adapter->GetDesc1(&desc), "Get adapter description");

                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
                {
                    continue;
                }

                if (!primaryDevice)
                {
                    if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, COM_ARGS(&primaryDevice))))
                    {
                        primaryName = adapterName(desc);
                    }
                }
                else
                {
                    const LUID primaryLuid = primaryDevice->GetAdapterLuid();
                    if (desc.AdapterLuid.LowPart == primaryLuid.LowPart && desc.AdapterLuid.HighPart == primaryLuid.HighPart)
                    {
                        continue;
                    }
                    if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, COM_ARGS(&secondaryDevice))))
                    {
                        secondaryName = adapterName(desc);
                        return;
                    }
                }
            }
            throw std::runtime_error("MGPU requires two distinct DX12 hardware adapters");
        }

        void createPlasmaPipeline()
        {
            constexpr auto heapType = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            plasmaDescriptors = ManagedDescriptorHeapBase(secondaryDevice.Get(),
                secondaryDevice->GetDescriptorHandleIncrementSize(heapType), 1, heapType);
            if (!plasmaDescriptors.getHandle())
            {
                throw std::runtime_error("could not create the plasma descriptor heap on the secondary adapter");
            }
            secondaryDevice->CreateUnorderedAccessView(sourceTexture.Get(), nullptr, nullptr, plasmaDescriptors.getCpuAddress(0));

            check(secondaryDevice->CreateRootSignature(0, g_mgpuPlasmaBytecode, sizeof(g_mgpuPlasmaBytecode),
                COM_ARGS(&plasmaSignature.signature)), "Create plasma root signature");

            ComputeShaderModule shader;
            shader.debugName = "MGPU plasma";
            shader.header.shaderType = static_cast<uint16_t>(dxil::ShaderStage::COMPUTE);
            shader.byteCodeSize = sizeof(g_mgpuPlasmaBytecode);
            shader.ident = {ShaderHashValue::calculate(g_mgpuPlasmaBytecode, shader.byteCodeSize),
                static_cast<uint32_t>(shader.byteCodeSize)};
            shader.byteCode = eastl::make_unique<uint8_t[]>(shader.byteCodeSize);
            std::memcpy(shader.byteCode.get(), g_mgpuPlasmaBytecode, shader.byteCodeSize);

            // The scene's pipeline cache belongs to the primary device.
            PipelineCache cache;
            backend::PipelineNameGenerator names;
            constexpr auto onError = RecoverablePipelineCompileBehavior::REPORT_ERROR;
            ComputePipeline pipeline(plasmaSignature, eastl::move(shader), secondaryDevice.Get(), cache, onError, false, names);
            plasmaPipeline = pipeline.loadAndGetHandle(secondaryDevice.Get(), cache, onError, false, names);
            if (!plasmaPipeline)
            {
                throw std::runtime_error("could not create the plasma compute pipeline on the secondary adapter");
            }
        }

        bool initialize(ID3D12Device* engineDevice)
        {
            if (ready)
            {
                return true;
            }

            release();
            primaryName.clear();
            secondaryName.clear();
            stats = {};
            info = {};
            try
            {
                selectDevices(engineDevice);
                secondaryQueue = createQueue(*secondaryDevice.Get(), D3D12_COMMAND_LIST_TYPE_COMPUTE);
                primaryQueue = createQueue(*primaryDevice.Get(), D3D12_COMMAND_LIST_TYPE_COPY);
                if (!secondaryProgress.reset(secondaryDevice.Get(), L"MGPU compute completion") ||
                    !primaryProgress.reset(primaryDevice.Get(), L"MGPU copy completion"))
                {
                    throw std::runtime_error("could not create the MGPU queue completion fences");
                }

                check(primaryDevice->CreateFence(0, D3D12_FENCE_FLAG_SHARED | D3D12_FENCE_FLAG_SHARED_CROSS_ADAPTER,
                    COM_ARGS(&consumerFence)), "Create cross-adapter fence");
                openShared(*primaryDevice.Get(), *consumerFence.Get(), *secondaryDevice.Get(), producerFence);

                const auto textureDesc = CD3DX12_RESOURCE_DESC::Tex2D(
                    FORMAT, WIDTH, HEIGHT, 1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                sourceTexture = createResource(*secondaryDevice.Get(), textureDesc, D3D12_HEAP_TYPE_DEFAULT,
                    D3D12_RESOURCE_STATE_COMMON);
                createPlasmaPipeline();

                secondaryDevice->GetCopyableFootprints(&textureDesc, 0, 1, 0, &footprint, nullptr, nullptr, &transferSize);
                const auto bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(transferSize);
                for (Slot& slot : slots)
                {
                    slot.shared.initialize(*secondaryDevice.Get(), *primaryDevice.Get(), textureDesc);
                    slot.producedReadback = createResource(*secondaryDevice.Get(), bufferDesc, D3D12_HEAP_TYPE_READBACK,
                        D3D12_RESOURCE_STATE_COPY_DEST);
                    slot.receivedReadback = createResource(*primaryDevice.Get(), bufferDesc, D3D12_HEAP_TYPE_READBACK,
                        D3D12_RESOURCE_STATE_COPY_DEST);
                    slot.producerCommands.init(secondaryDevice.Get());
                    slot.consumerCommands.init(primaryDevice.Get());
                    if (!slot.producerCommands.pool || !slot.consumerCommands.pool)
                    {
                        throw std::runtime_error("could not create the MGPU command allocators");
                    }
                }

                const size_t imageSize = static_cast<size_t>(WIDTH) * HEIGHT * BYTES_PER_PIXEL;
                pixels.assign(imageSize, 0);
                receivedPixels.resize(imageSize);
                producedPixels.resize(imageSize);
                info.width = WIDTH;
                info.height = HEIGHT;
                info.rowPitch = WIDTH * BYTES_PER_PIXEL;

                error.clear();
                ready = true;
                return true;
            }
            catch (const std::exception& e)
            {
                error = e.what();
                release();
                return false;
            }
        }

        ID3D12CommandList* recordProducer(Slot& slot, uint32_t phase)
        {
            CommandListPtr list = beginCommands(slot.producerCommands, secondaryDevice.Get());
            ComputeCommandList<CommandListPtr> commands{list};
            constexpr SubresourceIndex subresource = SubresourceIndex::make(0);

            barriers.transition(sourceTexture.Get(), subresource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            barriers.execute(commands);
            commands.setPipelineState(plasmaPipeline.Get());
            commands.setComputeRootSignature(plasmaSignature.signature.Get());
            ID3D12DescriptorHeap* const heaps[] = {plasmaDescriptors.getHandle()};
            commands.setDescriptorHeaps(1, heaps);
            const uint32_t params[] = {phase, WIDTH, HEIGHT, PLASMA_WAVES};
            commands.setComputeRoot32BitConstants(0, 4, params, 0);
            commands.setComputeRootDescriptorTable(1, plasmaDescriptors.getGpuAddress(0));
            commands.dispatch((WIDTH + GROUP_SIZE - 1) / GROUP_SIZE, (HEIGHT + GROUP_SIZE - 1) / GROUP_SIZE, 1);

            barriers.transition(sourceTexture.Get(), subresource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            barriers.transition(slot.shared.producer.Get(), subresource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            barriers.execute(commands);
            const CD3DX12_TEXTURE_COPY_LOCATION source(sourceTexture.Get(), 0);
            const CD3DX12_TEXTURE_COPY_LOCATION produced(slot.producedReadback.Get(), footprint);
            commands.copyTextureRegion(&produced, 0, 0, 0, &source, nullptr);
            commands.copyResource(slot.shared.producer.Get(), sourceTexture.Get());

            barriers.transition(slot.shared.producer.Get(), subresource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
            barriers.transition(sourceTexture.Get(), subresource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            barriers.execute(commands);
            check(list->Close(), "Close producer command list");
            return list.get();
        }

        ID3D12CommandList* recordConsumer(Slot& slot)
        {
            CommandListPtr list = beginCommands(slot.consumerCommands, primaryDevice.Get());
            CopyCommandList<CommandListPtr> commands{list};

            // The copy queue promotes the shared texture from COMMON and decays it back after execution.
            const CD3DX12_TEXTURE_COPY_LOCATION source(slot.shared.consumer.Get(), 0);
            const CD3DX12_TEXTURE_COPY_LOCATION received(slot.receivedReadback.Get(), footprint);
            commands.copyTextureRegion(&received, 0, 0, 0, &source, nullptr);
            check(list->Close(), "Close consumer command list");
            return list.get();
        }

        void start(Slot& slot, uint32_t phase)
        {
            slot.started = Clock::now();
            ID3D12CommandList* producer = recordProducer(slot, phase);
            ID3D12CommandList* consumer = recordConsumer(slot);

            const uint64_t completion = primaryProgress.expectedProgress() + 1;
            secondaryQueue.enqueueCommands(1, &producer);
            if (!secondaryQueue.enqueueProgressUpdate(producerFence.Get(), completion) ||
                !primaryQueue.syncWith(consumerFence.Get(), completion))
            {
                throw std::runtime_error("could not synchronize MGPU queues with the cross-adapter fence");
            }

            primaryQueue.enqueueCommands(1, &consumer);
            if (!primaryProgress.enqueueAdvance(primaryQueue))
            {
                throw std::runtime_error("could not signal MGPU copy completion");
            }
            slot.completion = completion;
        }

        void readBack(ID3D12Resource& buffer, std::vector<uint8_t>& destination) const
        {
            const D3D12_RANGE readRange = {0, static_cast<SIZE_T>(transferSize)};
            void* mapped = nullptr;
            check(buffer.Map(0, &readRange, &mapped), "Map MGPU readback buffer");
            const auto* source = static_cast<const uint8_t*>(mapped) + footprint.Offset;
            for (size_t y = 0; y < HEIGHT; ++y)
            {
                std::memcpy(destination.data() + y * info.rowPitch, source + y * footprint.Footprint.RowPitch, info.rowPitch);
            }
            const D3D12_RANGE noWrite = {0, 0};
            buffer.Unmap(0, &noWrite);
        }

        // Primary completion implies that both adapters have finished using the slot.
        bool collect(Slot& slot)
        {
            readBack(*slot.receivedReadback.Get(), receivedPixels);
            readBack(*slot.producedReadback.Get(), producedPixels);
            slot.completion = 0;

            info.checksum = fnv1a(receivedPixels);
            info.expectedChecksum = fnv1a(producedPixels);
            const bool transported = receivedPixels == producedPixels;
            info.checksumMatches = transported && looksLikePlasma(producedPixels);
            stats.lastLatencyMs = std::chrono::duration<float, std::milli>(Clock::now() - slot.started).count();

            if (!info.checksumMatches)
            {
                ++stats.imagesFailed;
                error = transported ? "image of the secondary adapter is empty or flat" :
                    "pixels received on the primary adapter differ from the pixels the secondary adapter produced";
                return false;
            }

            ++stats.imagesOk;
            pixels.swap(receivedPixels);
            return true;
        }

        uint64_t completedTransfers()
        {
            check(secondaryDevice->GetDeviceRemovedReason(), "MGPU secondary device");
            const uint64_t completed = primaryProgress.currentProgress();
            if (completed == std::numeric_limits<uint64_t>::max())
            {
                throw std::runtime_error("MGPU primary device was removed");
            }
            return completed;
        }

        bool pump(uint32_t frameIndex)
        {
            if (!ready)
            {
                return false;
            }

            error.clear();
            try
            {
                bool newImage = false;
                const uint64_t completed = completedTransfers();
                for (;;)
                {
                    Slot* oldest = nullptr;
                    for (Slot& slot : slots)
                    {
                        if (slot.completion != 0 && slot.completion <= completed &&
                            (oldest == nullptr || slot.completion < oldest->completion))
                        {
                            oldest = &slot;
                        }
                    }
                    if (oldest == nullptr)
                    {
                        break;
                    }
                    newImage = collect(*oldest) || newImage;
                }

                for (Slot& slot : slots)
                {
                    if (slot.completion == 0)
                    {
                        start(slot, frameIndex);
                        break;
                    }
                }

                return newImage;
            }
            catch (const std::exception& e)
            {
                return fail(e.what());
            }
        }

        bool update(uint32_t frameIndex)
        {
            if (!ready)
            {
                return false;
            }

            error.clear();
            try
            {
                // Retire any transfers started by pump before issuing the blocking transfer.
                waitForTransfers();
                for (Slot& slot : slots)
                {
                    slot.completion = 0;
                }

                Slot& slot = slots.front();
                start(slot, frameIndex);
                waitForTransfers();
                return collect(slot);
            }
            catch (const std::exception& e)
            {
                return fail(e.what());
            }
        }

        void waitForTransfers()
        {
            const uint64_t expected = primaryProgress.expectedProgress();
            if (completedTransfers() < expected && !primaryProgress.waitForProgress(expected, nullptr))
            {
                throw std::runtime_error("could not wait for MGPU copy completion");
            }
            completedTransfers();
        }

        bool fail(const char* message)
        {
            // An error may occur after a submission. Retain all its resources until shutdown drains the queues.
            ready = false;
            info.checksumMatches = false;
            ++stats.imagesFailed;
            error = message;
            return false;
        }

        void release()
        {
            ready = false;

            // Signal after the last submission, including a producer that failed before signaling the shared fence.
            if (secondaryProgress && secondaryProgress.enqueueAdvance(secondaryQueue))
            {
                secondaryProgress.waitForProgress(secondaryProgress.expectedProgress(), nullptr);
            }
            if (primaryProgress && primaryProgress.enqueueAdvance(primaryQueue))
            {
                primaryProgress.waitForProgress(primaryProgress.expectedProgress(), nullptr);
            }

            slots = {};
            barriers = {};
            plasmaPipeline.Reset();
            plasmaSignature.signature.Reset();
            plasmaDescriptors = {};
            sourceTexture.Reset();
            producerFence.Reset();
            consumerFence.Reset();
            primaryProgress.reset();
            secondaryProgress.reset();
            primaryQueue = {};
            secondaryQueue = {};
            primaryDevice.Reset();
            secondaryDevice.Reset();
            pixels.clear();
        }
    };

    TransferBridge::TransferBridge() :
        m_impl(std::make_unique<Impl>())
    {
    }

    TransferBridge::~TransferBridge()
    {
        shutdown();
    }

    bool TransferBridge::initialize(ID3D12Device* primaryDevice)
    {
        if (primaryDevice == nullptr)
        {
            m_impl->error = "Nau's DX12 device is unavailable";
            return false;
        }
        return m_impl->initialize(primaryDevice);
    }

    bool TransferBridge::initialize()
    {
        return m_impl->initialize(nullptr);
    }

    bool TransferBridge::pump(uint32_t frameIndex)
    {
        return m_impl->pump(frameIndex);
    }

    bool TransferBridge::update(uint32_t frameIndex)
    {
        return m_impl->update(frameIndex);
    }

    bool TransferBridge::isReady() const
    {
        return m_impl->ready;
    }

    void TransferBridge::shutdown()
    {
        m_impl->release();
    }

    const char* TransferBridge::lastError() const
    {
        return m_impl->error.c_str();
    }

    const char* TransferBridge::primaryAdapterName() const
    {
        return m_impl->primaryName.c_str();
    }

    const char* TransferBridge::secondaryAdapterName() const
    {
        return m_impl->secondaryName.c_str();
    }

    const void* TransferBridge::pixels() const
    {
        return m_impl->pixels.empty() ? nullptr : m_impl->pixels.data();
    }

    const TransferInfo& TransferBridge::info() const
    {
        return m_impl->info;
    }

    const TransferStats& TransferBridge::stats() const
    {
        return m_impl->stats;
    }
}  // namespace nau::mgpu::bridge
