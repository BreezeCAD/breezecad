#pragma once

#include <algorithm>

namespace bz::app {

/// Interface scale in window coordinates, before rasterising fonts at framebuffer density.
inline float DesktopScale(double setting, float contentScale, float framebufferScale, int width, int height) {
    if (setting > 0) return static_cast<float>(setting);
    float scale = contentScale / framebufferScale;
    if (width > 0 && height > 0) {
        scale = std::min({scale, static_cast<float>(width) / 1280.0f, static_cast<float>(height) / 700.0f});
    }
    return std::clamp(scale, 0.75f, 3.0f);
}

} // namespace bz::app
