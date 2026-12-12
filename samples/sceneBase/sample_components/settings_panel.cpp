// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "./settings_panel.h"

#include <algorithm>
#include <mutex>
#include <vector>

#include "nau/animation/animation_manager.h"
#include "nau/gui/dag_imgui.h"

namespace nau::sample
{
    NAU_IMPLEMENT_DYNAMIC_OBJECT(SettingsPanel)

    namespace
    {
        struct Section
        {
            const void* owner = nullptr;
            std::string title;
            int order = 0;
            bool openByDefault = false;
            SettingsPanel::SectionFn draw;
        };

        std::mutex s_mutex;
        std::vector<Section> s_sections;
    }  // namespace

    void SettingsPanel::addSection(const void* owner, std::string title, int order, SectionFn draw, bool openByDefault)
    {
        std::lock_guard lock(s_mutex);
        s_sections.push_back(Section{owner, std::move(title), order, openByDefault, std::move(draw)});
        std::stable_sort(s_sections.begin(), s_sections.end(), [](const Section& a, const Section& b)
        {
            return a.order < b.order;
        });
    }

    void SettingsPanel::removeSections(const void* owner)
    {
        std::lock_guard lock(s_mutex);
        s_sections.erase(std::remove_if(s_sections.begin(), s_sections.end(), [owner](const Section& section)
        {
            return section.owner == owner;
        }), s_sections.end());
    }

    bool SettingsPanel::matches(const char* label, const char* keywords) const
    {
        return m_filter.PassFilter(label) || (keywords != nullptr && m_filter.PassFilter(keywords));
    }

    bool SettingsPanel::item(const char* label, const char* keywords)
    {
        if (m_mode == Mode::Probe)
        {
            m_itemMatched = m_itemMatched || matches(label, keywords);
            return false;
        }
        return !m_filter.IsActive() || m_titleMatches || matches(label, keywords);
    }

    void SettingsPanel::onComponentActivated()
    {
        // DOF: the engine draws its two sliders in a window of its own; the panel draws them as a section instead.
        imgui_set_dof_window_enabled(false);
        SettingsSections::setHosted(true);

        // Animation: every scene has its own AnimationManager; their controls go into one section, a header per scene.
        animation::AnimationManager::setImguiHosted(true);
        addSection(this, "Animation system", 100, [](SettingsPanel& panel)
        {
            if (panel.item("Animation scenes", "animation skeleton play mode objects tracks"))
            {
                animation::AnimationManager::drawHostedImgui();
            }
        });

        addSection(this, "DOF (depth of field)", 20, [](SettingsPanel& panel)
        {
            float distance = 0.0f;
            float range = 0.0f;
            imgui_get_dof_focus(distance, range);
            bool changed = false;
            if (panel.item("Focus distance", "dof blur"))
            {
                changed |= ImGui::SliderFloat("Focus distance", &distance, 0.1f, 200.0f, "%.2f");
            }
            if (panel.item("Focus range", "dof blur"))
            {
                changed |= ImGui::SliderFloat("Focus range", &range, 0.1f, 50.0f, "%.2f");
            }
            if (changed)
            {
                imgui_set_dof_focus(distance, range);
            }
            if (panel.item("DOF keys", "F9 F8 dof second gpu"))
            {
                ImGui::TextDisabled("F9 - DOF on/off, F8 - DOF on the second GPU");
            }
        });
    }

    void SettingsPanel::onComponentDeactivated()
    {
        removeSections(this);
        SettingsSections::setHosted(false);
        animation::AnimationManager::setImguiHosted(false);
        imgui_set_dof_window_enabled(true);
    }

    void SettingsPanel::updateComponent([[maybe_unused]] float dt)
    {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(std::min(460.0f, std::max(240.0f, display.x - 20.0f)),
                                        std::min(560.0f, std::max(200.0f, display.y - 20.0f))), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Settings"))
        {
            ImGui::End();
            return;
        }

        // Search box and shortcuts to expand or collapse everything.
        m_filter.Draw("Search", ImGui::GetContentRegionAvail().x * 0.62f);
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Words of a section or a setting. \"word\" must match, \"-word\" excludes, comma separates.");
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear"))
        {
            m_filter.Clear();
        }
        m_expandAll = 0;
        if (ImGui::SmallButton("Expand all"))
        {
            m_expandAll = 1;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Collapse all"))
        {
            m_expandAll = 2;
        }
        ImGui::Separator();

        // Own sections plus those of code outside of this sample (sample_common: camera, lights).
        std::vector<Section> sections;
        {
            std::lock_guard lock(s_mutex);
            sections = s_sections;
        }
        for (SettingsSections::Entry& entry : SettingsSections::snapshot())
        {
            sections.push_back(Section{entry.owner, std::move(entry.title), entry.order, entry.openByDefault,
                                       [draw = std::move(entry.draw)](SettingsPanel& panel) { draw(panel); }});
        }
        std::stable_sort(sections.begin(), sections.end(), [](const Section& a, const Section& b)
        {
            return a.order < b.order;
        });

        const bool searching = m_filter.IsActive();
        int shown = 0;

        for (const Section& section : sections)
        {
            m_titleMatches = searching && m_filter.PassFilter(section.title.c_str());
            if (searching && !m_titleMatches)
            {
                // Which items of this section match? Nothing is drawn in this pass.
                m_mode = Mode::Probe;
                m_itemMatched = false;
                section.draw(*this);
                m_mode = Mode::Draw;
                if (!m_itemMatched)
                {
                    continue;
                }
            }

            ++shown;
            if (searching || m_expandAll != 0)
            {
                ImGui::SetNextItemOpen(searching || m_expandAll == 1, ImGuiCond_Always);
            }
            else if (section.openByDefault)
            {
                ImGui::SetNextItemOpen(true, ImGuiCond_Once);
            }

            if (ImGui::CollapsingHeader(section.title.c_str()))
            {
                ImGui::PushID(section.title.c_str());
                ImGui::Indent(6.0f);
                section.draw(*this);
                ImGui::Unindent(6.0f);
                ImGui::PopID();
            }
        }

        if (searching && shown == 0)
        {
            ImGui::TextDisabled("Nothing found");
        }

        ImGui::End();
    }
}  // namespace nau::sample
