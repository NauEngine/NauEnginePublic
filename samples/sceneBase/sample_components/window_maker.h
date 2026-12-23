// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once

#include "nau/app/platform_window.h"
#include "nau/render/render_window.h"
#include "nau/scene/components/component.h"
#include "nau/scene/components/component_life_cycle.h"

namespace nau::sample
{
    class WindowMaker final : public scene::Component,
                              public scene::IComponentUpdate
    {
    public:
        NAU_OBJECT(WindowMaker, scene::Component, scene::IComponentUpdate)
        NAU_DECLARE_DYNAMIC_OBJECT

        ~WindowMaker() override;

    private:
        void updateComponent(float dt) override;

        void drawWindowsSection(class SettingsPanel& panel);
        void drawLightSection(class SettingsPanel& panel);
        void applyDirectionalLight();

        // Directional light settings (Settings window); applied every frame, whether the section is open or not.
        struct DirectionalLightSettings
        {
            float intensity = 1.0f;
            float direction[3] = {0.5f, -0.5f, 0.0f};
            float powWeight = 0.985f;
            int32_t cascadesCount = 4;
            int32_t csmSize = 256;
            bool hasShadows = false;
            float envIntensity = 1.0f;
            float color[3] = {1.0f, 1.0f, 1.0f};
        } m_light;
        bool m_sectionsRegistered = false;

        async::Task<nau::render::IRenderWindow::WeakRef> m_task;
        async::Task<eastl::vector<scene::IWorld::WeakRef>> m_sceneLoaderTask;
        eastl::vector<nau::render::IRenderWindow::WeakRef> m_rendWindows;

        eastl::list<nau::Ptr<IPlatformWindow>> m_windows;

        eastl::vector<scene::IWorld::WeakRef> m_worlds;
    };
}  // namespace nau::sample
