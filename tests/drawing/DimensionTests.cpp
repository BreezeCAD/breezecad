// Dimensions of a drawing (ADR-0012, step 5): the item in the file, what
// they measure in a view, their text, and how they are laid out on the sheet.
#include "drawing/Dimension.h"
#include "document/JsonIO.h"
#include "drawing/Drawing.h"
#include "drawing/DrawingFile.h"
#include "drawing/SheetLayout.h"

#include <doctest.h>

#include <filesystem>

using namespace bz;
using namespace bz::drawing;

namespace {

ModelEdge Line(Vec3 a, Vec3 b) {
    ModelEdge e;
    e.kind = ModelEdge::Kind::Line;
    e.a = a;
    e.b = b;
    return e;
}

ModelEdge Circle(Vec3 center, Vec3 axis, double r) {
    ModelEdge e;
    e.kind = ModelEdge::Kind::Circle;
    e.center = center;
    e.axis = axis;
    e.radius = r;
    e.a = e.b = center + Vec3{r, 0, 0};
    return e;
}

Json Ref(Vec3 middle) { return Json{{"curve", "line"}, {"middle", Json::array({middle.x, middle.y, middle.z})}}; }

View Front(Scale scale = {1, 1}) {
    View v;
    v.id = ObjectId{7};
    v.model = ObjectId{2};
    v.direction = ViewDirection::Front;
    v.scale = scale;
    v.at = {100, 100};
    return v;
}

} // namespace

TEST_CASE("dimension: written and read back; unknown keys and kinds stay") {
    Dimension d;
    d.id = ObjectId{9};
    d.view = ObjectId{7};
    d.kind = DimensionKind::Linear;
    d.axis = DimensionAxis::Horizontal;
    d.edges = {Ref({0, 0, 30}), Ref({0, 0, 0})};
    d.at = {40, 25};
    d.text = "<> h14";
    Item item = MakeDimensionItem(d);
    item.json["future"] = 1;
    const auto back = ReadDimension(item);
    REQUIRE(back);
    CHECK(back->axis == DimensionAxis::Horizontal);
    CHECK(back->edges.size() == 2);
    CHECK(back->at == Vec2{40, 25});
    CHECK(back->text == "<> h14");
    WriteDimension(item, *back);
    CHECK(item.json["future"] == 1);
    CHECK(IsKnownItem(item));

    Item newer;
    newer.json = {{"type", "dimension"}, {"id", 3}, {"view", 7}, {"kind", "arcLength"}, {"edges", Json::array({Ref({})})}};
    CHECK_FALSE(ReadDimension(newer));   // a kind of a newer version: kept, not shown
    CHECK_FALSE(IsKnownItem(newer));
}

TEST_CASE("dimension: a drawing with dimensions opens without the «newer» warning; an unknown one warns") {
    Drawing dr;
    Dimension d;
    d.id = dr.Ids().Next();
    d.view = ObjectId{7};
    d.edges = {Ref({0, 0, 0})};
    dr.sheets[0].annotations.push_back(MakeDimensionItem(d));
    ReadReport report;
    auto back = FromJson(ToJson(dr), &report);
    REQUIRE(back);
    CHECK(report.warnings.empty());
    CHECK(DimensionsOf(back->sheets[0]).size() == 1);

    Item note;
    note.json = {{"type", "roughness"}, {"id", 77}};
    back->sheets[0].annotations.push_back(note);
    ReadReport again;
    REQUIRE(FromJson(ToJson(*back), &again));
    CHECK(again.warnings.size() == 1);
}

TEST_CASE("dimension: linear — an edge's length, two edges apart, horizontal and vertical") {
    const View v = Front({1, 2});
    Dimension d;
    d.view = v.id;
    d.edges = {Ref({})};
    d.at = {0, 50};
    // The top edge of a 120 mm plate: 120 whatever the scale of the view.
    auto m = MeasureOf(v, d, {Line({-60, 0, 30}, {60, 0, 30})});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(120));
    CHECK(ValueText(*m) == "120");
    CHECK((m->p2 - m->p1).Length() == doctest::Approx(60));   // on the sheet at 1:2

    // Two parallel edges, aligned: the distance between them across.
    d.edges = {Ref({}), Ref({})};
    m = MeasureOf(v, d, {Line({-60, 0, 30}, {60, 0, 30}), Line({-60, 0, 0}, {60, 0, 0})});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(30));

    // A hole's centre and an edge, horizontally and vertically.
    d.axis = DimensionAxis::Horizontal;
    m = MeasureOf(v, d, {Circle({-35.5, 0, 15}, {0, 1, 0}, 5), Line({-60, 0, 0}, {-60, 0, 30})});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(24.5));
    CHECK(ValueText(*m) == "24,5");
    d.axis = DimensionAxis::Vertical;
    m = MeasureOf(v, d, {Circle({-35.5, 0, 15}, {0, 1, 0}, 5), Line({-60, 0, 0}, {60, 0, 0})});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(15));
}

TEST_CASE("dimension: diameter and radius, end on and from the side") {
    const View v = Front();
    Dimension d;
    d.view = v.id;
    d.kind = DimensionKind::Diameter;
    d.edges = {Ref({})};
    d.at = {30, 30};
    auto m = MeasureOf(v, d, {Circle({0, 0, 15}, {0, 1, 0}, 5)});   // a hole seen end on in the front view
    REQUIRE(m);
    CHECK(m->endOn);
    CHECK(DimensionText(d, *m) == "Ø10");
    m = MeasureOf(v, d, {Circle({0, 0, 30}, {0, 0, 1}, 5)});   // its rim from the side: a line 10 long
    REQUIRE(m);
    CHECK_FALSE(m->endOn);
    CHECK((m->p2 - m->p1).Length() == doctest::Approx(10));
    d.kind = DimensionKind::Radius;
    m = MeasureOf(v, d, {Circle({0, 0, 15}, {0, -1, 0}, 2.5)});
    REQUIRE(m);
    CHECK(DimensionText(d, *m) == "R2,5");
    std::string why;
    CHECK_FALSE(MeasureOf(v, d, {Line({0, 0, 0}, {1, 0, 0})}, &why));
    CHECK_FALSE(why.empty());
}

TEST_CASE("dimension: angle — the sector the line is in; parallel edges make none") {
    const View v = Front();
    Dimension d;
    d.view = v.id;
    d.kind = DimensionKind::Angle;
    d.edges = {Ref({}), Ref({})};
    d.at = {20, 5};   // between the positive x axis and the 30° line
    const ModelEdge base = Line({0, 0, 0}, {50, 0, 0});
    const ModelEdge slope = Line({0, 0, 0}, {50 * std::cos(kPi / 6), 0, 50 * std::sin(kPi / 6)});
    auto m = MeasureOf(v, d, {base, slope});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(30));
    CHECK(ValueText(*m) == "30°");
    d.at = {-20, 5};   // on the other side: 150°
    m = MeasureOf(v, d, {base, slope});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(150));
    m->value = 12.5;
    CHECK(ValueText(*m) == "12°30'");
    CHECK_FALSE(MeasureOf(v, d, {base, Line({0, 0, 10}, {50, 0, 10})}));
}

TEST_CASE("dimension: on the sheet — lines, two arrows, the text; a lost one is red") {
    const View v = Front();
    Dimension d;
    d.id = ObjectId{9};
    d.view = v.id;
    d.axis = DimensionAxis::Horizontal;
    d.edges = {Ref({})};
    d.at = {0, 45};
    const auto m = MeasureOf(v, d, {Line({-60, 0, 30}, {60, 0, 30})});
    SheetLayout l;
    const Box2 box = AddDimension(l, v, d, m);
    CHECK(l.fills.size() == 2);
    REQUIRE(l.labels.size() == 1);
    CHECK(l.labels[0].text == "120");
    CHECK(l.labels[0].height == doctest::Approx(kDimTextHeight));
    CHECK(l.labels[0].at.y > 145);   // over the dimension line at y = 100 + 45
    CHECK(box.min.x == doctest::Approx(40).epsilon(1e-3));
    CHECK(box.max.y > 147);

    SheetLayout lost;
    AddDimension(lost, v, d, std::nullopt, {{100, 130}});
    REQUIRE(lost.labels.size() == 1);
    CHECK(lost.labels[0].problem);
    CHECK(lost.labels[0].text == "?");
    CHECK(lost.polylines.size() == 1);
    CHECK(lost.polylines[0].problem);
}

TEST_CASE("dimension: laid out on the page with the view; it follows the edges the content gives") {
    Drawing dr;
    Sheet& s = dr.sheets[0];
    View v = Front();
    s.views.push_back(MakeViewItem(v));
    Dimension d;
    d.id = ObjectId{9};
    d.view = v.id;
    d.edges = {Ref({0, 0, 30})};
    d.at = {0, 45};
    s.annotations.push_back(MakeDimensionItem(d));
    double length = 120;
    SheetContent content;
    content.edges = [&](const Sheet&, const View&, const std::vector<Json>& refs) {
        return std::vector<std::optional<ModelEdge>>(refs.size(), Line({-length / 2, 0, 30}, {length / 2, 0, 30}));
    };
    const std::vector<Page> pages = PagesOf(dr, content);
    REQUIRE(pages.size() == 1);
    SheetLayout l = LayoutPage(dr, pages[0], content);
    REQUIRE(l.hits.size() == 1);
    CHECK(l.hits[0].id == ObjectId{9});
    const auto valueOf = [](const SheetLayout& x) { return x.labels.empty() ? std::string{} : x.labels.back().text; };   // dimensions come last
    CHECK(valueOf(l) == "120");
    length = 150;   // the part changed
    l = LayoutPage(dr, pages[0], content);
    CHECK(valueOf(l) == "150");
}

TEST_CASE("golden v1 with dimensions: read, then written back the same") {
    const auto path = std::filesystem::path(BZ_SOURCE_DIR) / "tests" / "data" / "drawings" / "v1" / "a3-dimensions.bzd";
    ReadReport report;
    const auto d = LoadDrawing(path, &report);
    REQUIRE(d);
    CHECK(report.warnings.empty());
    const std::vector<Dimension> dims = DimensionsOf(d->sheets.front());
    REQUIRE(dims.size() == 3);
    CHECK(dims[0].kind == DimensionKind::Linear);
    CHECK(dims[0].axis == DimensionAxis::Horizontal);
    CHECK(dims[1].kind == DimensionKind::Diameter);
    CHECK(dims[2].kind == DimensionKind::Angle);
    CHECK(dims[2].edges.size() == 2);
    const auto again = FromJson(ToJson(*d));
    REQUIRE(again);
    CHECK(ToJson(*again) == ToJson(*d));
}

TEST_SUITE_BEGIN("fast");

TEST_CASE("linear dimensions follow the selected ends after an edge changes length and reverses") {
    const View v = Front({1, 2});
    Dimension d;
    d.view = v.id;
    d.id = ObjectId{9};
    const auto a = Line({0, 0, 0}, {40, 0, 0});
    const auto b = Line({0, 0, 30}, {40, 0, 30});
    doc::EdgeReference source;
    source.curve = doc::CurveKind::Line;
    source.direction = {1, 0, 0};
    source.middle = {20, 0, 0};
    const Json first = doc::json_io::ToJson(source);
    source.middle.z = 30;
    const Json second{{"sectionEdge", doc::json_io::ToJson(source)}};
    d.edges = {LinearEnd(v, a, first, {100.1, 100}, 0.3), LinearEnd(v, b, second, {120, 115.1}, 0.3)};
    CHECK(LinearEnd(v, a, first, {110, 100}, 0.3) == first);
    // Previous DrawingViews::Edges: sectionEdge if present, else the object itself.
    // Unknown supports must be lost, never silently measured as whole edges.
    for (const Json& ref : d.edges) {
        doc::EdgeReference legacy;
        CHECK_FALSE(doc::json_io::Read(ref.contains("sectionEdge") ? ref.at("sectionEdge") : ref, legacy));
    }
    REQUIRE(LinearEdge(d.edges[0]));
    REQUIRE(LinearEdge(d.edges[1]));
    CHECK(*LinearEdge(d.edges[0]) == first);
    CHECK(*LinearEdge(d.edges[1]) == second);
    // A single pick at an endpoint followed by empty space still measures length.
    Dimension one;
    one.edges = {d.edges[0]};
    PrepareLinearLength(v, one, a);
    REQUIRE(one.edges.size() == 1);
    CHECK(one.edges[0] == first);
    const auto length = MeasureOf(v, one, {a});
    REQUIRE(length);
    CHECK(length->value == doctest::Approx(40));
    CHECK(d.edges[0].contains("linearPoint"));
    CHECK_FALSE(MeasureOf(v, d, {std::nullopt, std::nullopt}));
    auto legacy = MakeDimensionItem(d);
    const auto parsed = ReadDimension(legacy);
    REQUIRE(parsed);
    WriteDimension(legacy, *parsed);
    CHECK(legacy.json.at("edges") == Json(d.edges));
    Drawing dr;
    dr.sheets[0].annotations.push_back(MakeDimensionItem(d));
    const auto path = std::filesystem::temp_directory_path() / "bz-linear-points-175.bzd";
    REQUIRE(SaveDrawing(dr, path, "tests"));
    auto opened = LoadDrawing(path);
    std::filesystem::remove(path);
    REQUIRE(opened);
    const auto dimensions = DimensionsOf(opened->sheets[0]);
    REQUIRE(dimensions.size() == 1);
    CHECK(dimensions.front().edges == d.edges);
    d = dimensions.front();
    auto m = MeasureOf(v, d, {a, b});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(50));
    CHECK(m->p1 == Vec2{100, 100});
    CHECK(m->p2 == Vec2{120, 115});
    d.axis = DimensionAxis::Horizontal;
    const auto longer = Line({55, 0, 30}, {0, 0, 30});
    m = MeasureOf(v, d, {a, longer});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(55));
    d.axis = DimensionAxis::Vertical;
    m = MeasureOf(v, d, {a, longer});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(30));
    CHECK_FALSE(MeasureOf(v, d, {a, std::nullopt}));
    const auto original = d.edges[1];
    for (const Json& invalid : {Json::array({0, 0, 0}), Json::array({0, 1, 0}), Json::array({1, 0, "x"}),
                                Json::array({2, 0, 0}), Json("future"), Json(nullptr)}) {
        d.edges[1]["linearPoint"]["at"] = invalid;
        CHECK_FALSE(MeasureOf(v, d, {a, longer}));
    }
    d.edges[1] = original;
    d.edges[1]["linearPoint"].erase("edge");
    CHECK_FALSE(LinearEdge(d.edges[1]));
    CHECK_FALSE(MeasureOf(v, d, {a, longer}));
    d.edges[1] = second;
    d.edges[1]["linearPoint"] = "unknown";
    CHECK_FALSE(MeasureOf(v, d, {a, longer}));
}

TEST_CASE("a linear centre or axis reference follows the cylinder, not a rim endpoint") {
    const View v = Front({1, 2});
    Dimension d;
    d.view = v.id;
    d.edges = {LinearReference(Ref({}), "center"), LinearReference(Ref({}), Json::array({1, 0, 0}))};
    const auto corner = Line({0, 0, 10}, {40, 0, 10});
    const auto hole = Circle({8, 0, 25}, {0, 1, 0}, 3);
    d.axis = DimensionAxis::Horizontal;
    auto m = MeasureOf(v, d, {hole, corner});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(32));
    d.axis = DimensionAxis::Vertical;
    m = MeasureOf(v, d, {hole, corner});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(15));
    d.axis = DimensionAxis::Aligned;
    d.edges[0] = LinearReference(Ref({}), "axis");
    const auto shaft = Circle({12, 0, 50}, {0, 0, 1}, 5);
    m = MeasureOf(v, d, {shaft, corner});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(28));
    CHECK(m->p1 == Vec2{106, 105});
    CHECK(m->p2 == Vec2{120, 105});
    CHECK_FALSE(MeasureOf(v, d, {hole, corner}));   // end-on: no projected shaft axis
    d.edges[0] = LinearReference(Ref({}), "x");
    m = MeasureOf(v, d, {hole, corner});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(15));
    d.edges[0] = LinearReference(Ref({}), "y");
    d.edges[1] = Ref({});
    m = MeasureOf(v, d, {hole, Line({40, 0, 0}, {40, 0, 10})});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(32));
    d.edges[0] = LinearReference(Ref({}), "center");
    d.axis = DimensionAxis::Horizontal;
    m = MeasureOf(v, d, {hole, Line({40, 0, 0}, {40, 0, 60})});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(32));
    d.axis = DimensionAxis::Vertical;
    m = MeasureOf(v, d, {hole, Line({0, 0, 10}, {40, 0, 10})});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(15));
    // A directed measurement intersects an oblique line along the chosen
    // direction. The component of its shortest normal would only be 8.5.
    const auto oblique = Line({0, 0, 0}, {40, 0, 40});
    for (const auto axis : {DimensionAxis::Horizontal, DimensionAxis::Vertical}) {
        d.axis = axis;
        m = MeasureOf(v, d, {hole, oblique});
        REQUIRE(m);
        CHECK(m->value == doctest::Approx(17));
    }
    d.axis = DimensionAxis::Aligned;
    d.edges[0] = Ref({});
    m = MeasureOf(v, d, {Line({0, 0, 0}, {40, 0, 0}), Line({0, 0, 30}, {40, 0, 30})});
    REQUIRE(m);
    CHECK(m->value == doctest::Approx(30));   // legacy references still measure across
}

TEST_CASE("linear pick uses the displayed centre cross and the ends of the side axis at sheet scale") {
    View v = Front({1, 2});
    ViewLines lines;
    lines.marks.push_back({{8, 24}, 4});
    lines.axes.push_back({{30, 0}, {30, 40}});
    const auto pick = [&](Vec2 p) { return PickCenterLine(v, lines, p, 0.2); };
    const auto center = pick({104.1, 112});
    REQUIRE(center);
    CHECK(center->kind == "center");
    CHECK(center->point == Vec2{8, 24});
    const auto arm = pick({108.9, 112.1});
    REQUIRE(arm);
    CHECK(arm->kind == "x");   // radius * 1/2 + 3 mm overrun
    CHECK_FALSE(pick({109.5, 112}));
    const auto other = pick({104, 109});
    REQUIRE(other);
    CHECK(other->kind == "y");
    const auto axis = pick({115, 116});
    REQUIRE(axis);
    CHECK(axis->kind == "axis");
    CHECK(axis->point == Vec2{30, 40});
    CHECK(axis->direction == Vec2{0, 1});
    CHECK_FALSE(pick({115, 124}));
    v.axes = false;
    CHECK_FALSE(pick({104, 112}));
    CHECK_FALSE(pick({115, 116}));
}

TEST_SUITE_END();
