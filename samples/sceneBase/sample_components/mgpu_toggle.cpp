// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "mgpu_toggle.h"

#include <EASTL/algorithm.h>
#include <EASTL/array.h>
#include <atomic>
#include <chrono>
#include <mutex>

#include "nau/3d/dag_drv3d.h"
#include "nau/3d/dag_resPtr.h"
#include "nau/app/global_properties.h"
#include "nau/graphics/core_graphics.h"
#include "nau/input.h"
#include "nau/render/mgpu_transfer_stage.h"
#include "nau/render/render_window.h"
#include "nau/service/service_provider.h"
#include "nau/threading/spin_lock.h"
#include "plasma_pass.h"

namespace nau::sample
{
    namespace
    {
        namespace bridge = mgpu::bridge;
        using Clock = std::chrono::steady_clock;

        constexpr uint32_t ALTERNATE_PERIOD = 30;
        constexpr auto REPORT_PERIOD = std::chrono::seconds(1);

        struct DemoStatus
        {
            eastl::string primaryAdapter;
            eastl::string secondaryAdapter;
            eastl::string error;
            float imagesPerSecond = 0;
            float latencyMs = 0;
            uint64_t images = 0;
            bool ready = false;
        };

        std::atomic<bool> g_enabled{false};
        threading::SpinLock g_statusLock;
        DemoStatus g_status;

        void publish(const DemoStatus& status)
        {
            std::lock_guard lock(g_statusLock);
            g_status = status;
        }

        class MgpuDemo final : public DeviceResetEventHandler
        {
        public:
            ~MgpuDemo() override
            {
                if (m_resetHandlerRegistered)
                {
                    d3d::driver_command(DRV3D_COMMAND_UNREGISTER_DEVICE_RESET_EVENT_HANDLER,
                        static_cast<DeviceResetEventHandler*>(this), nullptr, nullptr);
                }
            }

            void renderFrame(BaseTexture& backBuffer)
            {
                if (m_recovering)
                {
                    return;
                }
                if (!g_enabled.load())
                {
                    if (m_attempted)
                    {
                        stop();
                        m_attempted = false;
                    }
                    return;
                }
                if (!m_attempted)
                {
                    m_attempted = true;
                    if (Result<> initialized = start(); !initialized)
                    {
                        fail(initialized.getError()->what());
                        return;
                    }
                }
                if (!m_status.ready)
                {
                    return;
                }

                if (Result<> updated = update(); !updated)
                {
                    fail(updated.getError()->what());
                    return;
                }

                const bool showPlasma = (m_frame / ALTERNATE_PERIOD) % 2 == 1;
                if (showPlasma && m_displaySlot)
                {
                    DisplaySlot& slot = m_slots[*m_displaySlot];
                    if (!d3d::stretch_rect(slot.image.get(), &backBuffer) || !d3d::issue_event_query(slot.lastUse.get()))
                    {
                        fail("Could not draw or track the MGPU texture");
                        return;
                    }
                }
                ++m_frame;

                const Clock::time_point now = Clock::now();
                if (now - m_lastReport >= REPORT_PERIOD)
                {
                    const float elapsed = std::chrono::duration<float>(now - m_lastReport).count();
                    m_status.imagesPerSecond = static_cast<float>(m_status.images - m_lastImageCount) / elapsed;
                    m_lastImageCount = m_status.images;
                    m_lastReport = now;
                    publish(m_status);
                }
            }

        private:
            struct EventQueryDeleter
            {
                void operator()(d3d::EventQuery* query) const
                {
                    d3d::release_event_query(query);
                }
            };

            struct DisplaySlot
            {
                TexPtr image;
                eastl::unique_ptr<d3d::EventQuery, EventQueryDeleter> lastUse;
                bool acquired = false;
            };

            void preRecovery() override
            {
                m_recovering = true;
                stop();
                m_attempted = false;
            }

            void recovery() override
            {
                m_recovering = false;
            }

            Result<> start()
            {
                auto* device = static_cast<ID3D12Device*>(d3d::get_device());
                if (!device)
                {
                    return NauMakeError("The primary DX12 device is unavailable");
                }
                if (!m_resetHandlerRegistered)
                {
                    if (!d3d::driver_command(DRV3D_COMMAND_REGISTER_DEVICE_RESET_EVENT_HANDLER,
                            static_cast<DeviceResetEventHandler*>(this), nullptr, nullptr))
                    {
                        return NauMakeError("Could not register the MGPU device recovery handler");
                    }
                    m_resetHandlerRegistered = true;
                }
                if (Result<> initialized = m_bridge.initialize(device, mgpu::sample::PLASMA_TEXTURE); !initialized)
                {
                    return initialized;
                }
                Result<eastl::shared_ptr<bridge::ITransferProducer>> producer =
                    mgpu::sample::createPlasmaPass(*m_bridge.secondaryDevice());
                if (!producer)
                {
                    return producer.getError();
                }
                m_producer = eastl::move(*producer);
                m_status.primaryAdapter = m_bridge.primaryAdapterName();
                m_status.secondaryAdapter = m_bridge.secondaryAdapterName();
                m_status.ready = true;
                m_lastReport = Clock::now();
                publish(m_status);
                return ResultSuccess;
            }

            Result<> update()
            {
                for (size_t index = 0; index < m_slots.size(); ++index)
                {
                    DisplaySlot& slot = m_slots[index];
                    if (!slot.acquired || (m_displaySlot && *m_displaySlot == index) ||
                        !d3d::get_event_query_status(slot.lastUse.get(), false))
                    {
                        continue;
                    }
                    if (Result<> released = m_bridge.releaseFrame(index); !released)
                    {
                        return released;
                    }
                    slot.acquired = false;
                }

                for (size_t index = 0; index < m_slots.size(); ++index)
                {
                    Result<eastl::optional<bridge::TransferFrame>> completed = m_bridge.pump();
                    if (!completed)
                    {
                        return completed.getError();
                    }
                    if (!*completed)
                    {
                        break;
                    }
                    const bridge::TransferFrame& frame = **completed;
                    DisplaySlot& slot = m_slots[frame.slot];
                    if (!slot.image)
                    {
                        Drv3dMakeTextureParams params{};
                        params.tex = frame.texture.Get();
                        params.name = u8"mgpu_transfer";
                        params.currentState = RB_NONE;
                        slot.image = dag::make_texture_raw(params);
                        slot.lastUse.reset(d3d::create_event_query());
                        if (!slot.image || !slot.lastUse)
                        {
                            return NauMakeError("Could not import or track the completed MGPU texture");
                        }
                    }
                    slot.acquired = true;
                    m_displaySlot = frame.slot;
                    m_status.latencyMs = frame.latencyMs;
                    ++m_status.images;
                }

                Result<bool> submitted = m_bridge.submit({m_frame, m_producer, {}});
                if (!submitted)
                {
                    return submitted.getError();
                }
                return ResultSuccess;
            }

            void stop()
            {
                m_bridge.shutdown();
                for (DisplaySlot& slot : m_slots)
                {
                    slot = {};
                }
                m_displaySlot.reset();
                m_producer.reset();
                m_status = {};
                m_frame = 0;
                m_lastImageCount = 0;
                publish(m_status);
            }

            void fail(const char* error)
            {
                const eastl::string message{error};
                stop();
                m_status.error = message;
                NAU_LOG_WARNING("MGPU: {}", message.c_str());
                publish(m_status);
            }

            eastl::shared_ptr<bridge::ITransferProducer> m_producer;
            bridge::TransferBridge m_bridge;
            eastl::array<DisplaySlot, bridge::TransferBridge::SLOT_COUNT> m_slots;
            eastl::optional<size_t> m_displaySlot;
            DemoStatus m_status;
            Clock::time_point m_lastReport;
            uint64_t m_frame = 0;
            uint64_t m_lastImageCount = 0;
            bool m_attempted = false;
            bool m_resetHandlerRegistered = false;
            bool m_recovering = false;
        };

        render::MgpuTransferStage createRenderStage()
        {
            return [demo = eastl::make_unique<MgpuDemo>()](BaseTexture& backBuffer)
            {
                demo->renderFrame(backBuffer);
            };
        }
    }

    NAU_IMPLEMENT_DYNAMIC_OBJECT(MgpuToggle)

    void MgpuToggle::installRenderStage()
    {
        render::setMgpuTransferStageFactory(&createRenderStage);
    }

    void MgpuToggle::deactivateComponent()
    {
        g_enabled.store(false);
    }

    void MgpuToggle::updateComponent([[maybe_unused]] float dt)
    {
        if (input::isKeyboardButtonPressed(0, input::Key::M))
        {
            g_enabled.store(!g_enabled.load());
        }

        DemoStatus status;
        {
            std::lock_guard lock(g_statusLock);
            status = g_status;
        }

        const ImVec2 windowSize(400, 200);
        ImGui::SetNextWindowPos(ImVec2(10, eastl::max(10.0f, ImGui::GetIO().DisplaySize.y - windowSize.y - 10)), ImGuiCond_Once);
        ImGui::SetNextWindowSize(windowSize, ImGuiCond_Once);
        ImGui::Begin("MGPU");

        if (!g_enabled.load())
        {
            ImGui::Text("Plasma demo: off");
        }
        else if (!status.ready)
        {
            ImGui::Text("Plasma demo: unavailable");
            ImGui::TextWrapped("%s", status.error.c_str());
        }
        else
        {
            ImGui::Text("Plasma demo: 2 GPUs");
            ImGui::Text("Scene GPU: %s", status.primaryAdapter.c_str());
            ImGui::Text("Second GPU: %s", status.secondaryAdapter.c_str());
            ImGui::Text("Second GPU images/s: %.1f, latency %.1f ms", status.imagesPerSecond, status.latencyMs);
            ImGui::Text("Images delivered: %llu", static_cast<unsigned long long>(status.images));
        }
        ImGui::Text("Scene FPS: %.1f", ImGui::GetIO().Framerate);
        ImGui::Text("M - toggle plasma demo");

        GlobalProperties& properties = getServiceProvider().get<GlobalProperties>();
        if (properties.getValue<bool>("render/ssao/enabled").value_or(false))
        {
            if (render::IRenderWindow::Ptr window = getServiceProvider().get<ICoreGraphics>().getDefaultRenderWindow().lock())
            {
                const render::AmbientOcclusionMode mode = window->getAmbientOcclusionMode();
                const bool requested = properties.getValue<bool>("render/ssao/mgpu").value_or(false);
                const char* gpu = window->usesSecondaryGpuForSsao() ? "GPU1" : (requested ? "GPU0 (GPU1 requested)" : "GPU0");
                ImGui::Separator();
                ImGui::Text("SSAO: %s", mode == render::AmbientOcclusionMode::off ? "off" : gpu);
                ImGui::Text("F7 - display   F8 - toggle SSAO offload");
            }
        }
        ImGui::End();
    }
}  // namespace nau::sample
