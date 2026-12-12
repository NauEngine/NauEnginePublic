#pragma once

namespace nau::render
{
    // Called on the UI thread while the current ImGui frame is open. Draws nothing after setDofWindowEnabled(false).
    void drawDofControls();

    void getDofFocus(float& distance, float& range);
    void setDofFocus(float distance, float range);
    void setDofWindowEnabled(bool enabled);
}
