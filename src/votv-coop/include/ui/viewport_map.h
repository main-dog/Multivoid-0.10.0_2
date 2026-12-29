// ui/viewport_map.h -- pure viewport-to-ImGui display coordinate scaling (RAW-064 / Q-03).
//
// When Windows DPI scaling (>100%) or a Vulkan swapchain resize separates PlayerController's
// viewport pixel size from ImGui's DisplaySize, mapping keeps nameplates anchored to heads.

#pragma once

namespace ui::viewport_map {

inline void MapViewportToDisplay(float x, float y,
                                 float vpW, float vpH,
                                 float dispW, float dispH,
                                 float& outX, float& outY) {
    if (vpW > 0.f && vpH > 0.f && dispW > 0.f && dispH > 0.f) {
        outX = x * (dispW / vpW);
        outY = y * (dispH / vpH);
    } else {
        outX = x;
        outY = y;
    }
}

}  // namespace ui::viewport_map
