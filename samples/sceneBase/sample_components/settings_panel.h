// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once

#include <functional>
#include <string>

#include <imgui.h>

#include "nau/samples/settings_sections.h"
#include "nau/scene/components/component.h"
#include "nau/scene/components/component_life_cycle.h"

namespace nau::sample
{
    // One ImGui window ("Settings") for the whole sample instead of one window per component: a list of collapsing
    // sections (MGPU, DOF, UI stress, Scenes, Assets, ...) with a search box on top.
    //
    // Components add their section with addSection() when they are activated and remove it with removeSections() when
    // they are deactivated; the panel draws all sections from its own updateComponent(), so the order is the same
    // every frame (by `order`) and the search box is always on top.
    //
    // Search: a section is shown when its title or one of its items matches (several words, "-word" excludes, as in
    // ImGuiTextFilter). Inside a section every widget is wrapped in `if (panel.item("label", "more keywords"))`; while
    // a search is active only the matching items of a section whose title does not match are drawn, and sections with
    // no match are hidden. A label is plain text ("Focus distance"), not the text the widget shows.
    class SettingsPanel final : public scene::Component,
                                public scene::IComponentUpdate,
                                public scene::IComponentEvents,
                                public ISettingsItems
    {
    public:
        NAU_OBJECT(SettingsPanel, scene::Component, scene::IComponentUpdate, scene::IComponentEvents)
        NAU_DECLARE_DYNAMIC_OBJECT

        using SectionFn = std::function<void(SettingsPanel&)>;

        /// owner: any pointer that identifies the owner of the section (usually `this`). openByDefault: the section is
        /// expanded the first time the window is shown.
        static void addSection(const void* owner, std::string title, int order, SectionFn draw, bool openByDefault = false);
        static void removeSections(const void* owner);

        /// True when the widget of this item must be drawn now (see the class comment). `keywords` is an extra text
        /// the search looks into, for example the key that does the same thing.
        bool item(const char* label, const char* keywords = nullptr) override;

    private:
        enum class Mode
        {
            Draw,
            Probe // only asks which items match: item() always returns false
        };

        void updateComponent(float dt) override;
        void onComponentActivated() override;
        void onComponentDeactivated() override;

        bool matches(const char* label, const char* keywords) const;

        ImGuiTextFilter m_filter;
        Mode m_mode = Mode::Draw;
        bool m_titleMatches = false;
        bool m_itemMatched = false;
        int m_expandAll = 0; // 1: expand every section on this frame, 2: collapse every section
    };
}  // namespace nau::sample
