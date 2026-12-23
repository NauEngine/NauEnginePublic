// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "nau/samples/settings_sections.h"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace nau::sample
{
    namespace
    {
        std::mutex s_mutex;
        std::vector<SettingsSections::Entry> s_entries;
        std::atomic<bool> s_hosted{false};
    }  // namespace

    void SettingsSections::add(const void* owner, std::string title, int order, Fn draw, bool openByDefault)
    {
        std::lock_guard lock(s_mutex);
        s_entries.push_back(Entry{owner, std::move(title), order, openByDefault, std::move(draw)});
    }

    void SettingsSections::remove(const void* owner)
    {
        std::lock_guard lock(s_mutex);
        s_entries.erase(std::remove_if(s_entries.begin(), s_entries.end(), [owner](const Entry& entry)
        {
            return entry.owner == owner;
        }), s_entries.end());
    }

    std::vector<SettingsSections::Entry> SettingsSections::snapshot()
    {
        std::lock_guard lock(s_mutex);
        return s_entries;
    }

    void SettingsSections::setHosted(bool hosted)
    {
        s_hosted.store(hosted);
    }

    bool SettingsSections::hosted()
    {
        return s_hosted.load();
    }
}  // namespace nau::sample
