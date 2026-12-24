#pragma once

#include <algorithm>

namespace bz::app {

/// Interface scale in window coordinates, before rasterising fonts at framebuffer density.
inline float DesktopScale(double setting, float contentScale, float framebufferScale, int width, int height,
                          int clientWidth = 0, int clientHeight = 0) {
    if (setting > 0) return static_cast<float>(setting);
    float scale = contentScale / framebufferScale;
    if (width > 0 && height > 0) {
        const float fit = std::min(static_cast<float>(width) / 1280.0f, static_cast<float>(height) / 700.0f);
        // Prefer a little more room for text, and grow smoothly beyond a
        // standard desktop work area. Either OS DPI or space can lead.
        const float room = std::min(static_cast<float>(width) / 1920.0f, static_cast<float>(height) / 1000.0f);
        const float preferred = std::max({scale, 1.05f, 1.0f + 0.75f * (room - 1.0f)});
        scale = std::min(preferred, fit);
    }
    if (clientWidth > 0 && clientHeight > 0) {
        // Keep the document layout at least as spacious as it is at 100%
        // in the supported 800 x 500 desktop client.
        const float clientFit = std::min(static_cast<float>(clientWidth) / 800.0f,
                                         static_cast<float>(clientHeight) / 500.0f);
        scale = std::min(scale, clientFit);
    }
    return std::clamp(scale, 0.75f, 3.0f);
}

} // namespace bz::app
