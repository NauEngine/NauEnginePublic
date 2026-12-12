// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once

#include <cstdint>
#include <memory>

struct ID3D12Device;

// Without NAU_ENABLE_MGPU the header provides inline stubs with the same interface,
// so the calling code is the same whether the module is linked or not.

namespace nau::mgpu::bridge
{
    /**
     * @brief Description of the image returned by TransferBridge::pixels().
     */
    struct TransferInfo
    {
        uint32_t width = 0;
        uint32_t height = 0;

        /**
         * @brief Bytes per row of the image. The pixels are tightly packed RGBA8.
         */
        uint32_t rowPitch = 0;

        /**
         * @brief FNV-1a hash of the pixels the primary adapter received through the shared heap.
         */
        uint64_t checksum = 0;

        /**
         * @brief FNV-1a hash of the pixels the secondary adapter produced.
         */
        uint64_t expectedChecksum = 0;

        /**
         * @brief true when the received pixels are equal to the produced ones and the image is not flat.
         */
        bool checksumMatches = false;
    };

    /**
     * @brief Counters of the transfers made by TransferBridge.
     */
    struct TransferStats
    {
        uint64_t imagesOk = 0;
        uint64_t imagesFailed = 0;

        /**
         * @brief Time from the start of the last image on the secondary adapter to its pixels on the CPU.
         */
        float lastLatencyMs = 0;
    };

    /**
     * @brief State of the Mgpu path for the user interface.
     *
     * The render side publishes it with publishStatus(), any thread reads it with getStatus().
     */
    struct Status
    {
        /**
         * @brief true when the engine is built with NAU_ENABLE_MGPU.
         */
        bool linked = false;

        /**
         * @brief Value of the setEnabled() switch.
         */
        bool enabled = false;

        /**
         * @brief true when two hardware adapters are found and the bridge is initialized.
         */
        bool ready = false;

        char primaryAdapter[128] = {};
        char secondaryAdapter[128] = {};
        char lastError[256] = {};

        /**
         * @brief Images of the secondary adapter delivered to the engine per second.
         */
        float imagesPerSecond = 0;

        /**
         * @brief See TransferStats::lastLatencyMs.
         */
        float latencyMs = 0;

        uint64_t imagesOk = 0;
        uint64_t imagesFailed = 0;
    };

#if defined(NAU_ENABLE_MGPU)

    /**
     * @brief Switches the Mgpu path on or off at run time. It is off by default.
     *
     * @param [in] enabled New state of the switch.
     */
    void setEnabled(bool enabled);

    /**
     * @brief Returns the state of the setEnabled() switch.
     */
    bool isEnabled();

    /**
     * @brief Stores the state of the Mgpu path for getStatus().
     *
     * @param [in] status State to store. The fields linked and enabled are filled by getStatus() itself.
     */
    void publishStatus(const Status& status);

    /**
     * @brief Returns the last published state of the Mgpu path. Can be called from any thread.
     */
    Status getStatus();

    /**
     * @brief Produces an image on the secondary adapter and delivers its pixels to the process through the primary adapter.
     *
     * A compute shader on the secondary adapter draws an animated image. The image is copied into a texture
     * placed in a cross-adapter heap, the primary adapter reads that texture back and the pixels become
     * available on the CPU. Every delivered image is compared with the pixels the secondary adapter produced.
     */
    class TransferBridge
    {
    public:
        TransferBridge();
        ~TransferBridge();

        TransferBridge(const TransferBridge&) = delete;
        TransferBridge& operator=(const TransferBridge&) = delete;

        /**
         * @brief Creates a transfer using Nau's existing DX12 device and another hardware adapter.
         *
         * @param [in] primaryDevice Nau's rendering device. The bridge holds a reference until shutdown.
         * @return false when the bridge can not work, lastError() tells the reason.
         */
        bool initialize(ID3D12Device* primaryDevice);

        /** @brief Creates a primary device for the standalone transfer test. */
        bool initialize();

        /**
         * @brief Collects the arrived images and starts the next one. Never waits for a GPU.
         *
         * @param [in] frameIndex Animation phase of the image that is started.
         * @return true when a new checked image is available in pixels().
         */
        bool pump(uint32_t frameIndex);

        /**
         * @brief Makes one transfer and waits for it.
         *
         * @param [in] frameIndex Animation phase of the image.
         * @return true when the transfer is complete and the received pixels match the produced ones.
         */
        bool update(uint32_t frameIndex);

        /**
         * @brief Tells whether initialize() succeeded and shutdown() was not called after it.
         */
        bool isReady() const;

        /**
         * @brief Waits for both adapters and releases the resources of the transfer.
         */
        void shutdown();

        /**
         * @brief Returns the text of the last error or an empty string.
         */
        const char* lastError() const;

        const char* primaryAdapterName() const;
        const char* secondaryAdapterName() const;

        /**
         * @brief Returns the pixels of the last checked image.
         *
         * @return Tightly packed RGBA8 pixels, info().height rows of info().rowPitch bytes,
         *         or nullptr before initialize().
         */
        const void* pixels() const;

        const TransferInfo& info() const;
        const TransferStats& stats() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };

#else

    inline void setEnabled(bool)
    {
    }

    inline bool isEnabled()
    {
        return false;
    }

    inline void publishStatus(const Status&)
    {
    }

    inline Status getStatus()
    {
        return {};
    }

    class TransferBridge
    {
    public:
        bool initialize(ID3D12Device*)
        {
            return false;
        }

        bool initialize()
        {
            return false;
        }

        bool pump(uint32_t)
        {
            return false;
        }

        bool update(uint32_t)
        {
            return false;
        }

        bool isReady() const
        {
            return false;
        }

        void shutdown()
        {
        }

        const char* lastError() const
        {
            return "Mgpu is not linked (NAU_ENABLE_MGPU is off)";
        }

        const char* primaryAdapterName() const
        {
            return "";
        }

        const char* secondaryAdapterName() const
        {
            return "";
        }

        const void* pixels() const
        {
            return nullptr;
        }

        const TransferInfo& info() const
        {
            return m_info;
        }

        const TransferStats& stats() const
        {
            return m_stats;
        }

    private:
        TransferInfo m_info;
        TransferStats m_stats;
    };

#endif
}  // namespace nau::mgpu::bridge
