#include "../Fixtures.h"
#include "document/BzcFile.h"
#include "document/HoleFeature.h"
#include "kernel/Model.h"
#include "kernel/Topology.h"
#include "kernel/occt/ModelImpl.h"

#include <BRepCheck_Analyzer.hxx>
#include <nlohmann/json.hpp>

#include <doctest.h>

#include <algorithm>
#include <cmath>

// The fast set: every pull request runs it (bz_tests -ts=fast, STAB-0 step 4).
TEST_SUITE_BEGIN("fast");

using namespace bz;
using namespace bz::test;
using doc::FeatureState;
using doc::HoleType;

namespace {

constexpr double kBox = 120.0 * 80.0 * 30.0;

struct Plate {
    doc::Document         d;
    doc::ExtrudeFeature*  extrude = nullptr;
    Plate() {
        auto& sk = AddSketch(d);
        AddRect(d, sk, {-60, -40}, {60, 40});
        extrude = &AddExtrude(d, sk.id, "30");
    }
    /// A hole of `type` at the centre of the top face.
    doc::HoleFeature& AddHole(HoleType type, bool through, const std::string& diameter = "10") {
        auto h = std::make_unique<doc::HoleFeature>();
        h->id = d.Ids().Next();
        h->name = d.UniqueFeatureName("Отверстие");
        h->face = {{0, 0, 1}, {10, 5, 30}};
        h->centres = {{0, 0}};
        h->type = type;
        h->throughAll = through;
        h->diameter.expression = diameter;
        h->headDiameter.expression = "16";
        h->headDepth.expression = "5";
        h->sinkDiameter.expression = "16";
        auto* raw = h.get();
        d.Insert(std::move(h), d.FeatureCount());
        return *raw;
    }
};

double Cut(const kernel::Model& m) { return kBox - m.Volume(); }

} // namespace

TEST_CASE("blind and through holes") {
    Plate p;
    auto& hole = p.AddHole(HoleType::Simple, false);
    kernel::Model model;
    model.Rebuild(p.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(kPi * 25 * 10).epsilon(1e-4));

    hole.throughAll = true;
    p.d.MarkChanged(2);
    model.Rebuild(p.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(kPi * 25 * 30).epsilon(1e-4));
}

TEST_CASE("counterbore and countersink") {
    Plate p;
    auto& bore = p.AddHole(HoleType::Counterbore, true);
    kernel::Model model;
    model.Rebuild(p.d);
    REQUIRE(bore.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(kPi * (64 * 5 + 25 * 25)).epsilon(1e-4));

    bore.type = HoleType::Countersink;
    p.d.MarkChanged(2);
    model.Rebuild(p.d);
    REQUIRE(bore.status.state == FeatureState::Ok);
    // 90° cone from R8 to R5 is 3 mm deep: frustum + the cylinder below it.
    CHECK(Cut(model) == doctest::Approx(kPi * (1.0 * (64 + 40 + 25) + 27 * 25)).epsilon(1e-4));
}

TEST_CASE("the hole follows its face when the part gets thicker") {
    Plate p;
    auto& hole = p.AddHole(HoleType::Simple, false);
    kernel::Model model;
    model.Rebuild(p.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(hole.targetBody==p.extrude->id);   // unique original face is bound on the first valid build
    p.extrude->distance.expression = "40";
    p.d.MarkChanged(1);
    model.Rebuild(p.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(120.0 * 80.0 * 40.0 - model.Volume() == doctest::Approx(kPi * 25 * 10).epsilon(1e-4));
    const auto box = model.BoundingBox();
    REQUIRE(box);
    CHECK(box->max.z == doctest::Approx(40.0).epsilon(1e-3));
    // A previous reader could save a stale plane after stock grew. The
    // original location remains within the uniquely identified single stock
    // and projects to its trimmed top. Preserve the actual legacy geometry.
    Plate legacy;
    auto& unbound=legacy.AddHole(HoleType::Simple,false);
    legacy.extrude->distance.expression="40";legacy.d.MarkChanged(1);
    kernel::Model before;before.Rebuild(legacy.d);
    REQUIRE(unbound.status.state==FeatureState::Ok);
    CHECK(unbound.targetBody==legacy.extrude->id);
    CHECK(unbound.face.point.z==doctest::Approx(40));
    CHECK(before.Volume()==doctest::Approx(model.Volume()));
}

TEST_CASE("legacy hole binding refuses stale exterior or an alternative stock lineage") {
    // Exterior plane along the same axis is not evidence of ownership.
    Plate outside;
    auto& exterior=outside.AddHole(HoleType::Simple,false);
    exterior.face.point.z=50;
    kernel::Model m;m.Rebuild(outside.d);
    CHECK(exterior.status.state==FeatureState::Error);
    CHECK_FALSE(exterior.targetBody);
    CHECK(exterior.face.point.z==doctest::Approx(50));
    CHECK(m.Volume()==doctest::Approx(kBox));
    // The old hole point is inside the current stock, but a suppressed
    // second possible stock creator means history cannot identify its owner.
    Plate ambiguous;
    auto& profile=AddSketch(ambiguous.d);AddRect(ambiguous.d,profile,{-20,-20},{20,20});
    auto& other=AddExtrude(ambiguous.d,profile.id,"40");other.suppressed=true;
    auto& old=ambiguous.AddHole(HoleType::Simple,false);old.face.point.z=20;
    kernel::Model n;n.Rebuild(ambiguous.d);
    CHECK(old.status.state==FeatureState::Error);
    CHECK_FALSE(old.targetBody);
    CHECK(old.face.point.z==doctest::Approx(20));
    CHECK(n.Volume()==doctest::Approx(kBox));

}

TEST_CASE("bad hole sizes are errors") {
    Plate p;
    auto& hole = p.AddHole(HoleType::Counterbore, false, "20");   // head 16 is narrower than the hole
    kernel::Model model;
    model.Rebuild(p.d);
    CHECK(hole.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(kBox));
}

TEST_CASE("hole survives a json round trip") {
    Plate p;
    p.AddHole(HoleType::Countersink, true).centres.push_back({20, -10});
    const std::string json = doc::DocumentToJson(p.d);
    Expected<doc::Document> loaded = doc::DocumentFromJson(json);
    REQUIRE(loaded.HasValue());
    CHECK(doc::DocumentToJson(*loaded) == json);
}

TEST_CASE("a hole on a side face goes into the body") {
    Plate p;
    auto& hole = p.AddHole(HoleType::Simple, false);
    hole.face = {{1, 0, 0}, {60, -6.75, 10.8}};   // as picked in the viewport
    hole.centres = {{15, 10}};   // model y = 15, z = 10
    kernel::Model model;
    model.Rebuild(p.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(kPi * 25 * 10).epsilon(1e-4));
}

namespace {

/// A plate with a round boss on it: Ø10 at (20, 10), from z = 10 up to 30.
struct Boss {
    doc::Document       d;
    doc::SketchFeature* bossSketch = nullptr;
    doc::ExtrudeFeature* bossExtrude = nullptr;
    Boss() {
        auto& plate = AddSketch(d);
        AddRect(d, plate, {-60, -40}, {60, 40});
        AddExtrude(d, plate.id, "10");
        bossSketch = &AddSketch(d);
        AddCircle(d, *bossSketch, {20, 10}, 5);
        bossExtrude = &AddExtrude(d, bossSketch->id, "30", doc::BooleanOp::Join);
    }
    /// A Ø4 hole into the boss top, its centre typed off the axis on purpose.
    doc::HoleFeature& AddHole() {
        auto h = std::make_unique<doc::HoleFeature>();
        h->id = d.Ids().Next();
        h->name = d.UniqueFeatureName("Отверстие");
        h->face = {{0, 0, 1}, {20, 10, 30}};
        h->centres = {{0, 0}};
        h->diameter.expression = "4";
        h->depth.expression = "8";
        auto* raw = h.get();
        d.Insert(std::move(h), d.FeatureCount());
        return *raw;
    }
    void MoveBoss(Vec2 to) {
        for (auto& p : bossSketch->sketch.points)
            if (!p.isOrigin) p.pos = to;
        d.MarkChanged(static_cast<std::size_t>(d.IndexOf(bossSketch->id)));
    }
};

/// The top rim of the boss as the user would click it.
doc::EdgeReference TopRim(Vec2 at) {
    doc::EdgeReference e;
    e.curve = doc::CurveKind::Circle;
    e.direction = {0, 0, 1};
    e.radius = 5;
    e.middle = {at.x - 5, at.y, 30};
    e.faces = {{{doc::SurfaceKind::Plane, {0, 0, 1}}, {doc::SurfaceKind::Cylinder, {0, 0, 1}}}};
    return e;
}

} // namespace

TEST_CASE("a hole coaxial with a round edge sits on its axis and follows it") {
    Boss b;
    auto& hole = b.AddHole();
    kernel::Model model;
    model.Rebuild(b.d);
    // The manual centre (0,0) on the z=30 plane is outside the boss.
    // It used to be a silent no-op, not a successful hole. Selecting the
    // real coaxial rim below repairs it and must still drill the boss.
    CHECK(hole.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(120.0 * 80.0 * 10.0 + kPi * 25.0 * 20.0).epsilon(1e-4));
    CHECK_FALSE(hole.targetBody);
    // The rim as the kernel describes it (as a click would give it).
    hole.concentric = {doc::HoleAxis{0, TopRim({20, 10}), std::nullopt}};
    b.d.MarkChanged(static_cast<std::size_t>(b.d.IndexOf(hole.id)));
    model.Rebuild(b.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(hole.centres[0].x == doctest::Approx(20.0));
    CHECK(hole.centres[0].y == doctest::Approx(10.0));

    b.MoveBoss({-15, 5});
    model.Rebuild(b.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(hole.centres[0].x == doctest::Approx(-15.0));
    CHECK(hole.centres[0].y == doctest::Approx(5.0));
    // Drilled where the boss is: the volume lost is the Ø4×8 hole.
    const double boss = 120.0 * 80.0 * 10.0 + kPi * 25.0 * 20.0;
    CHECK(model.Volume() == doctest::Approx(boss - kPi * 4.0 * 8.0).epsilon(1e-4));

    b.bossExtrude->distance.expression = "40";
    b.d.MarkChanged(static_cast<std::size_t>(b.d.IndexOf(b.bossExtrude->id)));
    model.Rebuild(b.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(hole.face.point.z == doctest::Approx(40.0));
    REQUIRE(hole.concentric[0].edge);
    CHECK(hole.concentric[0].edge->middle.z == doctest::Approx(40.0));
}

TEST_CASE("a hole coaxial with a cylindrical face follows it; a lost reference is an error") {
    Boss b;
    auto& hole = b.AddHole();
    hole.concentric = {doc::HoleAxis{0, std::nullopt, doc::CylinderTouch{{20, 10, 0}, {0, 0, 1}, 5, {}}}};
    kernel::Model model;
    model.Rebuild(b.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(hole.centres[0].x == doctest::Approx(20.0));
    CHECK(hole.centres[0].y == doctest::Approx(10.0));

    // A cylinder is found again near where it was (as for a work axis), so
    // a small move; a round edge is found by its shape (the test above).
    b.MoveBoss({22, 12});
    model.Rebuild(b.d);
    INFO(hole.status.message);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(hole.centres[0].x == doctest::Approx(22.0));
    CHECK(hole.centres[0].y == doctest::Approx(12.0));

    hole.concentric[0].cylinder = doc::CylinderTouch{{0, 0, 0}, {1, 0, 0}, 50, {}};   // nothing like it on the part
    b.d.MarkChanged(static_cast<std::size_t>(b.d.IndexOf(hole.id)));
    model.Rebuild(b.d);
    CHECK(hole.status.state == FeatureState::Error);
}

TEST_CASE("coaxial centres: saved, read back, and dropped with their centre") {
    Boss b;
    auto& hole = b.AddHole();
    hole.centres = {{1, 1}, {2, 2}, {3, 3}};
    hole.concentric = {doc::HoleAxis{1, TopRim({20, 10}), std::nullopt},
                       doc::HoleAxis{2, std::nullopt, doc::CylinderTouch{{20, 10, 0}, {0, 0, 1}, 5, {}}}};
    const std::string json = doc::DocumentToJson(b.d);
    Expected<doc::Document> loaded = doc::DocumentFromJson(json);
    REQUIRE(loaded.HasValue());
    const auto* back = loaded->FindAs<doc::HoleFeature>(hole.id);
    REQUIRE(back);
    REQUIRE(back->concentric.size() == 2);
    CHECK(back->concentric[0].edge == hole.concentric[0].edge);
    CHECK(back->concentric[1].cylinder->radius == doctest::Approx(5.0));

    hole.RemoveCentre(0);   // the axes now hold centres 0 and 1
    REQUIRE(hole.concentric.size() == 2);
    CHECK(hole.concentric[0].centre == 0);
    CHECK(hole.concentric[1].centre == 1);
    hole.RemoveCentre(0);   // with its axis
    REQUIRE(hole.concentric.size() == 1);
    CHECK(hole.concentric[0].centre == 0);
    CHECK(hole.AxisOf(0) == &hole.concentric[0]);
}

TEST_CASE("a blind hole shallower than its counterbore or countersink is refused (#26)") {
    Plate p;
    auto& hole = p.AddHole(HoleType::Countersink, false);   // sink 16 on 10: cone 3 deep
    hole.depth.expression = "2";
    kernel::Model model;
    model.Rebuild(p.d);
    CHECK(hole.status.state == FeatureState::Error);
    hole.depth.expression = "4";
    p.d.MarkChanged(2);
    model.Rebuild(p.d);
    CHECK(hole.status.state == FeatureState::Ok);
    hole.type = HoleType::Counterbore;   // head 5 deep
    p.d.MarkChanged(2);
    model.Rebuild(p.d);
    CHECK(hole.status.state == FeatureState::Error);
    hole.throughAll = true;
    p.d.MarkChanged(2);
    model.Rebuild(p.d);
    CHECK(hole.status.state == FeatureState::Ok);
}

TEST_CASE("a decimal countersink must leave cylindrical depth before the blind bottom (#26)") {
    Plate p;
    auto& hole = p.AddHole(HoleType::Countersink, false);
    hole.sinkDiameter.expression = "16.2";
    kernel::Model model;
    const auto rebuild = [&](const char* depth) {
        hole.depth.expression = depth;
        p.d.MarkChanged(2);
        model.Rebuild(p.d);
        REQUIRE(model.GetImpl().bodies.size() == 1);
        CHECK(BRepCheck_Analyzer(model.GetImpl().bodies.front().shape).IsValid());
    };

    // The 90 degree countersink from radius 8.1 to 5 ends exactly 3.1 mm below the top.
    for (const char* depth : {"3.09", "3.1"}) {
        rebuild(depth);
        CAPTURE(hole.depth.expression);
        CHECK(hole.status.state == FeatureState::Error);
        CHECK(hole.status.message.find("Зенковка") != std::string::npos);
        CHECK(model.Volume() == doctest::Approx(kBox).epsilon(1e-10));
        CHECK(kernel::DescribeTopology(model).faces.size() == 6);
    }

    constexpr double coneVolumeInPi = 3.1 / 3 * (65.61 + 40.5 + 25);
    rebuild("3.1001");   // a real 0.0001 mm land is not roundoff
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(kPi * (coneVolumeInPi + 0.0025)).epsilon(1e-7));

    rebuild("3.2");
    REQUIRE(hole.status.state == FeatureState::Ok);
    // Frustum plus a 0.1 mm long cylinder.
    CHECK(Cut(model) == doctest::Approx(kPi * (coneVolumeInPi + 2.5)).epsilon(1e-7));
    const auto t = kernel::DescribeTopology(model);
    const auto cone = std::ranges::find(t.faces, doc::SurfaceKind::Cone, &kernel::FaceInfo::kind);
    REQUIRE(cone != t.faces.end());
    CHECK(cone->boxMax.z == doctest::Approx(30).epsilon(1e-7));
    CHECK(cone->boxMin.z == doctest::Approx(26.9).epsilon(1e-7));
    CHECK(cone->boxMax.x - cone->boxMin.x == doctest::Approx(16.2).epsilon(1e-7));
    const auto wall = std::ranges::find(t.faces, doc::SurfaceKind::Cylinder, &kernel::FaceInfo::kind);
    REQUIRE(wall != t.faces.end());
    REQUIRE(wall->axis);
    CHECK(wall->axis->radius == doctest::Approx(5).epsilon(1e-8));
    CHECK(wall->boxMax.z == doctest::Approx(26.9).epsilon(1e-7));
    CHECK(wall->boxMin.z == doctest::Approx(26.8).epsilon(1e-7));
    const auto bottom = std::ranges::find_if(t.faces, [](const auto& face) {
        return face.kind == doc::SurfaceKind::Plane && face.normal.z > 0.999 && std::abs(face.point.z - 26.8) < 1e-6;
    });
    REQUIRE(bottom != t.faces.end());
    CHECK(bottom->area == doctest::Approx(25 * kPi).epsilon(1e-8));

    rebuild("3.1");
    CHECK(hole.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(kBox).epsilon(1e-10));

    hole.throughAll = true;   // the blind depth no longer constrains the hole
    rebuild("3.1");
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(kPi * (coneVolumeInPi + 26.9 * 25)).epsilon(1e-7));
}

TEST_CASE("holes from a sketch: at its circles' centres, following the sketch") {
    Plate p;
    // A sketch on the plate's top face plane (z = 30) with two circles and a construction one.
    auto& sk = AddSketch(p.d);
    sk.placement.frame.origin = {0, 0, 30};
    AddCircle(p.d, sk, {-30, 0}, 4);
    AddCircle(p.d, sk, {30, 10}, 4);
    sk.sketch.AddCircle(p.d.Ids(), sk.sketch.AddPoint(p.d.Ids(), {0, 20}), 3, true);
    auto h = std::make_unique<doc::HoleFeature>();
    h->id = p.d.Ids().Next();
    h->name = "Отверстие";
    h->sketch = sk.id;
    h->throughAll = true;
    h->diameter.expression = "10";
    auto& hole = *h;
    p.d.Insert(std::move(h), p.d.FeatureCount());
    CHECK(hole.Dependencies() == std::vector<ObjectId>{sk.id});

    kernel::Model model;
    model.Rebuild(p.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(hole.centres.size() == 2);   // the construction circle is not a hole
    CHECK(Cut(model) == doctest::Approx(2 * kPi * 25 * 30).epsilon(1e-4));

    // The same sketch on the bottom plane (z = 0, facing into the plate) drills from the bottom.
    sk.placement.frame.origin = {0, 0, 0};
    p.d.MarkChanged(static_cast<std::size_t>(p.d.IndexOf(sk.id)));
    model.Rebuild(p.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(hole.face.normal.z == doctest::Approx(-1));
    hole.throughAll = false;
    hole.depth.expression = "10";
    p.d.MarkChanged(static_cast<std::size_t>(p.d.IndexOf(hole.id)));
    model.Rebuild(p.d);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(2 * kPi * 25 * 10).epsilon(1e-4));

    // Saved and read back.
    nlohmann::json j;
    hole.SaveFields(j);
    doc::HoleFeature back;
    REQUIRE(back.LoadFields(j));
    CHECK(back.sketch == sk.id);
    CHECK(back.targetBody == p.extrude->id);
    CHECK(back.Dependencies() == std::vector<ObjectId>{sk.id, p.extrude->id});
}

TEST_CASE("a manual hole group cannot silently drop a drill outside the stock (#27)") {
    Plate p;
    auto& hole = p.AddHole(HoleType::Simple, false);
    hole.depth.expression = "10";
    kernel::Model model;
    const auto drill = [&](double x) {
        hole.centres = {{0, 0}, {x, 0}};
        p.d.MarkChanged(2);
        model.Rebuild(p.d);
        INFO(hole.status.message);
        // A manual hole has no sketch dependency, but once successfully
        // bound its material owner must be reported even after a later error.
        CHECK(hole.Dependencies() == (hole.targetBody ? std::vector<ObjectId>{p.extrude->id} : std::vector<ObjectId>{}));
        REQUIRE(hole.centres.size() == 2);
        REQUIRE(model.GetImpl().bodies.size() == 1);
        CHECK(BRepCheck_Analyzer(model.GetImpl().bodies.front().shape).IsValid());
    };

    // The plate ends at x = 60. An R5 drill at x = 70 cannot reach it.
    drill(70);
    CHECK(hole.status.state == FeatureState::Error);
    CHECK(hole.status.message == "Под отверстием нет материала");
    CHECK(model.Volume() == doctest::Approx(kBox).epsilon(1e-10));
    CHECK(kernel::DescribeTopology(model).faces.size() == 6);

    // Its axis can be outside while the cutter still takes a circular segment.
    drill(63);
    REQUIRE(hole.status.state == FeatureState::Ok);
    const double segment = 25 * std::acos(3.0 / 5) - 3 * 4;
    CHECK(Cut(model) == doctest::Approx(10 * (25 * kPi + segment)).epsilon(1e-7));

    drill(30);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(2 * 250 * kPi).epsilon(1e-8));
    const auto result = kernel::DescribeTopology(model);
    CHECK(std::ranges::count(result.faces, doc::SurfaceKind::Cylinder, &kernel::FaceInfo::kind) == 2);
    for (double x : {0.0, 30.0}) {
        const auto wall = std::ranges::find_if(result.faces, [=](const auto& f) {
            return f.kind == doc::SurfaceKind::Cylinder && f.axis && std::abs(f.axis->axisPoint.x - x) < 1e-7;
        });
        REQUIRE(wall != result.faces.end());
        CHECK(std::abs(wall->axis->axisPoint.y) < 1e-7);
        CHECK(wall->axis->radius == doctest::Approx(5));
        CHECK(wall->boxMin.z == doctest::Approx(20).epsilon(1e-7));
        CHECK(wall->boxMax.z == doctest::Approx(30).epsilon(1e-7));
    }
    drill(70);
    CHECK(hole.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(kBox).epsilon(1e-10));

    hole.throughAll = true;
    drill(30);
    REQUIRE(hole.status.state == FeatureState::Ok);
    CHECK(Cut(model) == doctest::Approx(2 * 750 * kPi).epsilon(1e-8));
    drill(70);
    CHECK(hole.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(kBox).epsilon(1e-10));

    // Only the R8 counterbore reaches the plate, the R5 shank misses it.
    hole.throughAll = false;
    hole.type = HoleType::Counterbore;
    drill(66);
    REQUIRE(hole.status.state == FeatureState::Ok);
    const double headSegment = 64 * std::acos(6.0 / 8) - 6 * std::sqrt(28.0);
    CHECK(Cut(model) == doctest::Approx(5 * (89 * kPi + headSegment)).epsilon(1e-7));
}

TEST_SUITE_END();
