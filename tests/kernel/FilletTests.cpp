#include "../Fixtures.h"
#include "core/I18n.h"
#include "document/BzcFile.h"
#include "document/EdgeFeature.h"
#include "kernel/Model.h"
#include "kernel/occt/ModelImpl.h"
#include "kernel/occt/EdgeMatch.h"
#include "kernel/occt/Fillet.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepGProp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <GProp_GProps.hxx>

#include <doctest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <string>

// The fast set: every pull request runs it (bz_tests -ts=fast, STAB-0 step 4).
TEST_SUITE_BEGIN("fast");

using namespace bz;
using namespace bz::test;
using doc::CurveKind;
using doc::EdgeReference;
using doc::FeatureState;
using doc::SurfaceKind;

namespace {

constexpr double kBoxVolume = 120.0 * 80.0 * 30.0;

/// The top front edge of a box from z = 0 to 30, front face toward -Y.
EdgeReference TopFrontEdge(double frontY = -40.0) {
    EdgeReference e;
    e.curve = CurveKind::Line;
    e.direction = {1, 0, 0};
    e.middle = {0, frontY, 30};
    e.faces = {{{SurfaceKind::Plane, {0, -1, 0}}, {SurfaceKind::Plane, {0, 0, 1}}}};
    return e;
}

EdgeReference RearRightEdge() {
    EdgeReference e;
    e.curve = CurveKind::Line;
    e.direction = {0, 0, 1};
    e.middle = {60, 40, 15};
    e.faces = {{{SurfaceKind::Plane, {1, 0, 0}}, {SurfaceKind::Plane, {0, 1, 0}}}};
    return e;
}

struct Box {
    doc::Document       d;
    doc::SketchFeature* sketch = nullptr;
    Box() {
        sketch = &AddSketch(d);
        AddRect(d, *sketch, {-60, -40}, {60, 40});
        AddExtrude(d, sketch->id, "30");
    }
    template <class F>
    F& Add(const std::string& size) {
        auto f = std::make_unique<F>();
        f->id = d.Ids().Next();
        f->name = d.UniqueFeatureName("Операция");
        f->edges = {TopFrontEdge()};
        std::vector<Parameter*> params;
        f->CollectParameters(params);
        for (Parameter* p : params) p->expression = size;
        auto* raw = f.get();
        d.Insert(std::move(f), d.FeatureCount());
        return *raw;
    }
};

} // namespace

TEST_CASE("fillet rounds a box edge") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("5");
    kernel::Model model;
    model.Rebuild(b.d);
    REQUIRE(fillet.status.state == FeatureState::Ok);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume - (1 - kPi / 4) * 25 * 120).epsilon(1e-4));
}

TEST_CASE("the edge is found again after the box changes size") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("5");
    kernel::Model model;
    model.Rebuild(b.d);
    REQUIRE(fillet.status.state == FeatureState::Ok);

    // Wider and deeper box: the stored middle point is now off, the faces still match.
    for (auto& p : b.sketch->sketch.points)
        if (!p.isOrigin) p.pos = {p.pos.x * 1.5, p.pos.y * 1.25};
    b.d.MarkChanged(0);
    model.Rebuild(b.d);
    REQUIRE(fillet.status.state == FeatureState::Ok);
    const double volume = 180.0 * 100.0 * 30.0 - (1 - kPi / 4) * 25 * 180;
    CHECK(model.Volume() == doctest::Approx(volume).epsilon(1e-4));
}

TEST_CASE("chamfer bevels a box edge") {
    Box b;
    auto& chamfer = b.Add<doc::ChamferFeature>("3");
    kernel::Model model;
    model.Rebuild(b.d);
    REQUIRE(chamfer.status.state == FeatureState::Ok);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume - 0.5 * 9 * 120).epsilon(1e-4));
}

TEST_CASE("a fillet too big is an error and leaves the body as it was") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("50");
    kernel::Model model;
    model.Rebuild(b.d);
    CHECK(fillet.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume));
}

TEST_CASE("oversized single-edge fillet suggests a radius that builds") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("50");
    kernel::Model model;
    model.Rebuild(b.d);
    REQUIRE(fillet.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume));
    const std::string prefix = "На этом ребре проверен меньший радиус: ";
    const auto at = fillet.status.message.find(prefix);
    REQUIRE(at != std::string::npos);
    const auto first = at + prefix.size();
    const auto last = fillet.status.message.find(" мм", first);
    REQUIRE(last != std::string::npos);
    const auto suggestion = fillet.status.message.substr(first, last - first);
    const double radius = std::stod(suggestion);
    REQUIRE(radius > 0);
    REQUIRE(radius < 30);
    fillet.radius.expression = suggestion;
    b.d.MarkChanged(2);
    model.Rebuild(b.d);
    REQUIRE(fillet.status.state == FeatureState::Ok);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume - (1 - kPi / 4) * radius * radius * 120).epsilon(1e-6));
}

TEST_CASE("partial fillet keeps the viable selected edge and warns") {
    for (bool reverse : {false, true}) {
        Box b;
        auto& fillet = b.Add<doc::FilletFeature>("35");
        fillet.edges.push_back(RearRightEdge());
        if (reverse) std::swap(fillet.edges[0], fillet.edges[1]);

        kernel::Model model;
        model.Rebuild(b.d);
        REQUIRE(fillet.status.state == FeatureState::Warning);
        CHECK(fillet.status.message.find("Построено рёбер: 1 из 2") != std::string::npos);
        CHECK(model.Volume() == doctest::Approx(kBoxVolume - (1 - kPi / 4) * 35 * 35 * 30).epsilon(1e-6));
        REQUIRE(model.GetImpl().bodies.size() == 1);

        int cylinders = 0;
        for (TopExp_Explorer it(model.GetImpl().bodies.front().shape, TopAbs_FACE); it.More(); it.Next()) {
            const BRepAdaptor_Surface surface(TopoDS::Face(it.Current()));
            if (surface.GetType() != GeomAbs_Cylinder) continue;
            const auto c = surface.Cylinder();
            CHECK(c.Radius() == doctest::Approx(35));
            CHECK(c.Location().X() == doctest::Approx(25));
            CHECK(c.Location().Y() == doctest::Approx(5));
            CHECK(std::abs(c.Axis().Direction().Z()) == doctest::Approx(1));
            ++cylinders;
        }
        CHECK(cylinders == 1);
    }
}

TEST_CASE("partial fillet distinguishes missing and conflicting references after document reload") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("35");
    fillet.edges.push_back(RearRightEdge());
    EdgeReference missing = TopFrontEdge();
    missing.faces = {{{SurfaceKind::Cylinder, {0, 0, 1}}, {SurfaceKind::Torus, {}}}};
    fillet.edges.push_back(missing);
    fillet.edges.push_back(TopFrontEdge(-41));   // also resolves to the top front edge, but is farther away

    auto reopened = doc::DocumentFromJson(doc::DocumentToJson(b.d));
    REQUIRE(reopened);
    kernel::Model model;
    model.Rebuild(*reopened);
    const auto* op = reopened->FindAs<doc::FilletFeature>(fillet.id);
    REQUIRE(op);
    CHECK(op->status.state == FeatureState::Warning);
    CHECK(op->status.message == "Построено рёбер: 1 из 4. Уменьшите радиус или измените выбор."
                                " Ссылок исключено из-за совпадения рёбер: 1. Не найдено рёбер: 1.");
    CHECK(model.Volume() == doctest::Approx(kBoxVolume - (1 - kPi / 4) * 35 * 35 * 30).epsilon(1e-6));
}

TEST_CASE("fillet rebuild translates the complete status through the shipped catalogs") {
    const struct RestoreLanguage {
        ~RestoreLanguage() { (void)i18n::Use({"ru", "Русский", {}, true}); }
    } restore;

    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("2");
    auto missing = TopFrontEdge();
    missing.faces = {{{SurfaceKind::Cylinder, {0, 0, 1}}, {SurfaceKind::Torus, {}}}};
    const auto conflict = TopFrontEdge(-41);
    kernel::Model model;
    const auto rebuild = [&](std::vector<EdgeReference> refs, const char* radius = "2") {
        fillet.edges = std::move(refs);
        fillet.radius.expression = radius;
        b.d.MarkChanged(2);
        model.Rebuild(b.d);
        CHECK(fillet.status.state == FeatureState::Warning);
        return Tr(fillet.status.message);
    };
    SUBCASE("English") {
        REQUIRE(i18n::Use({"en", "English", BZ_SOURCE_DIR "/assets/lang/en.json", true}));
        CHECK(rebuild({TopFrontEdge(), conflict}) ==
              "Edge references discarded because they matched the same edge: 1. Edges not found: 0.");
        CHECK(rebuild({TopFrontEdge(), conflict, missing}) ==
              "Edge references discarded because they matched the same edge: 1. Edges not found: 1.");
        CHECK(rebuild({TopFrontEdge(), RearRightEdge(), conflict, missing}, "35") ==
              "Edges built: 1 of 4. Reduce the radius or change the selection. "
              "Edge references discarded because they matched the same edge: 1. Edges not found: 1.");
        CHECK(rebuild({TopFrontEdge(), missing}) == "Edges not found: 1");
        CHECK(rebuild({TopFrontEdge(), RearRightEdge()}, "35") ==
              "Edges built: 1 of 2. Reduce the radius or change the selection.");
        CHECK(rebuild({TopFrontEdge(), RearRightEdge(), missing}, "35") ==
              "Edges built: 1 of 3. Reduce the radius or change the selection. Edges not found: 1.");
    }
    SUBCASE("German") {
        REQUIRE(i18n::Use({"de", "Deutsch", BZ_SOURCE_DIR "/translations/de.json", false}));
        CHECK(rebuild({TopFrontEdge(), conflict}) ==
              "Kantenreferenzen verworfen, weil sie auf dieselbe Kante verweisen: 1. Kanten nicht gefunden: 0.");
        CHECK(rebuild({TopFrontEdge(), conflict, missing}) ==
              "Kantenreferenzen verworfen, weil sie auf dieselbe Kante verweisen: 1. Kanten nicht gefunden: 1.");
        CHECK(rebuild({TopFrontEdge(), RearRightEdge(), conflict, missing}, "35") ==
              "Kanten bearbeitet: 1 von 4. Radius verkleinern oder Auswahl ändern. "
              "Kantenreferenzen verworfen, weil sie auf dieselbe Kante verweisen: 1. Kanten nicht gefunden: 1.");
        CHECK(rebuild({TopFrontEdge(), missing}) == "Kanten nicht gefunden: 1");
    }
    SUBCASE("Ukrainian") {
        REQUIRE(i18n::Use({"uk", "Українська", BZ_SOURCE_DIR "/translations/uk.json", false}));
        CHECK(rebuild({TopFrontEdge(), conflict}) ==
              "Відкинуто посилань, що вказують на те саме ребро: 1. Не знайдено ребер: 0.");
        CHECK(rebuild({TopFrontEdge(), conflict, missing}) ==
              "Відкинуто посилань, що вказують на те саме ребро: 1. Не знайдено ребер: 1.");
        CHECK(rebuild({TopFrontEdge(), RearRightEdge(), conflict, missing}, "35") ==
              "Побудовано ребер: 1 із 4. Зменште радіус або змініть вибір. "
              "Відкинуто посилань, що вказують на те саме ребро: 1. Не знайдено ребер: 1.");
        CHECK(rebuild({TopFrontEdge(), missing}) == "Не знайдено ребер: 1");
    }
}

TEST_CASE("fillet helper without warning consumer does not return a partial shape") {
    Box b;
    kernel::Model model;
    model.Rebuild(b.d);
    const auto& body = model.GetImpl().bodies.back().shape;
    auto edges = kernel::occt::ResolveEdges({TopFrontEdge(), RearRightEdge()}, body);
    REQUIRE(edges[0]);
    REQUIRE(edges[1]);
    CHECK_FALSE(kernel::occt::MakeFillet(body, {*edges[0], *edges[1]}, 35));
    CHECK(model.Volume() == doctest::Approx(kBoxVolume));
}

TEST_CASE("failed partial fillet leaves the body as it was") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("50");
    auto rear = TopFrontEdge(40);
    rear.faces[0] = {SurfaceKind::Plane, {0, 1, 0}};
    fillet.edges.push_back(rear);
    kernel::Model model;
    model.Rebuild(b.d);
    CHECK(fillet.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume));
}

TEST_CASE("an edge that no longer exists is reported") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("2");
    fillet.edges[0].faces = {{{SurfaceKind::Cylinder, {0, 0, 1}}, {SurfaceKind::Torus, {}}}};
    kernel::Model model;
    model.Rebuild(b.d);
    CHECK(fillet.status.state == FeatureState::Error);
    CHECK(fillet.status.message == "Рёбра операции не найдены: модель изменилась слишком сильно");
    CHECK(model.Volume() == doctest::Approx(kBoxVolume));
}

TEST_CASE("fillet and chamfer survive a json round trip") {
    Box b;
    b.Add<doc::FilletFeature>("4");
    b.Add<doc::ChamferFeature>("1.5");
    const std::string json = doc::DocumentToJson(b.d);
    Expected<doc::Document> loaded = doc::DocumentFromJson(json);
    REQUIRE(loaded.HasValue());
    CHECK(doc::DocumentToJson(*loaded) == json);
}

// The top front edge: its reference face is the top (normal +Z), the
// other one the front (-Y). Legs: a on the reference face, b on the other.
TEST_CASE("chamfer with two distances measures the first on the upper face") {
    Box b;
    auto& chamfer = b.Add<doc::ChamferFeature>("2");
    chamfer.mode = doc::ChamferMode::TwoDistances;
    chamfer.distance.expression = "2";
    chamfer.distance2.expression = "5";
    kernel::Model model;
    model.Rebuild(b.d);
    REQUIRE(chamfer.status.state == FeatureState::Ok);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume - 0.5 * 2 * 5 * 120).epsilon(1e-4));
    // The cut-off prism (legs a along the top, b down the front) moves the
    // centre of mass: z = (V·15 − v·(30 − b/3)) / (V − v).
    const auto centreZ = [](double top, double down) {
        const double v = 0.5 * top * down * 120;
        return (kBoxVolume * 15 - v * (30 - down / 3)) / (kBoxVolume - v);
    };
    auto props = model.Properties();
    REQUIRE(props);
    CHECK(props->centre.z == doctest::Approx(centreZ(2, 5)).epsilon(1e-6));

    chamfer.flipped = true;   // 2 on the front face now: same volume, other shape
    b.d.MarkChanged(2);
    model.Rebuild(b.d);
    REQUIRE(chamfer.status.state == FeatureState::Ok);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume - 0.5 * 2 * 5 * 120).epsilon(1e-4));
    props = model.Properties();
    REQUIRE(props);
    CHECK(props->centre.z == doctest::Approx(centreZ(5, 2)).epsilon(1e-6));
}

TEST_CASE("chamfer by distance and angle: any angle, measured from the reference face") {
    for (const double degrees : {15.0, 30.0, 60.0, 75.0}) {
        Box b;
        auto& chamfer = b.Add<doc::ChamferFeature>("3");
        chamfer.mode = doc::ChamferMode::DistanceAngle;
        chamfer.angle.expression = std::to_string(degrees);
        kernel::Model model;
        model.Rebuild(b.d);
        REQUIRE(chamfer.status.state == FeatureState::Ok);
        // 3 on the top face; the bevel at `degrees` to the top: the leg down
        // the front face is 3·tan(angle).
        const double other = 3 * std::tan(degrees * kPi / 180);
        CHECK(model.Volume() == doctest::Approx(kBoxVolume - 0.5 * 3 * other * 120).epsilon(1e-4));
    }
}

TEST_CASE("chamfer angle of 90° or more is an error") {
    Box b;
    auto& chamfer = b.Add<doc::ChamferFeature>("3");
    chamfer.mode = doc::ChamferMode::DistanceAngle;
    chamfer.angle.expression = "90";
    kernel::Model model;
    model.Rebuild(b.d);
    CHECK(chamfer.status.state == FeatureState::Error);
}

TEST_CASE("a chamfer from an old file (no mode) keeps equal distances") {
    const char* json = R"({"type":"chamfer","id":7,"name":"Фаска1","distance":{"name":"d3","expression":"2","quantity":"length","value":2},"edges":[]})";
    doc::ChamferFeature f;
    REQUIRE(f.LoadFields(nlohmann::json::parse(json)).IsOk());
    CHECK(f.mode == doc::ChamferMode::EqualDistance);
    CHECK(f.distance.expression == "2");
    CHECK_FALSE(f.flipped);
}

TEST_CASE("chamfer: one edge turned on its own") {
    Box b;
    auto& chamfer = b.Add<doc::ChamferFeature>("2");
    EdgeReference back = TopFrontEdge(40.0);
    back.faces = {{{SurfaceKind::Plane, {0, 1, 0}}, {SurfaceKind::Plane, {0, 0, 1}}}};
    chamfer.edges.push_back(back);
    chamfer.mode = doc::ChamferMode::TwoDistances;
    chamfer.distance2.expression = "5";
    const double v = 0.5 * 2 * 5 * 120;
    // Both legs measured as (along the top, down the side): prisms' centres at 30 − down/3.
    const auto centreZ = [&](double downFront, double downBack) {
        return (kBoxVolume * 15 - v * (30 - downFront / 3) - v * (30 - downBack / 3)) / (kBoxVolume - 2 * v);
    };
    kernel::Model model;
    model.Rebuild(b.d);
    REQUIRE(chamfer.status.state == FeatureState::Ok);
    auto props = model.Properties();
    REQUIRE(props);
    CHECK(props->centre.z == doctest::Approx(centreZ(5, 5)).epsilon(1e-6));

    chamfer.FlipAt(1);   // the back edge only: 5 along the top, 2 down
    CHECK(chamfer.FlippedAt(1));
    CHECK_FALSE(chamfer.FlippedAt(0));
    b.d.MarkChanged(2);
    model.Rebuild(b.d);
    REQUIRE(chamfer.status.state == FeatureState::Ok);
    props = model.Properties();
    REQUIRE(props);
    CHECK(props->centre.z == doctest::Approx(centreZ(5, 2)).epsilon(1e-6));

    chamfer.flipped = true;   // all turned: the back edge back where it began
    CHECK_FALSE(chamfer.FlippedAt(1));
    b.d.MarkChanged(2);
    model.Rebuild(b.d);
    props = model.Properties();
    REQUIRE(props);
    CHECK(props->centre.z == doctest::Approx(centreZ(2, 5)).epsilon(1e-6));

    // Kept in the file.
    const std::string json = doc::DocumentToJson(b.d);
    Expected<doc::Document> loaded = doc::DocumentFromJson(json);
    REQUIRE(loaded.HasValue());
    const auto* read = loaded->FindAs<doc::ChamferFeature>(chamfer.id);
    REQUIRE(read);
    CHECK(read->flippedEdges.size() == 1);
    CHECK_FALSE(read->FlippedAt(1));
    CHECK(read->FlippedAt(0));
}

TEST_CASE("fillet and chamfer report two selected edges collapsing to one") {
    for (const bool round : {false, true}) {
        CAPTURE(round);
        doc::Document d;
        auto& stepped = AddSketch(d);
        const Vec2 corners[]{{-60, -40}, {0, -40}, {0, -30}, {60, -30}, {60, 40}, {-60, 40}};
        ObjectId points[6];
        for (std::size_t i = 0; i < 6; ++i) points[i] = stepped.sketch.AddPoint(d.Ids(), corners[i]);
        for (std::size_t i = 0; i < 6; ++i) stepped.sketch.AddLine(d.Ids(), points[i], points[(i + 1) % 6]);
        auto& original = AddExtrude(d, stepped.id, "30");

        auto& secondSketch = AddSketch(d);
        AddRect(d, secondSketch, {-60, 40.1}, {60, 120.1});
        const ObjectId decoy = AddExtrude(d, secondSketch.id, "30").id;

        std::unique_ptr<doc::EdgeFeature> op;
        if (round) op = std::make_unique<doc::FilletFeature>();
        else op = std::make_unique<doc::ChamferFeature>();
        op->id = d.Ids().Next();
        auto right = TopFrontEdge(-30);
        right.middle.x = 30;
        auto left = TopFrontEdge(-40);
        left.middle.x = -30;
        op->edges = {right, left};  // the poorer match deliberately comes first after the step is removed
        std::vector<Parameter*> params;
        op->CollectParameters(params);
        for (Parameter* p : params) p->expression = "2";
        auto& feature = *op;
        d.Insert(std::move(op), d.FeatureCount());

        kernel::Model model;
        const auto volumeOf = [&](ObjectId id) {
            for (const auto& body : model.GetImpl().bodies) {
                if (body.id != id) continue;
                GProp_GProps props;
                BRepGProp::VolumeProperties(body.shape, props);
                return props.Mass();
            }
            return 0.0;
        };
        const double cutArea = round ? 4 * (1 - kPi / 4) : 2;
        model.Rebuild(d);
        REQUIRE_MESSAGE(feature.status.state == FeatureState::Ok, feature.status.message);
        // Two 60 mm edges, separated at the vertical step by 10 mm.
        CHECK(volumeOf(original.id) == doctest::Approx((120 * 80 - 60 * 10) * 30 - cutArea * 120).epsilon(1e-6));
        CHECK(volumeOf(decoy) == doctest::Approx(kBoxVolume));

        // Delete the step. On the plain rectangle there is now only one
        // physical top-front edge; it must never count as two.
        stepped.sketch = {};
        AddRect(d, stepped, {-60, -40}, {60, 40});
        d.MarkChanged(0);
        model.Rebuild(d);
        CHECK(feature.status.state == FeatureState::Warning);
        CHECK(feature.status.message == "Ссылок исключено из-за совпадения рёбер: 1. Не найдено рёбер: 0.");
        CHECK(volumeOf(original.id) == doctest::Approx(kBoxVolume - cutArea * 120).epsilon(1e-6));
        CHECK(volumeOf(decoy) == doctest::Approx(kBoxVolume));

        if (auto* chamfer = dynamic_cast<doc::ChamferFeature*>(&feature)) {
            chamfer->mode = doc::ChamferMode::TwoDistances;
            chamfer->distance2.expression = "5";
            chamfer->FlipAt(0);   // flipped choice belongs to the discarded reference
            d.MarkChanged(static_cast<std::size_t>(d.IndexOf(feature.id)));
            model.Rebuild(d);
            REQUIRE(feature.status.state == FeatureState::Warning);
            const auto props = model.Properties();
            REQUIRE(props);
            const double removed = 0.5 * 2 * 5 * 120;
            const double expectedZ = (2 * kBoxVolume * 15 - removed * (30 - 5.0 / 3)) / (2 * kBoxVolume - removed);
            CHECK(props->centre.z == doctest::Approx(expectedZ).epsilon(1e-6));
        }

        // A missing edge with unmatchable geometry is still a partial operation.
        feature.edges[0].faces = {{{SurfaceKind::Cylinder, {0, 0, 1}}, {SurfaceKind::Torus, {}}}};
        d.MarkChanged(static_cast<std::size_t>(d.IndexOf(feature.id)));
        model.Rebuild(d);
        CHECK(feature.status.state == FeatureState::Warning);
        CHECK(feature.status.message == "Не найдено рёбер: 1");
        CHECK(volumeOf(decoy) == doctest::Approx(kBoxVolume));

        // Two equally close references cannot choose one another's settings.
        right.middle.y = -40;
        feature.edges = {right, left};
        d.MarkChanged(static_cast<std::size_t>(d.IndexOf(feature.id)));
        model.Rebuild(d);
        CHECK(feature.status.state == FeatureState::Error);
        CHECK(feature.status.message == "Ссылок исключено из-за совпадения рёбер: 2. Не найдено рёбер: 0.");
        CHECK(volumeOf(original.id) == doctest::Approx(kBoxVolume));
        CHECK(volumeOf(decoy) == doctest::Approx(kBoxVolume));
    }
}

TEST_SUITE_END();
