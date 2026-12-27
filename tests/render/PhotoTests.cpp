#include "render/PhotoPixels.h"
#include "render/Viewport.h"

#include <doctest.h>

using namespace bz::render;

TEST_CASE("Photo: a transparent tile does not require extra full-resolution frames") {
    Viewport::PhotoOptions o;
    for (auto bg : {Viewport::PhotoOptions::Background::Studio, Viewport::PhotoOptions::Background::Transparent}) {
        o.background = bg;
        for (auto size : {std::pair{1920, 1080}, {2560, 1440}, {3840, 2160}, {7680, 4320}, {4320, 7680}, {721, 1281}}) {
            o.width = size.first;
            o.height = size.second;
            CHECK(Viewport::FitsPhotoMemory(o));
        }
        for (auto size : {std::pair{-1, 1080}, {16, 0}, {8193, 16}, {8192, 8192}}) {
            o.width = size.first;
            o.height = size.second;
            CHECK_FALSE(Viewport::FitsPhotoMemory(o));
        }
    }
}

TEST_CASE("Photo: partial tile preserves adjacent pixels and unpremultiplies alpha") {
    std::array<std::uint8_t, 16> row{0, 0, 0, 42, 64, 32, 0, 17, 201, 2, 0, 0, 1, 2, 3, 4};
    const std::array<std::uint8_t, 12> white{255, 255, 255, 42, 191, 159, 127, 17, 201, 2, 0, 0};
    FinishPhotoRow(row.data(), white.data(), 3);
    const std::array<std::uint8_t, 16> expected{0, 0, 0, 0, 127, 63, 0, 128, 201, 2, 0, 255, 1, 2, 3, 4};
    CHECK(row == expected);
    FinishPhotoRow(row.data() + 12, nullptr, 1);
    CHECK(row[12] == 1);
    CHECK(row[15] == 255);
}

TEST_CASE("Photo: decal coverage selects the body, picture, or both before filtering") {
    std::array<std::uint8_t, 12> rgba{0, 255, 255, 0, 0, 0, 255, 96, 12, 34, 56, 255};
    CompositeDecal(rgba, bz::Color::Hex(0xFF0000));
    const std::array<std::uint8_t, 12> expected{255, 0, 0, 255, 159, 0, 96, 255, 12, 34, 56, 255};
    CHECK(rgba == expected);
}
