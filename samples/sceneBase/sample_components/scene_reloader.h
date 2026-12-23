// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once
#include "nau/scene/components/component.h"
#include "nau/scene/components/component_life_cycle.h"

namespace nau::sample
{
    class SettingsPanel;

    // "Scenes" section of the Settings window: the active scenes, each with a button that unloads it.
    class SceneReloader final : public scene::Component,
                                public scene::IComponentEvents
    {
    public:
        NAU_OBJECT(SceneReloader, scene::Component, scene::IComponentEvents)
        NAU_DECLARE_DYNAMIC_OBJECT

        ~SceneReloader() override;

    private:
        void onComponentActivated() override;
        void onComponentDeactivated() override;

        void drawSection(SettingsPanel& panel);
        void unloadScene(scene::IScene::WeakRef);
    };
}  // namespace nau::sample
