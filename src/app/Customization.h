#pragma once

// User presentation preferences, never part of a document's geometry or Look.
#include "core/Color.h"
#include "ui/Theme.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace bz::app {

enum class PanelDock : unsigned char { Left, Right, Top, Bottom };

inline constexpr bool HorizontalDock(PanelDock dock) { return dock == PanelDock::Top || dock == PanelDock::Bottom; }
inline constexpr bool PositiveDock(PanelDock dock) { return dock == PanelDock::Left || dock == PanelDock::Top; }

/// Rectangles in window coordinates; the content area excludes the global chrome.
struct DockRect {
    float x{}, y{}, w{}, h{};
};
struct DockLayout {
    DockRect panel, view;
    float extent{}, maximum{};   ///< content (apart from the rail) in design pixels
    bool visible = true;
};

inline constexpr float DockMinContent(PanelDock dock) { return HorizontalDock(dock) ? 200.0f : 220.0f; }

/// A short desktop client cannot fit a vertical tool form and its fixed
/// footer into a top/bottom dock. Fall back temporarily without losing the
/// stored preference, so expanding the window restores it.
inline PanelDock AvailableDock(DockRect area, PanelDock dock, float scale) {
    return HorizontalDock(dock) && area.h / scale < 420.0f ? PanelDock::Left : dock;
}

/// Split the document area without overlap. Keep the old left-panel sizing at
/// ordinary window sizes. Below the useful minimum, show just the viewport:
/// drawing tiny tool controls would give them negative inner widths.
inline DockLayout LayoutPanel(DockRect area, PanelDock dock, float scale, float railWidth,
                              float usualWidth, float storedWidth, float storedHeight) {
    const bool horizontal = HorizontalDock(dock);
    const float minimum = DockMinContent(dock);
    // The operation form needs its header, footer and a scrollable field;
    // 200 content dp leaves at least 90 dp before padding. A 100-dp viewport
    // remains even at the smallest supported manual scale of the panel.
    if (horizontal ? area.w / scale < 220.0f || area.h / scale < 420.0f
                   : area.w / scale < railWidth + minimum + 100.0f || area.h / scale < 190.0f)
        return {{}, area, 0, 0, false};
    const float available = horizontal ? area.h : area.w;
    const float largest = available / scale - railWidth - 100.0f;
    const float maximum = std::min(largest, std::max(minimum, available / scale * 0.6f - railWidth));
    const float usual = horizontal ? 240.0f : std::max(minimum, std::min(usualWidth, area.w / scale * 0.3f));
    const float stored = horizontal ? storedHeight : storedWidth;
    const float extent = std::clamp(stored > 0.0f ? stored : usual, minimum, maximum);
    const float total = (railWidth + extent) * scale;
    DockRect panel = area, view = area;
    if (horizontal) {
        panel.h = total;
        view.h = available - total;
        if (PositiveDock(dock)) view.y += total;
        else panel.y += view.h;
    } else {
        panel.w = total;
        view.w = available - total;
        if (PositiveDock(dock)) view.x += total;
        else panel.x += view.w;
    }
    return {panel, view, extent, maximum, true};
}

/// A preference stores RGB only: it never overrides material transparency.
/// A missing colour means the current theme's original token (also after an update).
struct GeometryPalette {
    std::optional<std::uint32_t> body, bodyEdges, surface, surfaceEdges;
    std::optional<std::uint32_t> sketchFill, sketchFree, sketchDefined, sketchConstruction, sketchProjected;
    bool operator==(const GeometryPalette&) const = default;
};

inline Color PaletteColor(const std::optional<std::uint32_t>& overrideRgb, Color fallback) {
    return overrideRgb ? Color::Hex(*overrideRgb, fallback.a) : fallback;
}

inline std::uint32_t PaletteRgb(Color c) {
    const auto byte = [](float x) { return static_cast<std::uint32_t>(std::lround(std::clamp(x, 0.0f, 1.0f) * 255.0f)); };
    return byte(c.r) << 16 | byte(c.g) << 8 | byte(c.b);
}

inline void ApplyGeometryPalette(ui::ThemeColors& c, const GeometryPalette& p) {
    c.body = PaletteColor(p.body, c.body);
    c.bodyEdges = PaletteColor(p.bodyEdges, c.bodyEdges);
    c.regionFill = PaletteColor(p.sketchFill, c.regionFill);
    c.sketchFree = PaletteColor(p.sketchFree, c.sketchFree);
    c.sketchDefined = PaletteColor(p.sketchDefined, c.sketchDefined);
    c.sketchConstruction = PaletteColor(p.sketchConstruction, c.sketchConstruction);
    c.sketchProjected = PaletteColor(p.sketchProjected, c.sketchProjected);
}

} // namespace bz::app
