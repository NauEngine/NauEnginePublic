#pragma once

/// @file
/// @brief Cross-adapter image transfer for the SceneBase demo.

#include <cstdint>
#include <memory>

namespace nau::mgpu::bridge
{
    struct TransferInfo
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t rowPitch = 0; // bytes per row of pixels(); pixels are tightly packed RGBA8
        uint64_t checksum = 0; // FNV-1a of the pixels GPU1 received through the shared heap
        uint64_t expectedChecksum = 0; // FNV-1a of the pixels GPU2 produced (read back on GPU2)
        // true when the received pixels equal the produced ones bit-exactly and the image is not empty/flat
        bool checksumMatches = false;
    };

    struct TransferStats
    {
        uint64_t imagesOk = 0;
        uint64_t imagesFailed = 0;
        float lastLatencyMs = 0; // start of the image on GPU2 -> its pixels on the CPU
    };

    /// Snapshot for UI: what the Mgpu path is doing right now. The render side publishes it (publishStatus()),
    /// any thread may read it (getStatus()).
    struct Status
    {
        bool linked = false; // built with NAU_ENABLE_MGPU
        bool enabled = false; // the setEnabled() switch
        bool ready = false; // two hardware adapters found, the bridge is initialized
        char primaryAdapter[128] = {};
        char secondaryAdapter[128] = {};
        char lastError[256] = {};
        float imagesPerSecond = 0; // images from GPU2 delivered to Nau per second
        float latencyMs = 0; // see TransferStats::lastLatencyMs
        uint64_t imagesOk = 0;
        uint64_t imagesFailed = 0;
    };

#if defined(NAU_ENABLE_MGPU)

    /// Manual switch of the Mgpu path. Default: false.
    void setEnabled(bool enabled);
    bool isEnabled();

    /// linked and enabled are filled in by getStatus() itself.
    void publishStatus(const Status& status);
    Status getStatus();

    class TransferBridge
    {
    public:
        TransferBridge();
        ~TransferBridge();

        TransferBridge(const TransferBridge&) = delete;
        TransferBridge& operator=(const TransferBridge&) = delete;

        /// @brief Selects the render adapter and a distinct hardware adapter.
        /// @param nauAdapterName Name of the adapter used by Nau.
        /// @return Whether the transfer bridge initialized.
        bool initialize(const char* nauAdapterName);

        /// @brief Collects completed transfers and schedules the next image when a slot is free.
        /// @param frameIndex Animation phase of the next image.
        /// @return Whether a new verified image is available in pixels().
        bool pump(uint32_t frameIndex);

        /// @brief Waits for a complete transfer and verifies the received pixels.
        bool update(uint32_t frameIndex);

        bool isReady() const;
        void shutdown();

        const char* lastError() const;
        const char* primaryAdapterName() const;
        const char* secondaryAdapterName() const;

        /// Tightly packed RGBA8 pixels of the last verified image, info().width * info().height * 4 bytes.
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
        bool initialize(const char*)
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
