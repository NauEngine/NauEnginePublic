// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.


#include "./mgpu_toggle.h"

#include <algorithm>

#include "./settings_panel.h"
#include "nau/input.h"
#include "nau/mgpu/bridge/mgpu_bridge.h"

namespace nau::sample
{
    NAU_IMPLEMENT_DYNAMIC_OBJECT(MgpuToggle)

    MgpuToggle::~MgpuToggle()
    {
        SettingsPanel::removeSections(this);
    }

    void MgpuToggle::onComponentActivated()
    {
        SettingsPanel::addSection(this, "MGPU", 10, [this](SettingsPanel& panel)
        {
            drawSection(panel);
        }, true);
    }

    void MgpuToggle::onComponentDeactivated()
    {
        SettingsPanel::removeSections(this);
    }

    void MgpuToggle::updateComponent([[maybe_unused]] float dt)
    {
        using namespace nau::input;
        namespace bridge = nau::mgpu::bridge;

        // Chords: M+S - shadows on GPU1 on/off, M+U - UI layer on GPU1 on/off.
        const bool mDown = isKeyboardButtonHold(0, input::Key::M) || isKeyboardButtonPressed(0, input::Key::M);
        if (mDown && isKeyboardButtonPressed(0, input::Key::S))
        {
            bridge::setEnabled(!bridge::isEnabled());
        }
        if (mDown && isKeyboardButtonPressed(0, input::Key::U))
        {
            bridge::setUiLayerEnabled(!bridge::isUiLayerEnabled());
        }
    }

    void MgpuToggle::drawSection(SettingsPanel& panel)
    {
        namespace bridge = nau::mgpu::bridge;
        const bridge::Status status = bridge::getStatus();

        if (panel.item("Mode", "gpu mgpu shadow cascades second"))
        {
            if (!status.linked)
            {
                ImGui::Text("Mode: 1 GPU (built without NAU_ENABLE_MGPU)");
            }
            else if (!status.enabled)
            {
                ImGui::Text("Mode: 1 GPU (MGPU switched off)");
            }
            else if (!status.ready)
            {
                ImGui::Text("Mode: 1 GPU (second GPU not available)");
                ImGui::TextWrapped("%s", status.lastError);
            }
            else
            {
                ImGui::Text("Mode: 2 GPU, shadow cascades: %s",
                            status.shadowsFromSecondGpu ? "second GPU" : "Nau (no atlas from the second GPU)");
            }
        }

        if (status.linked && panel.item("Shadows on the second GPU", "switch on off key M mgpu"))
        {
            bool enabled = bridge::isEnabled();
            if (ImGui::Checkbox("Shadows on the second GPU (M+S)", &enabled))
            {
                bridge::setEnabled(enabled);
            }
        }

        if (status.linked && panel.item("UI layer on the second GPU", "switch on off key M U mgpu ui imgui"))
        {
            bool enabled = bridge::isUiLayerEnabled();
            if (ImGui::Checkbox("UI layer on the second GPU (M+U)", &enabled))
            {
                bridge::setUiLayerEnabled(enabled);
            }
        }

        if (status.linked && status.enabled && status.ready)
        {
            if (panel.item("Adapters", "scene gpu shadow gpu nvidia amd video card"))
            {
                ImGui::Text("Scene GPU:  %s", status.primaryAdapter);
                ImGui::Text("Shadow GPU: %s", status.secondaryAdapter);
            }
            if (panel.item("Shadow atlases", "atlases latency age draws completed skipped failed"))
            {
                ImGui::Text("Atlases/s: %.1f, latency %.1f ms, atlas age %u frames", status.atlasesPerSecond, status.latencyMs,
                            status.atlasAgeFrames);
                ImGui::Text("Draws: %u, completed %llu, skipped (busy) %llu, failed %llu", status.drawCount,
                            static_cast<unsigned long long>(status.atlasesCompleted),
                            static_cast<unsigned long long>(status.skippedBusy), static_cast<unsigned long long>(status.failed));
            }
        }

        // DOF has its own switches and may run on the second GPU while the shadow path is off.
        if (status.linked && panel.item("DOF status", "depth of field gpu0 gpu1 second gpu"))
        {
            if (!status.dofEnabled)
            {
                ImGui::Text("DOF: off");
            }
            else if (status.dofFromSecondGpu)
            {
                ImGui::Text("DOF: gpu1 (second GPU)");
            }
            else if (status.dofSecondGpuRequested)
            {
                ImGui::Text("DOF: gpu0 (second GPU requested, not used)");
            }
            else
            {
                ImGui::Text("DOF: gpu0 (Nau)");
            }
        }

        // ImGui's frame rate is the one of the update loop; Nau renders with vsync unless NAU_VSYNC=0.
        if (panel.item("FPS", "frame rate scene update loop"))
        {
            if (status.linked)
            {
                ImGui::Text("Scene FPS: %.1f (update loop %.1f)", status.sceneFramesPerSecond, ImGui::GetIO().Framerate);
            }
            else
            {
                ImGui::Text("Update loop FPS: %.1f", ImGui::GetIO().Framerate);
            }
        }

        if (status.linked && panel.item("Keys", "F6 F7 F8 F9 M blur ui layer dof shortcuts hotkeys"))
        {
            ImGui::TextDisabled("F7 - UI layer, F6 - UI layer blur");
            ImGui::TextDisabled("M+S - shadows on GPU1, M+U - UI layer on GPU1");
            ImGui::TextDisabled("F9 - DOF on/off, F8 - DOF on the second GPU");
        }
    }
}  // namespace nau::sample
