// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once
#include "nau/scene/components/component.h"
#include "nau/scene/components/component_life_cycle.h"

namespace nau::sample
{
    /**
     * @brief Switches the Mgpu path with the M key and shows its state in the "MGPU" window.
     *
     * With the path on and two adapters the screen alternates between the scene and the image
     * drawn by the secondary adapter. With one adapter or with the path off only the scene is shown.
     */
    class MgpuToggle final : public scene::Component,
                             public scene::IComponentUpdate,
                             public scene::IComponentActivation
    {
    public:
        NAU_OBJECT(MgpuToggle, scene::Component, scene::IComponentUpdate, scene::IComponentActivation)
        NAU_DECLARE_DYNAMIC_OBJECT

        static void installRenderStage();

    private:
        void updateComponent(float dt) override;
        void deactivateComponent() override;
    };
}  // namespace nau::sample
