// 0.2.5: the cursor in a sketch snaps as in Inventor — middles of arcs,
// crossings of curves, a point on a curve that is also lined up with another
// point or level with the previous one, the tangent of the arc a line leaves,
// parallel / square to a line the cursor rested on.
#include "../Fixtures.h"
#include "app/sketch/SketchPick.h"
#include "document/BzcFile.h"
#include "sketch/Shapes.h"
#include "sketch/Solver.h"

#include <doctest.h>

#include <cmath>

using namespace bz;
using namespace bz::app;
using sketch::ConstraintType;

namespace {

/// Looking straight down at the sketch, 0.1 mm per pixel, (0,0) in the middle.
SketchView TopView() {
    SketchView v;
    v.vf.min = {0, 0};
    v.vf.max = {1000, 1000};
    ViewProjection& p = v.vf.projection;
    p.width = p.height = 1000;
    p.mmPerPixel = 0.1;
    p.matrix = {1.0 / 50, 0, 0, 0,  0, 1.0 / 50, 0, 0,  0, 0, -0.01, 0,  0, 0, 0, 1};
    return v;
}

ImVec2 At(const SketchView& v, Vec2 p) { return v.ToScreen(p); }

bool Near(Vec2 a, Vec2 b, double tol = 1e-6) { return (a - b).Length() < tol; }

SnapOptions NoGrid() {
    SnapOptions o;
    o.grid = false;
    return o;
}

} // namespace

TEST_CASE("привязка: середина дуги") {
    const SketchView v = TopView();
    sketch::Sketch sk;
    IdGenerator ids;
    const ObjectId c = sk.AddPoint(ids, {0, 0}), s = sk.AddPoint(ids, {10, 0}), e = sk.AddPoint(ids, {0, 10});
    const ObjectId arc = sk.AddArc(ids, c, s, e);
    const Vec2 mid{10 / std::sqrt(2.0), 10 / std::sqrt(2.0)};
    const Snap snap = SnapCursor(sk, v, At(v, mid + Vec2{0.3, -0.2}), NoGrid());
    CHECK(snap.kind == SnapKind::Midpoint);
    CHECK(snap.curve == arc);
    CHECK(Near(snap.pos, mid));
}

TEST_CASE("зависимость «середина» держит точку посередине дуги") {
    sketch::Sketch sk;
    IdGenerator ids;
    const ObjectId c = sk.AddPoint(ids, {0, 0}), s = sk.AddPoint(ids, {10, 0}), e = sk.AddPoint(ids, {0, 10});
    const ObjectId arc = sk.AddArc(ids, c, s, e);
    const ObjectId p = sk.AddPoint(ids, {6, 8});
    sketch::Constraint m;
    m.type = ConstraintType::Midpoint;
    m.refs = {p, arc, {}};
    sk.AddConstraint(ids, m);
    REQUIRE(sketch::Solve(sk).converged);
    const Vec2 at = sk.PositionOf(p), centre = sk.PositionOf(c);
    CHECK(std::abs((at - centre).Length() - (sk.PositionOf(s) - centre).Length()) < 1e-6);
    CHECK(std::abs((at - sk.PositionOf(s)).Length() - (at - sk.PositionOf(e)).Length()) < 1e-6);
}

TEST_CASE("привязка: пересечение двух кривых") {
    const SketchView v = TopView();
    sketch::Sketch sk;
    IdGenerator ids;
    const ObjectId l1 = sk.AddLine(ids, sk.AddPoint(ids, {-10, 1}), sk.AddPoint(ids, {10, 1}));
    const ObjectId l2 = sk.AddLine(ids, sk.AddPoint(ids, {3, -10}), sk.AddPoint(ids, {3, 10}));
    const Snap snap = SnapCursor(sk, v, At(v, {3.2, 1.3}), NoGrid());
    CHECK(snap.kind == SnapKind::Intersection);
    CHECK(((snap.curve == l1 && snap.curve2 == l2) || (snap.curve == l2 && snap.curve2 == l1)));
    CHECK(Near(snap.pos, {3, 1}));

    // A line crossing a circle.
    const ObjectId circle = sk.AddCircle(ids, sk.AddPoint(ids, {30, 0}), 5);
    const ObjectId l3 = sk.AddLine(ids, sk.AddPoint(ids, {20, 3}), sk.AddPoint(ids, {40, 3}));
    const Snap onCircle = SnapCursor(sk, v, At(v, {34.2, 3.1}), NoGrid());
    CHECK(onCircle.kind == SnapKind::Intersection);
    CHECK(((onCircle.curve == circle && onCircle.curve2 == l3) || (onCircle.curve == l3 && onCircle.curve2 == circle)));
    CHECK(Near(onCircle.pos, {34, 3}));
}

TEST_CASE("привязка: точка на кривой и вровень с другой точкой одновременно") {
    const SketchView v = TopView();
    sketch::Sketch sk;
    IdGenerator ids;
    const ObjectId line = sk.AddLine(ids, sk.AddPoint(ids, {-20, 0}), sk.AddPoint(ids, {20, 0}));
    sk.AddCircle(ids, sk.AddPoint(ids, {5, 10}), 2);
    const Snap snap = SnapCursor(sk, v, At(v, {5.3, 0.1}), NoGrid());
    CHECK(snap.kind == SnapKind::Curve);
    CHECK(snap.curve == line);
    REQUIRE(snap.alignedX.has_value());
    CHECK(Near(snap.pos, {5, 0}));
}

TEST_CASE("привязка: точка на окружности вровень с предыдущей точкой — горизонталь") {
    const SketchView v = TopView();
    sketch::Sketch sk;
    IdGenerator ids;
    const ObjectId circle = sk.AddCircle(ids, sk.AddPoint(ids, {0, 0}), 10);
    SnapOptions o = NoGrid();
    o.from = Vec2{-20, 6};
    const Snap snap = SnapCursor(sk, v, At(v, {8.0, 6.3}), o);
    CHECK(snap.kind == SnapKind::Curve);
    CHECK(snap.curve == circle);
    CHECK(snap.horizontal);
    CHECK(Near(snap.pos, {8, 6}));
}

TEST_CASE("привязка: отрезок из конца дуги по касательной") {
    const SketchView v = TopView();
    sketch::Sketch sk;
    IdGenerator ids;
    const double k = 10 / std::sqrt(2.0);
    const ObjectId e = sk.AddPoint(ids, {k, k});
    const ObjectId arc = sk.AddArc(ids, sk.AddPoint(ids, {0, 0}), sk.AddPoint(ids, {10, 0}), e);
    SnapOptions o = NoGrid();
    o.from = Vec2{k, k};
    o.fromPoint = e;
    const Snap snap = SnapCursor(sk, v, At(v, Vec2{k, k} + Vec2{-10, 10.3}), o);
    CHECK(snap.tangentTo == arc);
    const Vec2 d = (snap.pos - Vec2{k, k}).Normalized();
    CHECK(std::abs(d.Dot(Vec2{k, k}.Normalized())) < 1e-9);   // square to the radius
}

TEST_CASE("привязка: параллельно отрезку, на который наводили курсор, и вровень с точкой") {
    const SketchView v = TopView();
    sketch::Sketch sk;
    IdGenerator ids;
    const ObjectId ref = sk.AddLine(ids, sk.AddPoint(ids, {0, -30}), sk.AddPoint(ids, {10, -20}));
    SnapOptions o = NoGrid();
    o.from = Vec2{-30, 0};
    o.reference = ref;
    const Snap parallel = SnapCursor(sk, v, At(v, {-20, 10.3}), o);
    CHECK(parallel.parallelTo == ref);
    const Vec2 d = parallel.pos - Vec2{-30, 0};
    CHECK(std::abs(d.x - d.y) < 1e-9);

    // A point above: the end slides along the direction to line up with it.
    sk.AddPoint(ids, {-15, 30});
    const Snap both = SnapCursor(sk, v, At(v, {-15.2, 15.4}), o);
    CHECK(both.parallelTo == ref);
    REQUIRE(both.alignedX.has_value());
    CHECK(Near(both.pos, {-15, 15}));

    // Square to it as well.
    const Snap square = SnapCursor(sk, v, At(v, {-40, 10.2}), o);
    CHECK(square.perpendicularTo == ref);
}

TEST_CASE("привязка: существующая точка важнее всего остального") {
    const SketchView v = TopView();
    sketch::Sketch sk;
    IdGenerator ids;
    const ObjectId a = sk.AddPoint(ids, {0, 0});
    sk.AddLine(ids, a, sk.AddPoint(ids, {10, 0}));
    sk.AddLine(ids, a, sk.AddPoint(ids, {0, 10}));
    const Snap snap = SnapCursor(sk, v, At(v, {0.2, 0.1}), NoGrid());
    CHECK(snap.kind == SnapKind::Point);
    CHECK(snap.point == a);
}

TEST_SUITE_BEGIN("fast");

TEST_CASE("constraint picking can target the local sketch axes without stealing geometry or the origin") {
    const SketchView view = TopView();
    IdGenerator ids;
    sketch::Sketch sk;
    const ObjectId origin = sk.EnsureOrigin(ids);
    const auto pick = [&](Vec2 p) { return HitTest(sk, view, At(view, p), {}, {}, true); };
    CHECK(pick({0.2, 0.1}).id == origin);
    CHECK(pick({0, 0}).axis == SketchAxis::None);
    CHECK(pick({-22, 0.3}).axis == SketchAxis::X);
    CHECK(pick({0.2, 17}).axis == SketchAxis::Y);
    CHECK_FALSE(pick({4, 6}));
    CHECK_FALSE(HitTest(sk, view, At(view, {18, 0}), {}));
    CHECK(sk.lines.empty());
    CHECK(sk.points.size() == 1);

    const ObjectId p = sk.AddPoint(ids, {12, 0});
    const ObjectId line = sk.AddLine(ids, p, sk.AddPoint(ids, {26, 0}));
    CHECK(pick({12, 0}).id == p);
    CHECK(pick({17, 0}).id == line);
    CHECK(pick({17, 0}).axis == SketchAxis::None);
}

TEST_CASE("local grid references solve as ordinary constraints and survive a document round trip") {
    doc::Document d;
    auto& feature = test::AddSketch(d);
    auto& sk = feature.sketch;
    IdGenerator& ids = d.Ids();
    const auto pick = [&](Vec2 p) { return HitTest(sk, TopView(), At(TopView(), p), {}, {}, true); };
    const ObjectId a = sk.AddPoint(ids, {4, 6});
    const ObjectId b = sk.AddPoint(ids, {-2, 8});
    REQUIRE(ConstrainToGrid(sk, ids, {a, b}, pick({0.2, 24})));
    CHECK(Near(sk.PositionOf(a), {3, 7}));
    CHECK(Near(sk.PositionOf(b), {-3, 7}));
    REQUIRE(sk.lines.size() == 1);
    CHECK(sk.lines.front().construction);
    const ObjectId c = sk.AddPoint(ids, {10, 4});
    const ObjectId other = sk.AddPoint(ids, {-10, 8});
    REQUIRE(ConstrainToGrid(sk, ids, {c, other}, pick({0, -20})));
    REQUIRE(sk.lines.size() == 2);
    CHECK(sk.lines.back().construction);
    CHECK_FALSE(ConstrainToGrid(sk, ids, {a, b}, pick({0, -20})));
    CHECK(sk.lines.size() == 2);   // one connector per pair, no duplicate
    REQUIRE(ConstrainToGrid(sk, ids, {a}, pick({24, 0})));
    CHECK(Near(sk.PositionOf(a), {3, 0}));
    CHECK(Near(sk.PositionOf(b), {-3, 0}));
    auto back = doc::DocumentFromJson(doc::DocumentToJson(d));
    REQUIRE(back);
    auto* saved = back->FindAs<doc::SketchFeature>(feature.id);
    REQUIRE(saved);
    sketch::SolveOptions move;
    move.drags.push_back({a, {15, 0}});
    REQUIRE(sketch::Solve(saved->sketch, move).converged);
    CHECK(Near(saved->sketch.PositionOf(b), {-15, 0}));
}

TEST_CASE("the origin is a centre of symmetry and a rejected grid pick leaves no construction geometry") {
    sketch::Sketch sk;
    IdGenerator ids;
    const auto center = sk.EnsureOrigin(ids);
    const auto a = sk.AddPoint(ids, {4, 6});
    const auto b = sk.AddPoint(ids, {-2, -8});
    const SketchView v = TopView();
    REQUIRE(ConstrainToGrid(sk, ids, {a, b}, HitTest(sk, v, At(v, {0, 0}), {}, {}, true)));
    CHECK(Near(sk.PositionOf(a), {3, 7}));
    CHECK(Near(sk.PositionOf(b), {-3, -7}));
    CHECK(Near(sk.PositionOf(center), {0, 0}));
    for (const ObjectId p : {a, b}) {
        sketch::Constraint fix;
        fix.type = ConstraintType::Fix;
        fix.refs[0] = p;
        fix.fixedAt = sk.PositionOf(p);
        sk.AddConstraint(ids, fix);
    }
    const auto last = ids.Last();
    CHECK_FALSE(ConstrainToGrid(sk, ids, {a, b}, HitTest(sk, v, At(v, {15, 0}), {}, {}, true)));
    CHECK(ids.Last() == last);
    CHECK(sk.lines.size() == 1);
    CHECK(sk.points.size() == 3);
}


TEST_CASE("a pair of lines uses the nearest reflected ends in a single grid constraint edit") {
    sketch::Sketch sk;
    IdGenerator ids;
    sk.EnsureOrigin(ids);
    const auto a = sk.AddPoint(ids, {3, 5}), b = sk.AddPoint(ids, {8, 5});
    const auto c = sk.AddPoint(ids, {9, -6}), d = sk.AddPoint(ids, {3, -6});
    const auto first = sk.AddLine(ids, a, b), second = sk.AddLine(ids, c, d);
    const SketchView v = TopView();
    const auto axis = HitTest(sk, v, At(v, {20, 0}), {}, {}, true);
    REQUIRE(ConstrainToGrid(sk, ids, {first, second}, axis));
    CHECK(Near(sk.PositionOf(a), {3, 5.5}));
    CHECK(Near(sk.PositionOf(d), {3, -5.5}));
    CHECK(Near(sk.PositionOf(c), {8.5, -5.5}));
    const auto last = ids.Last();
    bool duplicate = false;
    CHECK_FALSE(ConstrainToGrid(sk, ids, {first, second}, axis, &duplicate));
    CHECK(duplicate);
    CHECK(ids.Last() == last);
    REQUIRE(ConstrainToGrid(sk, ids, {a}, HitTest(sk, v, At(v, {0, 20}), {}, {}, true)));
    CHECK(Near(sk.PositionOf(d), {0, -5.5}));
}

TEST_CASE("grid symmetry accepts a chain's common vertex without inventing a fixed snap point") {
    sketch::Sketch sk;
    IdGenerator ids;
    const auto origin = sk.EnsureOrigin(ids);
    const auto a = sk.AddPoint(ids, {-8, 4}), c = sk.AddPoint(ids, {9, 3});
    const SketchView v = TopView();
    ObjectId b;
    SUBCASE("a shared vertex moves onto Y") { b = sk.AddPoint(ids, {1, 10}); }
    SUBCASE("the shared vertex is already on Y") {
        b = sk.AddPoint(ids, {0, 10});
        REQUIRE(ConstrainToGrid(sk, ids, {b}, HitTest(sk, v, At(v, {0, 25}), {}, {}, true)));
    }
    SUBCASE("a shared origin needs no extra constraint") { b = origin; }
    REQUIRE(b);
    const auto ab = sk.AddLine(ids, a, b), bc = sk.AddLine(ids, b, c);
    REQUIRE(ConstrainToGrid(sk, ids, {ab, bc}, HitTest(sk, v, At(v, {0, 25}), {}, {}, true)));
    CHECK(sk.PositionOf(b).x == doctest::Approx(0).epsilon(1e-6));
    CHECK(Near(sk.PositionOf(a), {-8.5, 3.5}));
    CHECK(Near(sk.PositionOf(c), {8.5, 3.5}));
}

TEST_CASE("selecting a coordinate axis does not pin a fake point one millimetre from the origin") {
    sketch::Sketch sk;
    IdGenerator ids;
    sk.EnsureOrigin(ids);
    const auto a = sk.AddPoint(ids, {3, 7}), b = sk.AddPoint(ids, {-3, 7});
    const auto v = TopView();
    REQUIRE(ConstrainToGrid(sk, ids, {a, b}, HitTest(sk, v, At(v, {0, 25}), {}, {}, true)));
    for (const auto& c : sk.constraints) CHECK(c.type != ConstraintType::Fix);
    const auto snap = SnapCursor(sk, v, At(v, {0, 1.15}), NoGrid());
    CHECK(snap.kind != SnapKind::Point);
}

TEST_CASE("a symmetric segment keeps its own geometry and midpoint without extra lines") {
    sketch::Sketch sk;
    IdGenerator ids;
    sk.EnsureOrigin(ids);
    const auto a = sk.AddPoint(ids, {-4, 4}), b = sk.AddPoint(ids, {12, 6});
    const auto ab = sk.AddLine(ids, a, b);
    const SketchView v = TopView();
    REQUIRE(ConstrainToGrid(sk, ids, {a, b}, HitTest(sk, v, At(v, {0, 20}), {}, {}, true)));
    REQUIRE(sk.lines.size() == 1);
    CHECK(sk.lines.front().id == ab);
    CHECK_FALSE(sk.lines.front().construction);
    CHECK(Near(sk.PositionOf(a), {-8, 5}));
    CHECK(Near(sk.PositionOf(b), {8, 5}));
    sketch::SolveOptions drag;
    drag.drags.push_back({a, {-13, 9}});
    REQUIRE(sketch::Solve(sk, drag).converged);
    CHECK(Near(sk.PositionOf(b), {13, 9}));
}

TEST_CASE("the second midpoint of an offset rectangle follows the first during the solve") {
    sketch::Sketch sk;
    IdGenerator ids;
    sk.EnsureOrigin(ids);
    const auto a = sk.AddPoint(ids, {-4, 4}), c = sk.AddPoint(ids, {12, 10});
    const auto rect = sketch::AddCornerRectangle(sk, ids, a, c);
    const SketchView v = TopView();
    const auto target = HitTest(sk, v, At(v, {0, 25}), {}, {}, true);
    REQUIRE(ConstrainToGrid(sk, ids, {rect.sides[1], rect.sides[3]}, target));
    CHECK(Near(sk.PositionOf(a), {-8, 4}));
    CHECK(Near(sk.PositionOf(c), {8, 10}));
    CHECK(sk.lines.size() == 4);
    CHECK(sketch::Analyze(sk).converged);
}

TEST_SUITE_END();
