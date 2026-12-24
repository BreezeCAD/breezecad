#include "../Fixtures.h"
#include "core/PathText.h"
#include "document/BzcFile.h"
#include "document/EdgeFeature.h"
#include "kernel/Model.h"
#include "kernel/Topology.h"
#include "kernel/occt/FaceMatch.h"
#include "kernel/occt/EdgeMatch.h"
#include "kernel/occt/ModelImpl.h"

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <doctest.h>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>

#include <algorithm>
#include <initializer_list>
#include <string>

// The fast set: every pull request runs it (bz_tests -ts=fast, STAB-0 step 4).
TEST_SUITE_BEGIN("fast");

using namespace bz;
using namespace bz::test;

TEST_CASE("topology lists faces and edges with what they are and where") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddRect(d, sk, {0, 0}, {20, 10});
    AddCircle(d, sk, {10, 5}, 2);   // a hole through
    AddExtrude(d, sk.id, "5");
    kernel::Model model;
    model.Rebuild(d);
    const kernel::Topology t = kernel::DescribeTopology(model);

    // 6 sides + the bore.
    REQUIRE(t.faces.size() == 7);
    const auto planes = std::count_if(t.faces.begin(), t.faces.end(), [](const auto& f) { return f.kind == doc::SurfaceKind::Plane; });
    CHECK(planes == 6);
    const auto bore = std::find_if(t.faces.begin(), t.faces.end(), [](const auto& f) { return f.kind == doc::SurfaceKind::Cylinder; });
    REQUIRE(bore != t.faces.end());
    CHECK(bore->hole);
    REQUIRE(bore->axis);
    CHECK(bore->axis->radius == doctest::Approx(2));
    CHECK(bore->axis->axisDir.Cross({0, 0, 1}).Length() < 1e-9);

    // The top face: normal +Z, area of the plate less the hole, and its reference finds it again.
    const auto top = std::find_if(t.faces.begin(), t.faces.end(), [](const auto& f) {
        return f.kind == doc::SurfaceKind::Plane && f.normal.z > 0.99 && f.point.z > 4.9;
    });
    REQUIRE(top != t.faces.end());
    CHECK(top->area == doctest::Approx(200 - kPi * 4).epsilon(1e-6));
    const auto again = kernel::occt::ResolveFace(model.GetImpl().bodies.front().shape, top->ref);
    CHECK(again.has_value());
    CHECK(top->edges.size() == 5);   // four sides and the hole's rim

    // Edges: 12 of the box, 2 rims and the bore's seam; each line with its length.
    const auto lines = std::count_if(t.edges.begin(), t.edges.end(), [](const auto& e) { return e.kind == doc::CurveKind::Line; });
    const auto circles = std::count_if(t.edges.begin(), t.edges.end(), [](const auto& e) { return e.kind == doc::CurveKind::Circle; });
    CHECK(circles == 2);
    CHECK(lines >= 12);
    const auto rim = std::find_if(t.edges.begin(), t.edges.end(), [](const auto& e) { return e.kind == doc::CurveKind::Circle; });
    CHECK(rim->radius == doctest::Approx(2));
    REQUIRE(rim->centre);
    CHECK(rim->centre->x == doctest::Approx(10));
    CHECK(rim->faces.size() == 2);
    const auto longEdges = std::count_if(t.edges.begin(), t.edges.end(), [](const auto& e) {
        return e.kind == doc::CurveKind::Line && std::abs(e.length - 20) < 1e-6;
    });
    CHECK(longEdges == 4);

    // Distance between the bottom and the top face.
    const auto bottom = std::find_if(t.faces.begin(), t.faces.end(), [](const auto& f) { return f.kind == doc::SurfaceKind::Plane && f.normal.z < -0.99; });
    REQUIRE(bottom != t.faces.end());
    const auto m = kernel::MeasureBetween(model, true, top->index, true, bottom->index);
    REQUIRE(m);
    CHECK(m->distance == doctest::Approx(5));
    CHECK_FALSE(kernel::MeasureBetween(model, true, 99, true, 0));
}

namespace {

const Frame kXyPlane;

TopoDS_Edge HorizontalEdge(double y, double z) {
    return BRepBuilderAPI_MakeEdge(gp_Pnt(-10, y, z), gp_Pnt(10, y, z)).Edge();
}

TopoDS_Compound EdgeCompound(std::initializer_list<TopoDS_Edge> edges) {
    BRep_Builder builder;
    TopoDS_Compound compound;
    builder.MakeCompound(compound);
    for (const auto& edge : edges) builder.Add(compound, edge);
    return compound;
}

} // namespace

TEST_CASE("edge matching without a context plane reports a tie across planes") {
    const TopoDS_Edge below = HorizontalEdge(0, -1);
    const TopoDS_Edge above = HorizontalEdge(0, 1);
    const TopoDS_Compound body = EdgeCompound({below, above});
    doc::EdgeReference ref = kernel::occt::DescribeEdge(below, body);
    ref.middle.z = 0;

    std::vector<bool> ambiguous;
    const auto found = kernel::occt::ResolveEdges({ref}, body, &ambiguous);
    REQUIRE(found.size() == 1);
    CHECK_FALSE(found.front());
    REQUIRE(ambiguous.size() == 1);
    CHECK(ambiguous.front());
}

TEST_CASE("sketch projection prefers a unique identical edge signature") {
    const TopoDS_Edge picked = HorizontalEdge(0, 0);
    const TopoDS_Edge nearby = HorizontalEdge(1, 0);
    const TopoDS_Edge distant = HorizontalEdge(100, 0);
    const TopoDS_Compound body = EdgeCompound({picked, nearby, distant});
    const doc::EdgeReference ref = kernel::occt::DescribeEdge(picked, body);

    std::vector<bool> ambiguous;
    const auto found = kernel::occt::ResolveEdges({ref}, body, &ambiguous, nullptr, true);
    REQUIRE(found.front());
    CHECK(found.front()->IsSame(picked));
    CHECK_FALSE(ambiguous.front());

    const auto moved = kernel::occt::ResolveEdges({ref}, EdgeCompound({HorizontalEdge(-1, 0), nearby, distant}),
                                                  &ambiguous, nullptr, true);
    CHECK_FALSE(moved.front());
    CHECK(ambiguous.front());

    const auto identical = kernel::occt::ResolveEdges({ref}, EdgeCompound({picked, HorizontalEdge(0, 0), distant}),
                                                      &ambiguous, nullptr, true);
    CHECK_FALSE(identical.front());
    CHECK(ambiguous.front());
}

TEST_CASE("edge matching uses the context plane even when the other edge is closer") {
    const TopoDS_Edge onPlane = HorizontalEdge(0, 0);
    const TopoDS_Edge offPlane = HorizontalEdge(0, 2);
    const TopoDS_Compound body = EdgeCompound({onPlane, offPlane});
    const doc::EdgeReference ref = kernel::occt::DescribeEdge(offPlane, body);

    const auto withoutPlane = kernel::occt::ResolveEdges({ref}, body);
    REQUIRE(withoutPlane.front());
    CHECK(withoutPlane.front()->IsSame(offPlane));

    std::vector<bool> ambiguous;
    const auto found = kernel::occt::ResolveEdges({ref}, body, &ambiguous, &kXyPlane);
    REQUIRE(found.front());
    CHECK(found.front()->IsSame(onPlane));
    REQUIRE(ambiguous.size() == 1);
    CHECK_FALSE(ambiguous.front());
}

TEST_CASE("a context plane does not resolve a tie between two coplanar edges") {
    const TopoDS_Edge left = HorizontalEdge(-1, 0);
    const TopoDS_Edge right = HorizontalEdge(1, 0);
    const TopoDS_Compound body = EdgeCompound({left, right});
    doc::EdgeReference ref = kernel::occt::DescribeEdge(left, body);
    ref.middle.y = 0;

    std::vector<bool> ambiguous;
    const auto found = kernel::occt::ResolveEdges({ref}, body, &ambiguous, &kXyPlane);
    REQUIRE(found.size() == 1);
    CHECK_FALSE(found.front());
    REQUIRE(ambiguous.size() == 1);
    CHECK(ambiguous.front());
}

TEST_CASE("an edge crossing the context plane at its midpoint is not coplanar") {
    const TopoDS_Edge original = HorizontalEdge(0, 0);
    const TopoDS_Compound originalBody = EdgeCompound({original});
    const doc::EdgeReference ref = kernel::occt::DescribeEdge(original, originalBody);
    const TopoDS_Edge tilted = BRepBuilderAPI_MakeEdge(gp_Pnt(-10, 0, -0.1), gp_Pnt(10, 0, 0.1)).Edge();
    const TopoDS_Compound body = EdgeCompound({tilted});

    const auto withoutPlane = kernel::occt::ResolveEdges({ref}, body);
    REQUIRE(withoutPlane.front());
    CHECK(withoutPlane.front()->IsSame(tilted));

    std::vector<bool> ambiguous;
    const auto found = kernel::occt::ResolveEdges({ref}, body, &ambiguous, &kXyPlane);
    REQUIRE(found.size() == 1);
    CHECK_FALSE(found.front());
    REQUIRE(ambiguous.size() == 1);
    CHECK_FALSE(ambiguous.front());
}

TEST_CASE("circle matching follows only the context plane and preserves a lost reference") {
    const TopoDS_Edge onPlane = BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(gp_Pnt(3, 4, 0), gp_Dir(0, 0, 1)), 5)).Edge();
    const TopoDS_Edge offPlane = BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(gp_Pnt(3, 4, 2), gp_Dir(0, 0, 1)), 5)).Edge();
    const TopoDS_Compound body = EdgeCompound({onPlane, offPlane});
    doc::EdgeReference ref = kernel::occt::DescribeEdge(offPlane, body);

    const auto found = kernel::occt::ResolveCircle(ref, body, &kXyPlane);
    REQUIRE(found);
    CHECK(found->first == Vec3{3, 4, 0});
    CHECK(ref == kernel::occt::DescribeEdge(onPlane, body));

    const doc::EdgeReference saved = ref;
    const TopoDS_Edge tilted =
        BRepBuilderAPI_MakeEdge(gp_Circ(gp_Ax2(gp_Pnt(3, 4, 0), gp_Dir(0.01, 0, 1), gp_Dir(0, 1, 0)), 5)).Edge();
    const TopoDS_Compound rebuilt = EdgeCompound({offPlane, tilted});
    CHECK_FALSE(kernel::occt::ResolveCircle(ref, rebuilt, &kXyPlane));
    CHECK(ref == saved);
}

TEST_CASE("a sketch whose face is gone says so instead of moving to another face") {
    doc::Document d;
    auto& base = AddSketch(d);
    AddRect(d, base, {0, 0}, {40, 40});
    AddExtrude(d, base.id, "10");
    auto& bossSketch = AddSketch(d);
    bossSketch.placement = {d.Features()[1]->id, {{0, 0, 10}, {1, 0, 0}, {0, 0, 1}}, true, {{0, 0, 1}, {20, 20, 10}}};
    AddRect(d, bossSketch, {0, 0}, {20, 20});
    auto& boss = AddExtrude(d, bossSketch.id, "10", doc::BooleanOp::Join);
    auto& pin = AddSketch(d);
    pin.placement = {boss.id, {{0, 0, 20}, {1, 0, 0}, {0, 0, 1}}, true, {{0, 0, 1}, {10, 10, 20}}};
    AddCircle(d, pin, {10, 10}, 3);
    AddExtrude(d, pin.id, "5", doc::BooleanOp::Join);
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(pin.status.state == doc::FeatureState::Ok);
    const auto bounds = model.BoundingBox();
    REQUIRE(bounds);
    CHECK(bounds->max.z == doctest::Approx(25.0).epsilon(1e-4));

    boss.suppressed = true;
    d.MarkChanged(3);
    model.Rebuild(d);
    CHECK(pin.status.state == doc::FeatureState::Warning);
    CHECK(pin.placement.frame.origin.z == doctest::Approx(20.0));
}

TEST_CASE("the filter cube chamfers all four pads despite nearby parallel edges") {
    const auto file = PathFromUtf8(BZ_SOURCE_DIR) / "tests" / "data" / "regression" / PathFromUtf8("Кубик монолит - угол 3.bzc");
    auto d = doc::LoadBzc(file);
    REQUIRE(d.HasValue());
    auto* chamfer = d->FindAs<doc::ChamferFeature>(ObjectId{231});
    REQUIRE(chamfer);
    REQUIRE(chamfer->edges.size() == 16);
    const auto index = static_cast<std::size_t>(d->IndexOf(chamfer->id));
    const auto stop = kernel::Model::Stopped::ShowAtStop;
    kernel::Model model;
    model.RebuildUpTo(*d, index - 1, stop);
    const double before = model.Volume();
    const auto original = chamfer->edges;
    const auto checkOriginalEdges = [&] {
        const auto source = kernel::DescribeTopology(model);
        for (const auto& ref : original)
            CHECK(std::ranges::count(source.edges, ref, &kernel::EdgeInfo::ref) == 1);
    };
    checkOriginalEdges();

    const auto checkPads = [&] {
        model.RebuildUpTo(*d, index, stop);
        INFO(chamfer->status.message);
        REQUIRE(chamfer->status.state == doc::FeatureState::Ok);
        REQUIRE(model.GetImpl().bodies.size() == 1);
        CHECK(BRepCheck_Analyzer(model.GetImpl().bodies.front().shape).IsValid());

        // Each 3.3 x 2 pad loses the integral of 3.3*2 - (3.3-2t)*(2-2t) for 0 <= t <= 0.49.
        constexpr double cut = 0.49;
        CHECK(before - model.Volume() == doctest::Approx(4 * cut * cut * (5.3 - 4 * cut / 3)).epsilon(1e-6));
        const auto result = kernel::DescribeTopology(model);
        for (double x : {-0.5, 30.25})
            for (double z : {11.61, 19.31}) {
                const auto pad = std::ranges::find_if(result.faces, [&](const auto& face) {
                    const Vec3 centre = (face.boxMin + face.boxMax) * 0.5;
                    return face.kind == doc::SurfaceKind::Plane && (centre - Vec3{x, 12.45, z}).Length() < 1e-6;
                });
                REQUIRE(pad != result.faces.end());
                CHECK(pad->area == doctest::Approx(2.32 * 1.02).epsilon(1e-7));
                CHECK(pad->boxMax.y - pad->boxMin.y == doctest::Approx(2.32).epsilon(1e-6));
                CHECK(pad->boxMax.z - pad->boxMin.z == doctest::Approx(1.02).epsilon(1e-6));
            }
    };
    checkPads();

    // Halfway between the two matching left pads there is no unique edge.
    chamfer->edges.front().middle.z = 14.46;
    d->MarkChanged(index);
    model.RebuildUpTo(*d, index, stop);
    CHECK(chamfer->status.state == doc::FeatureState::Error);
    CHECK(chamfer->status.message.find("однозначно") != std::string::npos);
    REQUIRE(model.GetImpl().bodies.size() == 1);
    CHECK(BRepCheck_Analyzer(model.GetImpl().bodies.front().shape).IsValid());
    CHECK(model.Volume() == doctest::Approx(before).epsilon(1e-9));
    checkOriginalEdges();
    chamfer->edges = original;
    d->MarkChanged(index);
    checkPads();
}

TEST_CASE("a repeated edge on a second body cannot take over a chamfer from the original body") {
    doc::Document d;
    auto& first = AddSketch(d);
    AddRect(d, first, {0, 0}, {100, 4});
    const auto a = AddExtrude(d, first.id, "10").id;
    auto& second = AddSketch(d);
    AddRect(d, second, {20, 0}, {80, 3});
    AddRect(d, second, {20, 5}, {80, 8});
    const auto b = AddExtrude(d, second.id, "10").id;
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(model.Bodies().size() == 2);
    const auto source = kernel::DescribeTopology(model);
    const auto selected = std::ranges::find_if(source.edges, [&](const auto& e) {
        return e.body == a && (e.middle - Vec3{50, 0, 10}).Length() < 1e-8;
    });
    REQUIRE(selected != source.edges.end());
    REQUIRE(selected->length == doctest::Approx(100));

    // Length and body ID are not part of the stored signature. The second body
    // has an identical signature with a nearby competitor, the first has none.
    const auto sameOnB = [&](const auto& e) { return e.body == b && e.ref == selected->ref; };
    REQUIRE(std::ranges::count_if(source.edges, sameOnB) == 1);
    auto f = std::make_unique<doc::ChamferFeature>();
    f->id = d.Ids().Next();
    f->name = d.UniqueFeatureName("Фаска");
    f->edges = {selected->ref};
    f->distance.expression = "1";
    auto& chamfer = *f;
    d.Insert(std::move(f), d.FeatureCount());
    model.Rebuild(d);
    REQUIRE(chamfer.status.state == doc::FeatureState::Ok);
    REQUIRE(model.Bodies().size() == 2);
    for (const auto& body : model.GetImpl().bodies)
        CHECK(BRepCheck_Analyzer(body.shape).IsValid());
    CHECK(model.Volume() == doctest::Approx(4000 + 3600 - 100 * 0.5).epsilon(1e-9));
    const auto result = kernel::DescribeTopology(model);
    CHECK(std::ranges::count_if(result.edges, sameOnB) == 1);
    CHECK(std::ranges::none_of(result.edges, [&](const auto& e) { return e.body == a && e.ref == selected->ref; }));
}

TEST_SUITE_END();
