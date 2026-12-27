// A context menu is about the line under the right-click, not some old
// selection under a popup. Pairwise commands require exactly two lines.
#include "app/sketch/SketchLineContext.h"
#include "sketch/Solver.h"

#include <doctest.h>
#include <cmath>

using namespace bz;
using namespace bz::app;
using sketch::ConstraintType;

namespace {

struct Lines {
    sketch::Sketch sk;
    IdGenerator ids;
    ObjectId first, second, third, point, circle;

    ObjectId Add(Vec2 a, Vec2 b) {
        const ObjectId p = sk.AddPoint(ids, a), q = sk.AddPoint(ids, b);
        return sk.AddLine(ids, p, q);
    }
    Lines() {
        first = Add({0, 0}, {8, 3});
        second = Add({1, 7}, {4, 12});
        third = Add({20, 2}, {32, 1});
        point = sk.AddPoint(ids, {15, 15});
        circle = sk.AddCircle(ids, point, 4);
    }
};

} // namespace

TEST_CASE("ПКМ по прямой: горизонталь и вертикаль относятся к выбранной линии") {
    Lines l;
    const auto c = SketchLineContext::Capture(l.sk, l.first, {});
    for (const auto t : {ConstraintType::Horizontal, ConstraintType::Vertical}) {
        const auto constraint = c.Alignment(l.sk, t);
        REQUIRE(constraint);
        CHECK(constraint->type == t);
        CHECK(constraint->refs[0] == l.first);
        CHECK_FALSE(constraint->refs[1]);
        auto trial = l.sk;
        trial.AddConstraint(l.ids, *constraint);
        REQUIRE(sketch::Solve(trial).converged);
        const auto* line = trial.FindLine(l.first);
        REQUIRE(line);
        const Vec2 dir = trial.PositionOf(line->end) - trial.PositionOf(line->start);
        CHECK(std::abs(t == ConstraintType::Horizontal ? dir.y : dir.x) < 1e-6);
    }
    CHECK_FALSE(c.Alignment(l.sk, ConstraintType::Parallel));
    CHECK_FALSE(c.Alignment(l.sk, ConstraintType::Coincident));
}

TEST_CASE("ПКМ по одной из двух выбранных прямых: парные ограничения") {
    Lines l;
    const auto c = SketchLineContext::Capture(l.sk, l.second, {l.first, l.second});
    for (const auto t : {ConstraintType::Parallel, ConstraintType::Perpendicular, ConstraintType::Collinear}) {
        const auto constraint = c.Alignment(l.sk, t);
        REQUIRE(constraint);
        CHECK(constraint->refs[0] == l.second);
        CHECK(constraint->refs[1] == l.first);
        auto trial = l.sk;
        trial.AddConstraint(l.ids, *constraint);
        REQUIRE(sketch::Solve(trial).converged);
        const auto* a = trial.FindLine(l.second);
        const auto* b = trial.FindLine(l.first);
        const Vec2 u = trial.PositionOf(a->end) - trial.PositionOf(a->start);
        const Vec2 v = trial.PositionOf(b->end) - trial.PositionOf(b->start);
        if (t == ConstraintType::Perpendicular) {
            CHECK(std::abs(u.Dot(v)) < 1e-6);
        } else {
            CHECK(std::abs(u.x * v.y - u.y * v.x) < 1e-6);
            if (t == ConstraintType::Collinear) {
                const Vec2 w = trial.PositionOf(a->start) - trial.PositionOf(b->start);
                CHECK(std::abs(w.x * v.y - w.y * v.x) < 1e-6);
            }
        }
    }
    // A unary command still acts on the exact right-clicked line.
    const auto horizontal = c.Alignment(l.sk, ConstraintType::Horizontal);
    REQUIRE(horizontal);
    CHECK(horizontal->refs[0] == l.second);
    CHECK_FALSE(horizontal->refs[1]);
}

TEST_CASE("ПКМ: пустое место, точка, окружность и другая выборка не дают ложных пар") {
    Lines l;
    for (const ObjectId hit : {ObjectId{}, l.point, l.circle})
        CHECK_FALSE(SketchLineContext::Capture(l.sk, hit, {l.first, l.second})
                        .Alignment(l.sk, ConstraintType::Horizontal));

    for (const std::unordered_set<ObjectId>& selected :
         {std::unordered_set<ObjectId>{l.first, l.second},
          std::unordered_set<ObjectId>{l.first, l.third, l.second},
          std::unordered_set<ObjectId>{l.first, l.circle}}) {
        // Right click on an unselected line, or a mixed/large selection.
        const ObjectId hit = selected.contains(l.third) ? l.third : (selected.contains(l.circle) ? l.first : l.third);
        const auto c = SketchLineContext::Capture(l.sk, hit, selected);
        CHECK(c.Alignment(l.sk, ConstraintType::Horizontal));
        CHECK_FALSE(c.Alignment(l.sk, ConstraintType::Parallel));
    }

    auto context = SketchLineContext::Capture(l.sk, l.first, {l.first, l.second});
    l.sk.Remove(l.second);
    CHECK_FALSE(context.Alignment(l.sk, ConstraintType::Collinear));
    CHECK(context.Alignment(l.sk, ConstraintType::Vertical));
    l.sk.Remove(l.first);
    CHECK_FALSE(context.Alignment(l.sk, ConstraintType::Vertical));
}

TEST_CASE("ПКМ: конфликтующее ограничение не должно быть принято решателем") {
    Lines l;
    auto put = [&](ObjectId point) {
        sketch::Constraint fix;
        fix.type = ConstraintType::Fix;
        fix.refs[0] = point;
        fix.fixedAt = l.sk.PositionOf(point);
        l.sk.AddConstraint(l.ids, fix);
    };
    const auto* line = l.sk.FindLine(l.first);
    REQUIRE(line);
    put(line->start);
    put(line->end);
    auto c = SketchLineContext::Capture(l.sk, l.first, {}).Alignment(l.sk, ConstraintType::Horizontal);
    REQUIRE(c);
    REQUIRE(sketch::Solve(l.sk).converged);
    auto trial = l.sk;
    trial.AddConstraint(l.ids, *c);
    CHECK_FALSE(sketch::Solve(trial).converged);
    CHECK(l.sk.constraints.size() == 2);
    CHECK(l.sk.PositionOf(line->end).y == 3);
}
