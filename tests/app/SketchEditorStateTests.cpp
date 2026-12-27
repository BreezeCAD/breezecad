#include "app/sketch/SketchEditor.h"

#include <doctest.h>

using namespace bz::app;

TEST_CASE("эскиз: новая сессия всегда начинается с основной линии") {
    SketchEditor editor;
    CHECK(editor.CurrentLineStyle() == LineStyle::Normal);
    // Reset is the sketch editor's session boundary: creating a sketch also
    // calls Edit, which calls Reset; finishing the session calls Reset too.
    for (const auto style : {LineStyle::Construction, LineStyle::Centerline}) {
        editor.SetLineStyle(style);
        CHECK(editor.CurrentLineStyle() == style);
        CHECK(editor.CurrentLineStyle() == style);  // the preference is not a one-click option
        editor.Reset();
        CHECK(editor.CurrentLineStyle() == LineStyle::Normal);
    }
}
