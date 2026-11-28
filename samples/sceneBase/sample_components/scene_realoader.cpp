// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.


#include "./scene_reloader.h"

#include "./settings_panel.h"
#include "nau/input.h"
#include "nau/scene/scene_manager.h"


namespace nau::sample
{
    NAU_IMPLEMENT_DYNAMIC_OBJECT(SceneReloader)

    SceneReloader::~SceneReloader()
    {
        SettingsPanel::removeSections(this);
    }

    void SceneReloader::onComponentActivated()
    {
        SettingsPanel::addSection(this, "Scenes", 40, [this](SettingsPanel& panel)
        {
            drawSection(panel);
        });
    }

    void SceneReloader::onComponentDeactivated()
    {
        SettingsPanel::removeSections(this);
    }

    void SceneReloader::drawSection(SettingsPanel& panel)
    {
        using namespace nau::scene;

        if (!panel.item("Active scenes", "scene unload reload"))
        {
            return;
        }

        ImGui::Text("Press to unload:");
        auto& sceneManager = getServiceProvider().get<scene::ISceneManager>();

        for (ObjectWeakRef sceneRef : sceneManager.getActiveScenes())
        {
            auto label = ::fmt::format("scene:({})", sceneRef->getName());
            if (ImGui::Button(label.c_str()))
            {
                unloadScene(sceneRef);
                break;
            }
        }
    }

    void SceneReloader::unloadScene(scene::IScene::WeakRef scene)
    {
        NAU_LOG("Start unload scene");

        auto& sceneManager = getServiceProvider().get<scene::ISceneManager>();
        sceneManager.deactivateScene(scene);

        NAU_LOG("End unload scene");
    }
}  // namespace nau::sample
