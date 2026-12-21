// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once

#include <EASTL/optional.h>
#include <EASTL/shared_ptr.h>
#include <EASTL/unique_ptr.h>

#include "nau/diag/assertion.h"
#include "nau/directx/d3d12.h"
#include "nau/supp/dag_comPtr.h"
#include "nau/utils/result.h"

namespace nau::mgpu::bridge
{
    struct TextureDesc
    {
        uint32_t width;
        uint32_t height;
        DXGI_FORMAT format;
    };

    /** @brief Two views of one shared copy-only input. The caller synchronizes writes and reads. */
    struct TransferInput
    {
        ComPtr<ID3D12Resource> primary;
        ComPtr<ID3D12Resource> secondary;
    };

    struct TransferSource
    {
        ComPtr<ID3D12Resource> texture;
        D3D12_RESOURCE_STATES state;
    };

    class ITransferProducer
    {
    public:
        virtual ~ITransferProducer() = default;

        /**
         * Record the pass on the secondary compute command list and return its output and recorded final state.
         * The texture must belong to the secondary device and match the bridge description. Its state must
         * allow a transition to COPY_SOURCE on this queue. The bridge restores that state after copying.
         * Keep descriptors and other GPU dependencies alive through the producer until its submission completes.
         */
        virtual Result<TransferSource> record(ID3D12GraphicsCommandList& commands, uint64_t id) = 0;
    };

    class ITransferCapture
    {
    public:
        virtual ~ITransferCapture() = default;
        /** Record optional diagnostics while each texture is in COPY_SOURCE. Leave that state intact. */
        virtual void recordSource(ID3D12GraphicsCommandList& commands, ID3D12Resource& texture) = 0;
        virtual void recordDestination(ID3D12GraphicsCommandList& commands, ID3D12Resource& texture) = 0;
    };

    struct TransferRequest
    {
        uint64_t id;
        eastl::shared_ptr<ITransferProducer> producer;
        eastl::shared_ptr<ITransferCapture> capture;
    };

    struct TransferFrame
    {
        uint64_t id;
        size_t slot;
        ComPtr<ID3D12Resource> texture;
        float latencyMs;
    };

    /**
     * Transfers single-mip, single-plane 2D textures without MSAA between hardware DX12 adapters.
     * The format must support row-major cross-adapter resources. Use one caller thread per bridge.
     * Producer and capture objects retained by a submission can be destroyed on the retirement worker.
     */
    class TransferBridge
    {
    public:
        static constexpr size_t SLOT_COUNT = 3;

        TransferBridge();
        ~TransferBridge();
        TransferBridge(const TransferBridge&) = delete;
        TransferBridge& operator=(const TransferBridge&) = delete;

        /** Use the renderer's device or pass nullptr to select a hardware primary device. */
        Result<> initialize(ID3D12Device* primaryDevice, TextureDesc desc);
        ID3D12Device* primaryDevice() const;
        ID3D12Device* secondaryDevice() const;
        const char* primaryAdapterName() const;
        const char* secondaryAdapterName() const;

        /**
         * @brief Allocates a shared input for a primary-to-secondary copy.
         * Complete primary writes before submitting the producer. Reuse the input only after pump() returns its result.
         * @param desc Dimensions and format of the row-major texture.
         * @return Both device views of the input or an allocation error.
         */
        Result<TransferInput> createInput(TextureDesc desc) const;

        /** Enqueue a transfer. Returns false if every slot is queued or held by a consumer. */
        Result<bool> submit(const TransferRequest& request);

        /** Poll the oldest submission without waiting. A result holds a slot and a primary texture in COMMON. */
        Result<eastl::optional<TransferFrame>> pump();

        /**
         * Return a slot obtained from pump() to the pool. Call once per result, after all consumer GPU work
         * is complete and the texture is back in COMMON. The bridge may overwrite the texture after this call.
         */
        Result<> releaseFrame(size_t slot);

        /**
         * Stop accepting submissions and schedule retirement without waiting for the GPU. The worker retains
         * submitted resources through completion or device loss. Consumers keep separate ownership of any
         * textures still used by their own queues. A later initialize() creates a new pool.
         */
        void shutdown();

    private:
        struct Impl;
        eastl::unique_ptr<Impl> m_impl;
    };
}  // namespace nau::mgpu::bridge
