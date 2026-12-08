// Broken projections: a projected edge lost after a change above the sketch,
// or a projection the sketch's constraints no longer agree with — drawn red,
// a warning on the sketch — and "Восстановить эскиз как до изменения", which
// brings the sketch back and unlinks its projections from the model.
#include "../Fixtures.h"
#include "document/BzcFile.h"
#include "kernel/Model.h"
#include "kernel/occt/EdgeMatch.h"
#include "kernel/occt/ModelImpl.h"
#include "kernel/occt/SketchSource.h"

#include <BRepAdaptor_Curve.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <doctest.h>

#include <cstdlib>

// The fast set: every pull request runs it (bz_tests -ts=fast, STAB-0 step 4).
TEST_SUITE_BEGIN("fast");

using namespace bz;
using namespace bz::test;
using doc::FeatureState;
using doctest::Approx;

namespace {

doc::EdgeReference RimAt(const kernel::Model& model, double z) {
    const TopoDS_Shape& body = model.GetImpl().bodies.back().shape;
    TopTools_IndexedMapOfShape edges;
    TopExp::MapShapes(body, TopAbs_EDGE, edges);
    for (int i = 1; i <= edges.Extent(); ++i) {
        const BRepAdaptor_Curve c(TopoDS::Edge(edges(i)));
        if (c.GetType() == GeomAbs_Circle && std::abs(c.Value((c.FirstParameter() + c.LastParameter()) / 2).Z() - z) < 1e-6)
            return kernel::occt::DescribeEdge(TopoDS::Edge(edges(i)), body);
    }
    FAIL("no rim");
    return {};
}

/// A cylinder r 10, h 20, and a second sketch with its top rim projected and
/// a line from the rim outwards (its start held on the projected circle).
struct Cylinder {
    doc::Document d;
    kernel::Model model;
    doc::SketchFeature* base = nullptr;
    doc::SketchFeature* sk = nullptr;
    ObjectId circle, centre, start, end;

    Cylinder() {
        base = &AddSketch(d);
        AddCircle(d, *base, {0, 0}, 10);
        AddExtrude(d, base->id, "20");
        model.Rebuild(d);
        sk = &AddSketch(d);
        const doc::EdgeReference rim = RimAt(model, 20);
        const auto pc = model.ProjectEdge(rim, sk->placement.frame, static_cast<std::size_t>(d.IndexOf(sk->id)));
        REQUIRE(pc);
        IdGenerator& ids = d.Ids();
        sketch::Sketch& s = sk->sketch;
        centre = s.AddPoint(ids, pc->centre);
        s.FindPoint(centre)->projected = true;
        circle = s.AddCircle(ids, centre, pc->radius);
        s.FindCircle(circle)->projected = true;
        sk->projections.push_back({rim, circle, {}});
        start = s.AddPoint(ids, {10, 0});
        end = s.AddPoint(ids, {30, 0});
        s.AddLine(ids, start, end);
        sketch::Constraint on;
        on.type = sketch::ConstraintType::PointOnCurve;
        on.refs = {start, circle, {}};
        s.AddConstraint(ids, on);
        d.MarkChanged(2);
        model.Rebuild(d);
        REQUIRE(sk->status.state == FeatureState::Ok);
        REQUIRE_FALSE(sk->HasBrokenProjections());
    }

    void Radius(double r) {
        base->sketch.circles.front().radius = r;
        d.MarkChanged(0);
        model.Rebuild(d);
    }
    /// The cylinder becomes a box: its rim is gone.
    void Square() {
        base->sketch.circles.clear();
        AddRect(d, *base, {-10, -10}, {10, 10});
        d.MarkChanged(0);
        model.Rebuild(d);
    }
};

} // namespace

TEST_CASE("сломанная проекция: ребро пропало выше по дереву — кривая сломана, эскиз помнит, каким был до этого") {
    Cylinder c;
    c.Radius(15);   // followed: all well
    CHECK_FALSE(c.sk->HasBrokenProjections());
    CHECK_FALSE(c.sk->beforeBreak);
    const Vec2 startAt = c.sk->sketch.PositionOf(c.start);
    CHECK(startAt.Length() == Approx(15.0).epsilon(1e-6));

    c.Square();
    CHECK(c.sk->lostProjections.count(c.circle) == 1);
    CHECK(c.sk->BrokenProjections().count(c.circle) == 1);
    CHECK(c.sk->status.state == FeatureState::Warning);
    REQUIRE(c.sk->beforeBreak);
    CHECK(c.sk->beforeBreak->RadiusOf(c.circle) == Approx(15.0));

    SUBCASE("восстановить как до изменения: проекции отвязаны, геометрия на месте и держится") {
        REQUIRE(c.sk->RestoreBeforeBreak(c.d.Ids()));
        CHECK(c.sk->projections.empty());
        CHECK_FALSE(c.sk->HasBrokenProjections());
        CHECK_FALSE(c.sk->beforeBreak);
        CHECK_FALSE(c.sk->sketch.FindCircle(c.circle)->projected);
        CHECK_FALSE(c.sk->sketch.FindPoint(c.centre)->projected);
        bool fixed = false;
        for (const sketch::Constraint& k : c.sk->sketch.constraints)
            fixed = fixed || (k.type == sketch::ConstraintType::Fix && k.refs[0] == c.centre);
        CHECK(fixed);
        c.d.MarkChanged(2);
        c.model.Rebuild(c.d);
        CHECK(c.sk->status.state == FeatureState::Ok);
        CHECK(c.sk->sketch.RadiusOf(c.circle) == Approx(15.0));
        CHECK((c.sk->sketch.PositionOf(c.start) - startAt).Length() < 1e-6);
        CHECK(c.sk->sketch.PositionOf(c.centre).Length() < 1e-9);
    }
    SUBCASE("ребро вернулось — проекция снова исправна, снимок забыт") {
        c.base->sketch = sketch::Sketch{};
        c.base->sketch.EnsureOrigin(c.d.Ids());
        AddCircle(c.d, *c.base, {0, 0}, 12);
        c.d.MarkChanged(0);
        c.model.Rebuild(c.d);
        // Found again: whole again, the snapshot forgotten.
        CHECK(c.sk->lostProjections.empty());
        CHECK_FALSE(c.sk->HasBrokenProjections());
        CHECK_FALSE(c.sk->beforeBreak);
        CHECK(c.sk->status.state == FeatureState::Ok);
        CHECK(c.sk->sketch.RadiusOf(c.circle) == Approx(12.0));
    }
}

TEST_CASE("сломанная проекция: размер на проекции не сходится после изменения выше по дереву") {
    Cylinder c;
    // The projected circle dimensioned as it is now: R 10.
    sketch::Constraint r;
    r.type = sketch::ConstraintType::Radius;
    r.refs = {c.circle, {}, {}};
    r.parameter = {"d90", "10", Quantity::Length, 10.0, {}};
    c.sk->sketch.AddConstraint(c.d.Ids(), r);
    c.d.MarkChanged(2);
    c.model.Rebuild(c.d);
    REQUIRE_FALSE(c.sk->HasBrokenProjections());

    // The cylinder grows: the projection follows, the dimension cannot.
    c.Radius(15);
    CHECK_FALSE(c.sk->analysis.failing.empty());
    CHECK(c.sk->lostProjections.empty());
    CHECK(c.sk->BrokenProjections().count(c.circle) == 1);
    CHECK(c.sk->status.state != FeatureState::Ok);
    REQUIRE(c.sk->beforeBreak);
    CHECK(c.sk->beforeBreak->RadiusOf(c.circle) == Approx(10.0));

    // Back as it was before (R 10), unlinked: the dimension holds again.
    REQUIRE(c.sk->RestoreBeforeBreak(c.d.Ids()));
    c.d.MarkChanged(2);
    c.model.Rebuild(c.d);
    CHECK(c.sk->status.state == FeatureState::Ok);
    CHECK(c.sk->sketch.RadiusOf(c.circle) == Approx(10.0));
    CHECK_FALSE(c.sk->HasBrokenProjections());
}

TEST_CASE("сломанная проекция: эскиз без проекций восстанавливать нечего") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddRect(d, sk, {0, 0}, {10, 10});
    CHECK_FALSE(sk.RestoreBeforeBreak(d.Ids()));
    CHECK(sk.sketch.lines.size() == 4);
}

TEST_CASE("привязка крышки: правка исходного эскиза и потеря именно выбранного выдавливания") {
    doc::Document d;
    auto& base = AddSketch(d);
    AddRect(d, base, {0, 0}, {40, 20});
    const auto sourceLine = base.sketch.lines.front();
    auto& selected = AddExtrude(d, base.id, "10");
    const ObjectId selectedId = selected.id;
    const ObjectId duplicateId = AddExtrude(d, base.id, "10").id;
    auto& result = AddSketch(d, doc::origin::kPlaneXZ);
    const ObjectId resultId = result.id;
    const std::size_t before = static_cast<std::size_t>(d.IndexOf(result.id));
    kernel::Model model;
    model.Rebuild(d);
    const auto& bodies = model.GetImpl().bodiesAfter[before - 1];
    REQUIRE(bodies.size() == 2);
    REQUIRE(bodies.front().id == selectedId);
    REQUIRE(bodies.front().extrusionCaps);
    REQUIRE(bodies.back().extrusionCaps);
    const auto getCap = [&](const kernel::Body& body, bool end) -> const kernel::occt::BoundCapEdge& {
        for (const auto& cap : *body.extrusionCaps)
            if (cap.source.curve == sourceLine.id && cap.end == end) return cap;
        REQUIRE(false);
        return body.extrusionCaps->front();
    };

    const auto addLink = [&](bool end) {
        const auto& cap = getCap(bodies.front(), end);
        doc::Projection link;
        link.edge = kernel::occt::DescribeEdge(cap.edge, bodies.front().shape);
        CHECK(link.edge == kernel::occt::DescribeEdge(getCap(bodies.back(), end).edge, bodies.back().shape));
        link.source = cap.source;
        link.extrusionCap = doc::Projection::ExtrusionCap{selectedId, end};
        const auto projected = model.ProjectEdge(link, result.placement.frame, before);
        REQUIRE(projected);
        auto& sk = result.sketch;
        const auto a = sk.AddPoint(d.Ids(), projected->start), b = sk.AddPoint(d.Ids(), projected->end);
        sk.FindPoint(a)->projected = sk.FindPoint(b)->projected = true;
        link.curve = sk.AddLine(d.Ids(), a, b);
        sk.FindLine(link.curve)->projected = true;
        result.projections.push_back(link);
        return link.curve;
    };
    const ObjectId start = addLink(false);
    const ObjectId end = addLink(true);
    d.MarkChanged(before);
    model.Rebuild(d);
    CHECK(result.lostProjections.empty());
    const auto checkLine = [](const doc::SketchFeature& sketch, ObjectId id, double width, double z) {
        const auto* line = sketch.sketch.FindLine(id);
        REQUIRE(line);
        const Vec2 a = sketch.sketch.PositionOf(line->start), b = sketch.sketch.PositionOf(line->end);
        CHECK(std::min(a.x, b.x) == Approx(0.0));
        CHECK(std::max(a.x, b.x) == Approx(width));
        CHECK(a.y == Approx(z));
        CHECK(b.y == Approx(z));
    };
    checkLine(result, start, 40, 0);
    checkLine(result, end, 40, 10);

    // Rebuild using a copied prefix, as the background editor does.
    {
        auto copied = d.Clone();
        copied.MarkChanged(before);
        auto fork = model.Fork(before);
        fork.Rebuild(copied);
        const auto* sk = copied.FindAs<doc::SketchFeature>(resultId);
        REQUIRE(sk);
        CHECK(sk->lostProjections.empty());
        checkLine(*sk, end, 40, 10);
    }

    // Only the selected body's cap moves in Z; the two bodies still share
    // the same edited source line. A lookup on the other body gives Z=10.
    for (auto& point : base.sketch.points)
        if (point.pos.x == 40) point.pos.x = 55;
    selected.distance.expression = "17";
    d.MarkChanged(0);
    model.Rebuild(d);
    CHECK(result.lostProjections.empty());
    checkLine(result, start, 55, 0);
    checkLine(result, end, 55, 17);

    // The indistinguishable geometry of the original selection is still
    // attainable on the decoy. Removing the owner never switches to it.
    REQUIRE(d.Take(selectedId));
    const auto file = std::filesystem::temp_directory_path() / "bz-prism-cap-owner.bzc";
    REQUIRE(doc::SaveBzc(d, file, "tests"));
    auto loaded = doc::LoadBzc(file);
    std::filesystem::remove(file);
    REQUIRE(loaded);
    CHECK_FALSE(loaded->Find(selectedId));
    REQUIRE(loaded->Find(duplicateId));
    kernel::Model reopened;
    reopened.Rebuild(*loaded);
    const auto* sk = loaded->FindAs<doc::SketchFeature>(resultId);
    REQUIRE(sk);
    REQUIRE(sk->projections[1].extrusionCap);
    CHECK(sk->projections[1].extrusionCap->extrusion == selectedId);
    CHECK(sk->lostProjections.count(start) == 1);
    CHECK(sk->lostProjections.count(end) == 1);
    checkLine(*sk, end, 55, 17);
    if (const char* path = std::getenv("BZ_CAP_SAMPLE_OUT")) REQUIRE(doc::SaveBzc(*loaded, path, "tests"));
}

TEST_CASE("привязка крышки: обрезанный отрезок не считается целой линией эскиза") {
    doc::Document d;
    auto& source = AddSketch(d);
    AddRect(d, source, {0, 0}, {40, 20});
    const auto full = source.sketch.lines.front().id;
    const auto a = source.sketch.AddPoint(d.Ids(), {20, -5});
    const auto b = source.sketch.AddPoint(d.Ids(), {20, 25});
    source.sketch.AddLine(d.Ids(), a, b);
    auto& ext = AddExtrude(d, source.id, "10");
    ext.profiles.automatic = false;
    ext.profiles.regions = {{5, 5}};
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(ext.status.state == FeatureState::Ok);
    CHECK(model.Volume() == Approx(4000.0));
    const auto& body = model.GetImpl().bodies.back();
    REQUIRE(body.extrusionCaps);
    for (const auto& cap : *body.extrusionCaps) CHECK(cap.source.curve != full);
}

TEST_SUITE_END();
