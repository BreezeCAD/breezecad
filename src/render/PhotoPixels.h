#pragma once

#include "core/Color.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <cstddef>
#include <cstdint>

namespace bz::render {

/// A face picture covers an opaque, solid-colour substrate. Bake coverage
/// into the temporary colour map before filtering so clear texels cannot
/// bleed their hidden RGB into the visible pattern. The source PNG is intact.
inline void CompositeDecal(std::span<std::uint8_t> rgba, Color substrate) {
    const auto byte = [](float x) { return static_cast<int>(std::lround(std::clamp(x, 0.0f, 1.0f) * 255.0f)); };
    const std::array<int, 3> base{byte(substrate.r), byte(substrate.g), byte(substrate.b)};
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const int alpha = rgba[i + 3];
        if (alpha == 255) continue;
        for (std::size_t k = 0; k < 3; ++k)
            rgba[i + k] = static_cast<std::uint8_t>((rgba[i + k] * alpha + base[k] * (255 - alpha) + 127) / 255);
        rgba[i + 3] = 255;
    }
}

/// Finish one row in place. The first pass is on black for alpha export,
/// otherwise it already contains the final background. PNG uses straight RGBA.
inline void FinishPhotoRow(std::uint8_t* out, const std::uint8_t* white, std::size_t width) {
    for (std::size_t x = 0; x < width; ++x, out += 4) {
        if (!white) {
            out[3] = 255;
            continue;
        }
        const int through = (white[0] - out[0] + white[1] - out[1] + white[2] - out[2]) / 3;
        const int alpha = std::clamp(255 - through, 0, 255);
        for (int k = 0; k < 3; ++k)
            out[k] = alpha > 0 ? static_cast<std::uint8_t>(std::min(255, out[k] * 255 / alpha)) : 0;
        out[3] = static_cast<std::uint8_t>(alpha);
        white += 4;
    }
}

} // namespace bz::render
