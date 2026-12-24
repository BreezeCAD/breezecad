#include "../Fixtures.h"
#include "document/BzcFile.h"
#include "document/EdgeFeature.h"
#include "kernel/Model.h"
#include "kernel/Topology.h"
#include "kernel/occt/ModelImpl.h"

#include <BRepCheck_Analyzer.hxx>
#include <doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <utility>
#include <vector>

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

static std::pair<EdgeReference, EdgeReference> CylinderEdges(doc::Document& d, kernel::Model& model) {
    auto& sketch = AddSketch(d);
    AddCircle(d, sketch, {0, 0}, 10);
    AddExtrude(d, sketch.id, "20");
    model.Rebuild(d);

    // Use the actual part.edges references, including the seam of the lateral face.
    const auto t = kernel::DescribeTopology(model);
    const auto rim = std::ranges::find_if(t.edges, [](const auto& e) { return e.kind == CurveKind::Circle && e.middle.z > 19; });
    const auto seam = std::ranges::find_if(t.edges, [](const auto& e) {
        return e.kind == CurveKind::Line && e.faces.size() == 1;
    });
    REQUIRE(rim != t.edges.end());
    REQUIRE(seam != t.edges.end());
    return {rim->ref, seam->ref};
}

TEST_CASE("a cylinder seam cannot silently count as a filleted edge") {
    doc::Document d;
    kernel::Model model;
    const auto [rim, seam] = CylinderEdges(d, model);
    auto f = std::make_unique<doc::FilletFeature>();
    f->id = d.Ids().Next();
    f->name = d.UniqueFeatureName("Сопряжение");
    f->radius.name = d.NextParameterName();
    f->radius.expression = "2";
    auto& fillet = *f;
    d.Insert(std::move(f), d.FeatureCount());
    const auto check = [&](std::vector<EdgeReference> edges, FeatureState expected) {
        fillet.edges = std::move(edges);
        d.MarkChanged(2);
        model.Rebuild(d);
        INFO(fillet.status.message);
        CHECK(fillet.status.state == expected);
        if (expected != FeatureState::Ok) CHECK_FALSE(fillet.status.message.empty());
        else CHECK(fillet.status.message.empty());
        if (expected == FeatureState::Warning) {
            const auto location = std::format("({:.2f}; {:.2f}; 10.00)", seam.middle.x, seam.middle.y);
            CHECK(fillet.status.message.find(location) != std::string::npos);
            CHECK(fillet.status.message.find(location) == fillet.status.message.rfind(location));
            CHECK(fillet.status.message.find("«Сопряжение»") != std::string::npos);
            CHECK(fillet.status.message.find("Обработано рёбер: 1 из 2") != std::string::npos);
            CHECK(fillet.status.message.find("Пропущены швы") != std::string::npos);
        }
        REQUIRE(model.GetImpl().bodies.size() == 1);
        CHECK(BRepCheck_Analyzer(model.GetImpl().bodies.front().shape).IsValid());

        constexpr double cylinder = kPi * 100 * 20;
        const auto result = kernel::DescribeTopology(model);
        if (expected == FeatureState::Error) {
            CHECK(model.Volume() == doctest::Approx(cylinder).epsilon(1e-9));
            CHECK(result.faces.size() == 3);
            return;
        }
        // Revolve the removed 2 x 2 square minus a quarter disk around Z.
        // Its first moment about radius 8 is 2^3 * (1/2 - 1/3).
        const double removed = 2 * kPi * (8 * (4 - kPi) + 8.0 / 6);
        CHECK(model.Volume() == doctest::Approx(cylinder - removed).epsilon(1e-8));
        const auto torus = std::ranges::find(result.faces, SurfaceKind::Torus, &kernel::FaceInfo::kind);
        REQUIRE(torus != result.faces.end());
        REQUIRE(torus->axis);
        CHECK(torus->axis->radius == doctest::Approx(2).epsilon(1e-8));
        CHECK(torus->boxMin.z == doctest::Approx(18).epsilon(1e-7));
        CHECK(torus->boxMax.z == doctest::Approx(20).epsilon(1e-7));
    };
    check({rim}, FeatureState::Ok);
    check({rim, rim}, FeatureState::Ok);   // already in the contour, not a missing edge
    check({rim, seam}, FeatureState::Warning);
    // EdgeRefs keeps repeated picks. Count distinct edges and locate a skipped seam once.
    check({rim, rim, seam}, FeatureState::Warning);
    check({seam, rim, seam}, FeatureState::Warning);
    // The box edge cannot exist on this cylinder. Losing its reference must
    // not hide the location of the skipped seam among the two found edges.
    check({seam, TopFrontEdge(), rim}, FeatureState::Warning);
    CHECK(fillet.status.message.starts_with("Не найдено рёбер: 1. Операция «Сопряжение» выполнена частично."));
    check({seam, rim}, FeatureState::Warning);
    CHECK(fillet.status.message.find("Не найдено рёбер") == std::string::npos);
    check({seam}, FeatureState::Error);
    check({seam, TopFrontEdge()}, FeatureState::Error);
    check({rim}, FeatureState::Ok);
}

TEST_CASE("a cylinder seam cannot silently count as a bevelled edge") {
    using doc::ChamferMode;
    doc::Document d;
    kernel::Model model;
    const auto [rim, seam] = CylinderEdges(d, model);
    auto f = std::make_unique<doc::ChamferFeature>();
    f->id = d.Ids().Next();
    f->name = d.UniqueFeatureName("Фаска");
    f->distance.expression = "2";
    f->distance2.expression = "3";
    f->angle.expression = "30";
    auto& bevel = *f;
    d.Insert(std::move(f), d.FeatureCount());
    const auto check = [&](std::vector<EdgeReference> edges, FeatureState expected, double across, double down) {
        CAPTURE(across);
        CAPTURE(down);
        bevel.edges = std::move(edges);
        d.MarkChanged(2);
        model.Rebuild(d);
        INFO(bevel.status.message);
        CHECK(bevel.status.state == expected);
        if (expected == FeatureState::Warning) {
            const auto location = std::format("({:.2f}; {:.2f}; 10.00)", seam.middle.x, seam.middle.y);
            CHECK(bevel.status.message.find(location) != std::string::npos);
            CHECK(bevel.status.message.find(location) == bevel.status.message.rfind(location));
            CHECK(bevel.status.message.find("«Фаска»") != std::string::npos);
            CHECK(bevel.status.message.find("Обработано рёбер: 1 из 2") != std::string::npos);
            CHECK(bevel.status.message.find("Пропущены швы") != std::string::npos);
        } else if (expected == FeatureState::Ok) CHECK(bevel.status.message.empty());
        else CHECK_FALSE(bevel.status.message.empty());
        REQUIRE(model.GetImpl().bodies.size() == 1);
        CHECK(BRepCheck_Analyzer(model.GetImpl().bodies.front().shape).IsValid());
        const auto result = kernel::DescribeTopology(model);
        constexpr double cylinder = kPi * 100 * 20;
        if (expected == FeatureState::Error) {
            CHECK(model.Volume() == doctest::Approx(cylinder).epsilon(1e-9));
            CHECK(result.faces.size() == 3);
            return;
        }
        // The centroid of the removed right triangle travels at radius 10 - across/3.
        const double removed = kPi * across * down * (10 - across / 3);
        CHECK(model.Volume() == doctest::Approx(cylinder - removed).epsilon(1e-8));
        const auto cone = std::ranges::find(result.faces, SurfaceKind::Cone, &kernel::FaceInfo::kind);
        REQUIRE(cone != result.faces.end());
        CHECK(cone->boxMin.z == doctest::Approx(20 - down).epsilon(1e-7));
        CHECK(cone->boxMax.z == doctest::Approx(20).epsilon(1e-7));
        const auto top = std::ranges::find_if(result.faces, [](const auto& face) {
            return face.kind == SurfaceKind::Plane && face.normal.z > 0.99;
        });
        REQUIRE(top != result.faces.end());
        CHECK(top->area == doctest::Approx(kPi * (10 - across) * (10 - across)).epsilon(1e-8));
    };
    check({rim}, FeatureState::Ok, 2, 2);
    check({rim, rim}, FeatureState::Ok, 2, 2);
    check({rim, seam}, FeatureState::Warning, 2, 2);
    check({seam}, FeatureState::Error, 0, 0);
    bevel.mode = ChamferMode::TwoDistances;
    check({seam}, FeatureState::Error, 0, 0);
    check({seam, rim, rim}, FeatureState::Warning, 2, 3);
    check({seam, rim}, FeatureState::Warning, 2, 3);
    bevel.FlipAt(1);
    check({seam, TopFrontEdge(), rim}, FeatureState::Warning, 3, 2);
    CHECK(bevel.status.message.starts_with("Не найдено рёбер: 1. Операция «Фаска» выполнена частично."));
    bevel.flippedEdges.clear();
    bevel.mode = ChamferMode::DistanceAngle;
    check({seam}, FeatureState::Error, 0, 0);
    check({rim, seam, seam}, FeatureState::Warning, 2, 2 / std::sqrt(3.0));
    check({rim, seam}, FeatureState::Warning, 2, 2 / std::sqrt(3.0));
    check({rim}, FeatureState::Ok, 2, 2 / std::sqrt(3.0));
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
    CHECK(fillet.status.message.find("Сбой на контуре у точки (0.00; -40.00; 30.00)") != std::string::npos);
    CHECK(model.Volume() == doctest::Approx(kBoxVolume));
}

TEST_CASE("an edge that no longer exists is reported") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("2");
    fillet.edges[0].faces = {{{SurfaceKind::Cylinder, {0, 0, 1}}, {SurfaceKind::Torus, {}}}};
    kernel::Model model;
    model.Rebuild(b.d);
    CHECK(fillet.status.state == FeatureState::Error);
}

TEST_CASE("an ambiguous edge prevents filleting even when another edge resolves") {
    Box b;
    auto& fillet = b.Add<doc::FilletFeature>("2");
    // A reference with only the top face recorded, midway between the front and back edges.
    EdgeReference ambiguous = TopFrontEdge(0);
    ambiguous.faces[0] = {};
    fillet.edges.push_back(ambiguous);

    kernel::Model model;
    model.Rebuild(b.d);
    CHECK(fillet.status.state == FeatureState::Error);
    CHECK(fillet.status.message == "Ребро не найдено однозначно: выберите заново");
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

namespace {
EdgeReference LineEdge(Vec3 middle, Vec3 dir, Vec3 n1, Vec3 n2) {
    EdgeReference e;
    e.curve = CurveKind::Line;
    e.direction = dir;
    e.middle = middle;
    e.faces = {{{SurfaceKind::Plane, n1}, {SurfaceKind::Plane, n2}}};
    return e;
}
} // namespace

// Скругление «понимает территорию»: группа рёбер, где одно не строится,
// больше не отказывает целиком — строятся остальные, предупреждение
// называет место; одно ребро, которое не строится, — подсказка радиуса.
TEST_CASE("скругление: ребро, которое не строится, не валит остальные") {
    doc::Document d;
    auto& base = AddSketch(d);
    AddRect(d, base, {0, 0}, {40, 20});
    AddExtrude(d, base.id, "10");
    auto& rib = AddSketch(d);
    rib.placement.frame.origin = {0, 0, 10};
    AddRect(d, rib, {19, 0}, {21, 20});
    AddExtrude(d, rib.id, "5", doc::BooleanOp::Join);
    auto f = std::make_unique<doc::FilletFeature>();
    f->id = d.Ids().Next();
    f->name = "Скругление";
    f->edges = {LineEdge({20, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 0, -1}),     // bottom front edge: builds
                LineEdge({19, 10, 15}, {0, 1, 0}, {-1, 0, 0}, {0, 0, 1})};   // the rib's top edge, 2 mm wide: R3 cannot
    std::vector<Parameter*> ps;
    f->CollectParameters(ps);
    for (Parameter* p : ps) p->expression = "3";
    auto* fillet = f.get();
    d.Insert(std::move(f), d.FeatureCount());
    kernel::Model model;
    model.Rebuild(d);
    CHECK(fillet->status.state == FeatureState::Warning);
    CHECK(fillet->status.message.find("1 рёбрах из 2") != std::string::npos);
    const double plain = 40 * 20 * 10 + 2 * 20 * 5;
    const double rounded = 9 * (1 - kPi / 4) * 40;   // R3 along the 40 mm bottom edge
    CHECK(model.Volume() == doctest::Approx(plain - rounded).epsilon(1e-6));
}

TEST_CASE("скругление: одно ребро с большим радиусом — подсказка, какой строится") {
    doc::Document d;
    auto& base = AddSketch(d);
    AddRect(d, base, {0, 0}, {10, 10});
    AddExtrude(d, base.id, "4");
    auto f = std::make_unique<doc::FilletFeature>();
    f->id = d.Ids().Next();
    f->name = "Скругление";
    f->edges = {LineEdge({5, 0, 4}, {1, 0, 0}, {0, -1, 0}, {0, 0, 1})};
    std::vector<Parameter*> ps;
    f->CollectParameters(ps);
    for (Parameter* p : ps) p->expression = "6";
    auto* fillet = f.get();
    d.Insert(std::move(f), d.FeatureCount());
    kernel::Model model;
    model.Rebuild(d);
    CHECK(fillet->status.state == FeatureState::Error);
    MESSAGE(fillet->status.message);
    CHECK(fillet->status.message.find("строится радиус до") != std::string::npos);
}
TEST_SUITE_END();
