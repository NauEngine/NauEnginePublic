// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include <EASTL/array.h>
#include <EASTL/vector.h>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dxgi1_6.h>
#include <thread>

#include "nau/directx/d3dx12.h"
#include "nau/utils/scope_guard.h"
#include "plasma_pass.h"

namespace
{
    namespace bridge = nau::mgpu::bridge;
    using nau::Result;
    using nau::ResultSuccess;
    using Clock = std::chrono::steady_clock;

    constexpr bridge::TextureDesc TEXTURE = nau::mgpu::sample::PLASMA_TEXTURE;
    constexpr UINT ROW_BYTES = TEXTURE.width * 4;
    constexpr size_t SLOT_COUNT = bridge::TransferBridge::SLOT_COUNT;

    struct Readback
    {
        ComPtr<ID3D12Resource> buffer;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        uint64_t size = 0;

        Result<> initialize(ID3D12Device& device)
        {
            const CD3DX12_RESOURCE_DESC texture = CD3DX12_RESOURCE_DESC::Tex2D(TEXTURE.format, TEXTURE.width, TEXTURE.height, 1, 1);
            device.GetCopyableFootprints(&texture, 0, 1, 0, &footprint, nullptr, nullptr, &size);
            const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(size);
            const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_READBACK);
            const HRESULT created = device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, COM_ARGS(&buffer));
            if (FAILED(created))
            {
                return NauMakeError("Create diagnostic readback buffer failed (0x{:08x})", static_cast<uint32_t>(created));
            }
            return ResultSuccess;
        }

        void record(ID3D12GraphicsCommandList& commands, ID3D12Resource& texture) const
        {
            const CD3DX12_TEXTURE_COPY_LOCATION src(&texture, 0);
            const CD3DX12_TEXTURE_COPY_LOCATION dst(buffer.Get(), footprint);
            commands.CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }

        const uint8_t* map() const
        {
            const D3D12_RANGE range{0, static_cast<SIZE_T>(size)};
            void* data = nullptr;
            if (FAILED(buffer->Map(0, &range, &data)))
            {
                return nullptr;
            }
            return static_cast<const uint8_t*>(data) + footprint.Offset;
        }

        void unmap() const
        {
            const D3D12_RANGE range{0, 0};
            buffer->Unmap(0, &range);
        }
    };

    class Capture final : public bridge::ITransferCapture
    {
    public:
        Result<> initialize(bridge::TransferBridge& transfer)
        {
            if (Result<> source = m_source.initialize(*transfer.secondaryDevice()); !source)
            {
                return source;
            }
            return m_destination.initialize(*transfer.primaryDevice());
        }

        void recordSource(ID3D12GraphicsCommandList& commands, ID3D12Resource& texture) override
        {
            m_source.record(commands, texture);
        }

        void recordDestination(ID3D12GraphicsCommandList& commands, ID3D12Resource& texture) override
        {
            m_destination.record(commands, texture);
        }

        Result<> validate(uint64_t id) const
        {
            const uint8_t* source = m_source.map();
            if (!source)
            {
                return NauMakeError("Could not map the source capture for transfer {}", id);
            }
            scope_on_leave { m_source.unmap(); };
            const uint8_t* destination = m_destination.map();
            if (!destination)
            {
                return NauMakeError("Could not map the destination capture for transfer {}", id);
            }
            scope_on_leave { m_destination.unmap(); };

            bool varied = false;
            for (uint32_t row = 0; row < TEXTURE.height; ++row)
            {
                const uint8_t* expected = source + static_cast<size_t>(row) * m_source.footprint.Footprint.RowPitch;
                const uint8_t* actual = destination + static_cast<size_t>(row) * m_destination.footprint.Footprint.RowPitch;
                if (std::memcmp(expected, actual, ROW_BYTES) != 0)
                {
                    return NauMakeError("Transfer {} differs from the producer in row {}", id, row);
                }
                for (uint32_t x = 0; x < ROW_BYTES; x += 4)
                {
                    if (expected[x + 3] != 255)
                    {
                        return NauMakeError("Transfer {} contains an unexpected plasma alpha value", id);
                    }
                    varied |= std::memcmp(expected + x, source, 4) != 0;
                }
            }
            if (!varied)
            {
                return NauMakeError("Transfer {} contains a flat image", id);
            }
            return ResultSuccess;
        }

    private:
        Readback m_source;
        Readback m_destination;
    };

    Result<> testTransfers(bridge::TransferBridge& bridge, uint32_t count, bool capture)
    {
        Result<eastl::shared_ptr<bridge::ITransferProducer>> producer = nau::mgpu::sample::createPlasmaPass(*bridge.secondaryDevice());
        if (!producer)
        {
            return producer.getError();
        }
        eastl::array<eastl::shared_ptr<Capture>, SLOT_COUNT> captures{};
        eastl::array<ComPtr<ID3D12Resource>, SLOT_COUNT> destinations{};
        if (capture)
        {
            for (auto& slot : captures)
            {
                slot = eastl::make_shared<Capture>();
                if (Result<> initialized = slot->initialize(bridge); !initialized)
                {
                    return initialized;
                }
            }
        }

        uint64_t submitted = 0;
        uint64_t received = 0;
        Clock::time_point deadline = Clock::now() + std::chrono::seconds(10);
        const Clock::time_point started = Clock::now();
        while (received < count)
        {
            while (submitted < count && submitted - received < SLOT_COUNT)
            {
                Result<bool> sent = bridge.submit({submitted, *producer, captures[submitted % SLOT_COUNT]});
                if (!sent)
                {
                    return sent.getError();
                }
                if (!*sent)
                {
                    return NauMakeError("A slot was unavailable with only {} transfers in flight", submitted - received);
                }
                ++submitted;
            }
            if (received == 0)
            {
                Result<bool> extra = bridge.submit({submitted, *producer, {}});
                if (!extra)
                {
                    return extra.getError();
                }
                if (*extra)
                {
                    return NauMakeError("The bridge accepted a fourth uncollected transfer");
                }
            }

            Result<eastl::optional<bridge::TransferFrame>> frame = bridge.pump();
            if (!frame)
            {
                return frame.getError();
            }
            if (!*frame)
            {
                if (Clock::now() >= deadline)
                {
                    return NauMakeError("Timed out after receiving {} of {} transfers", received, submitted);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }

            if ((*frame)->id != received || !(*frame)->texture)
            {
                return NauMakeError("Expected completed transfer {}, received {}", received, (*frame)->id);
            }
            const size_t slot = (*frame)->slot;
            if (slot >= destinations.size() || (destinations[slot] && destinations[slot].Get() != (*frame)->texture.Get()))
            {
                return NauMakeError("The MGPU destination changed in slot {}", slot);
            }
            destinations[slot] = (*frame)->texture;
            if (received == 0)
            {
                Result<bool> extra = bridge.submit({submitted, *producer, {}});
                if (!extra)
                {
                    return extra.getError();
                }
                if (*extra)
                {
                    return NauMakeError("The bridge overwrote a texture held by the consumer");
                }
            }
            if (capture)
            {
                if (Result<> validated = captures[received % SLOT_COUNT]->validate(received); !validated)
                {
                    return validated;
                }
            }
            if (Result<> released = bridge.releaseFrame(slot); !released)
            {
                return released;
            }
            ++received;
            deadline = Clock::now() + std::chrono::seconds(10);
        }
        const float elapsed = std::chrono::duration<float>(Clock::now() - started).count();
        std::printf("%llu/%u transfers drained (%s, %.1f transfers/s)\n",
            static_cast<unsigned long long>(received), count, capture ? "pixel verification" : "GPU only", count / elapsed);

        for (size_t slot = 0; slot < SLOT_COUNT; ++slot)
        {
            Result<bool> sent = bridge.submit({count + slot, *producer, captures[slot]});
            if (!sent)
            {
                return sent.getError();
            }
            if (!*sent)
            {
                return NauMakeError("Could not refill the bridge before shutdown");
            }
        }
        eastl::weak_ptr<bridge::ITransferProducer> retainedProducer = *producer;
        producer->reset();
        bridge.shutdown();

        deadline = Clock::now() + std::chrono::seconds(10);
        while (!retainedProducer.expired())
        {
            if (Clock::now() >= deadline)
            {
                return NauMakeError("The bridge did not retire uncollected transfers after shutdown");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return ResultSuccess;
    }

    Result<ComPtr<ID3D12Device>> selectLowPowerDevice()
    {
        ComPtr<IDXGIFactory6> factory;
        if (FAILED(CreateDXGIFactory1(COM_ARGS(&factory))))
        {
            return NauMakeError("Could not create the DXGI adapter factory");
        }
        for (UINT index = 0;; ++index)
        {
            ComPtr<IDXGIAdapter1> adapter;
            const HRESULT found = factory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_MINIMUM_POWER, COM_ARGS(&adapter));
            if (FAILED(found))
            {
                return NauMakeError("No low-power hardware DX12 adapter was found");
            }
            DXGI_ADAPTER_DESC1 desc{};
            ComPtr<ID3D12Device> device;
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, COM_ARGS(&device))))
            {
                return device;
            }
        }
    }

    bool checkDebugMessages(ID3D12InfoQueue& queue)
    {
        bool clean = true;
        for (uint64_t index = 0; index < queue.GetNumStoredMessages(); ++index)
        {
            SIZE_T size = 0;
            if (FAILED(queue.GetMessage(index, nullptr, &size)))
            {
                return false;
            }
            eastl::vector<uint8_t> storage(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (FAILED(queue.GetMessage(index, message, &size)))
            {
                return false;
            }
            if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
            {
                std::fprintf(stderr, "DX12: %s\n", message->pDescription);
                clean = false;
            }
        }
        queue.ClearStoredMessages();
        return clean;
    }
}

int main(int argc, char** argv)
{
    uint32_t count = 120;
    bool debug = false;
    bool capture = true;
    bool lowPowerPrimary = false;
    bool expectUnavailable = false;
    for (int index = 1; index < argc; ++index)
    {
        const char* arg = argv[index];
        if (std::strcmp(arg, "--debug") == 0)
        {
            debug = true;
        }
        else if (std::strcmp(arg, "--gpu-only") == 0)
        {
            capture = false;
        }
        else if (std::strcmp(arg, "--low-power-primary") == 0)
        {
            lowPowerPrimary = true;
        }
        else if (std::strcmp(arg, "--expect-unavailable") == 0)
        {
            expectUnavailable = true;
        }
        else
        {
            const char* end = arg + std::strlen(arg);
            const std::from_chars_result parsed = std::from_chars(arg, end, count);
            if (parsed.ec != std::errc{} || parsed.ptr != end || count < SLOT_COUNT)
            {
                std::fprintf(stderr, "Usage: MgpuBridgeTransferTest [frames >= 3] [--debug] [--gpu-only] [--low-power-primary] [--expect-unavailable]\n");
                return 1;
            }
        }
    }

    if (debug)
    {
        ComPtr<ID3D12Debug> layer;
        if (FAILED(D3D12GetDebugInterface(COM_ARGS(&layer))))
        {
            std::fprintf(stderr, "The DX12 debug layer is unavailable\n");
            return 1;
        }
        layer->EnableDebugLayer();
    }

    ComPtr<ID3D12Device> primary;
    if (lowPowerPrimary)
    {
        Result<ComPtr<ID3D12Device>> selected = selectLowPowerDevice();
        if (!selected)
        {
            std::fprintf(stderr, "%s\n", selected.getError()->what());
            return 2;
        }
        primary = eastl::move(*selected);
    }

    bridge::TransferBridge bridge;
    for (unsigned cycle = 0; cycle < 3; ++cycle)
    {
        if (Result<> initialized = bridge.initialize(primary.Get(), TEXTURE); !initialized)
        {
            std::fprintf(stderr, "%s\n", initialized.getError()->what());
            const bool missingAdapter = std::strcmp(initialized.getError()->what(), "MGPU requires two distinct hardware DX12 adapters") == 0;
            return expectUnavailable && missingAdapter ? 0 : 2;
        }
        if (expectUnavailable)
        {
            std::fprintf(stderr, "Expected the bridge to reject a system without two hardware adapters\n");
            return 1;
        }

        std::printf("Cycle %u: %s -> %s\n", cycle + 1, bridge.secondaryAdapterName(), bridge.primaryAdapterName());
        ComPtr<ID3D12InfoQueue> primaryInfo;
        ComPtr<ID3D12InfoQueue> secondaryInfo;
        if (debug && (FAILED(bridge.primaryDevice()->QueryInterface(COM_ARGS(&primaryInfo))) ||
                      FAILED(bridge.secondaryDevice()->QueryInterface(COM_ARGS(&secondaryInfo)))))
        {
            std::fprintf(stderr, "Could not query the DX12 debug message queues\n");
            return 1;
        }

        if (Result<> tested = testTransfers(bridge, count, capture); !tested)
        {
            std::fprintf(stderr, "%s\n", tested.getError()->what());
            return 1;
        }
        if (debug)
        {
            const bool primaryClean = checkDebugMessages(*primaryInfo.Get());
            const bool secondaryClean = checkDebugMessages(*secondaryInfo.Get());
            if (!primaryClean || !secondaryClean)
            {
                return 1;
            }
        }
        std::printf("Cycle %u: shutdown passed with three uncollected transfers\n", cycle + 1);
    }
    return 0;
}
