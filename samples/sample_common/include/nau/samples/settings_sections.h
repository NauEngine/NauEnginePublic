// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#pragma once

#include <functional>
#include <string>
#include <vector>

namespace nau::sample
{
    /// What a section of the Settings window may ask the window: does an item match the search? (see
    /// SettingsPanel in sceneBase). Widgets of a section are wrapped in `if (items.item("label", "more keywords"))`.
    class ISettingsItems
    {
    public:
        virtual ~ISettingsItems() = default;
        virtual bool item(const char* label, const char* keywords = nullptr) = 0;
    };

    /// Sections of the Settings window for code that does not live in the sample that owns the window (for example
    /// CameraControl in sample_common). When no window hosts the sections, `hosted()` is false and the code draws its own
    /// ImGui window as before.
    class SettingsSections
    {
    public:
        using Fn = std::function<void(ISettingsItems&)>;

        struct Entry
        {
            const void* owner = nullptr;
            std::string title;
            int order = 0;
            bool openByDefault = false;
            Fn draw;
        };

        static void add(const void* owner, std::string title, int order, Fn draw, bool openByDefault = false);
        static void remove(const void* owner);

        /// A copy of the sections, for the window that draws them.
        static std::vector<Entry> snapshot();

        /// The Settings window sets it while it is alive.
        static void setHosted(bool hosted);
        static bool hosted();
    };
}  // namespace nau::sample
