// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.


#pragma once

#include "nau/scene/components/component_life_cycle.h"
#include "nau/scene/components/scene_component.h"

#include <EASTL/vector.h>

namespace nau::animation
{
    class AnimationComponent;
    class AnimationManager;

    class AnimationManagerImguiController final 
    {
    public:
        AnimationManagerImguiController(AnimationManager& owner);
        ~AnimationManagerImguiController();

        void drawGui(const eastl::vector<scene::ObjectWeakRef<AnimationComponent>>& animComponents);

        /// See AnimationManager::setImguiHosted / drawHostedImgui.
        static void setHosted(bool hosted);
        static void drawHosted();

    private:
        void drawContents(const eastl::vector<scene::ObjectWeakRef<AnimationComponent>>& animComponents);
        static eastl::vector<AnimationManagerImguiController*>& controllers();
        static bool s_hosted;

        const eastl::vector<scene::ObjectWeakRef<AnimationComponent>>* m_components = nullptr; // the manager's cache
        int m_selectedAnimComponentIndex = -1;
        int m_selectedTrackIndex = -1;
        int m_selectedSkeletonComponentIndex = -1;
        eastl::string m_name;
    };

}  // namespace nau::animation