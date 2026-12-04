#include "../Fixtures.h"
#include "document/BzcFile.h"
#include "document/WorkPlaneFeature.h"
#include "kernel/Model.h"

#include <doctest.h>

#include <cmath>
#include <nlohmann/json.hpp>
#include <vector>

// The fast set: every pull request runs it (bz_tests -ts=fast, STAB-0 step 4).
TEST_SUITE_BEGIN("fast");

using namespace bz;
using namespace bz::test;
using doc::BooleanOp;
using doc::FeatureState;

namespace {

/// A closed polygon in `sk` (sketch coordinates).
void AddPolygon(doc::Document& d, doc::SketchFeature& sk, const std::vector<Vec2>& corners) {
    std::vector<ObjectId> points;
    for (const Vec2& c : corners) points.push_back(sk.sketch.AddPoint(d.Ids(), c));
    for (std::size_t i = 0; i < points.size(); ++i) sk.sketch.AddLine(d.Ids(), points[i], points[(i + 1) % points.size()]);
}

/// A construction line from `a` to `b`: the axis of a revolve.
ObjectId AddAxis(doc::Document& d, doc::SketchFeature& sk, Vec2 a, Vec2 b) {
    return sk.sketch.AddLine(d.Ids(), sk.sketch.AddPoint(d.Ids(), a), sk.sketch.AddPoint(d.Ids(), b), true);
}

/// A body of revolution around the line z = 40 along X (sketch on XZ):
/// `profile` in sketch coordinates (x, z), turned a full turn.
doc::RevolveFeature& AddLathe(doc::Document& d, const std::vector<Vec2>& profile) {
    auto& sk = AddSketch(d, doc::origin::kPlaneXZ);
    AddPolygon(d, sk, profile);
    const ObjectId axis = AddAxis(d, sk, {-40, 40}, {40, 40});
    return AddRevolve(d, sk.id, {doc::RevolveAxisKind::SketchLine, axis});
}

/// A 10 x 10 post from the XY plane up to the curved face picked at
/// (1, y, z), outward normal `normal`.
doc::ExtrudeFeature& AddPostUpTo(doc::Document& d, ObjectId owner, Vec3 point, Vec3 normal) {
    auto& sk = AddSketch(d);
    AddRect(d, sk, {-5, -5}, {5, 5});
    auto& post = AddExtrude(d, sk.id, "1", BooleanOp::NewBody);
    post.extent = doc::ExtentType::ToPlane;
    post.toFaceBody = owner;
    post.toFace = {.normal = normal.Normalized(), .point = point, .curved = true};
    return post;
}

/// The post's volume under a cylinder of radius `r` around z = 40 along X.
double PostUnder(double r) {
    double area = 0;
    constexpr int n = 2000;
    for (int i = 0; i < n; ++i) {
        const double y = -5 + 10.0 * (i + 0.5) / n;
        area += (40 - std::sqrt(r * r - y * y)) * 10.0 / n;
    }
    return area * 10;
}

ObjectId AddWorkPlane(doc::Document& d, double z, double dx, double dy) {
    auto plane = std::make_unique<doc::WorkPlaneFeature>();
    const ObjectId id = plane->id = d.Ids().Next();
    plane->method = doc::WorkPlaneMethod::ThreePoints;
    plane->points = {{0, 0, z}, {10, 0, z + 10 * dx}, {0, 10, z + 10 * dy}};
    d.Insert(std::move(plane), d.FeatureCount());
    return id;
}

} // namespace

// Б1, этап 1 п.2. A body of revolution has its seam where its profile was;
// a face picked on the seam used to get the normal of the far side, so the
// face was not found again (or a wrong face behind it was taken).
TEST_CASE("extrude up to a curved face of a body of revolution, picked on its seam or off it") {
    struct Case { const char* name; std::vector<Vec2> profile; double lathe; };
    const std::vector<Case> cases{
        {"solid", {{-30, 20}, {30, 20}, {30, 40}, {-30, 40}}, kPi * 400 * 60},
        {"tube", {{-30, 20}, {30, 20}, {30, 30}, {-30, 30}}, kPi * 300 * 60},   // an inner face behind
    };
    for (const Case& c : cases)
        for (const double y : {0.0, 3.0})          // 0: on the seam (the sketch plane XZ)
            for (const double sag : {0.0, 0.05}) {   // picked on the mesh: a little inside
                CAPTURE(c.name);
                CAPTURE(y);
                CAPTURE(sag);
                doc::Document d;
                auto& rev = AddLathe(d, c.profile);
                const double z = 40 - std::sqrt(400 - y * y);
                const Vec3 normal = Vec3{0, y, z - 40}.Normalized();
                auto& post = AddPostUpTo(d, rev.id, Vec3{1, y, z} - normal * sag, normal);
                kernel::Model model;
                model.Rebuild(d);
                REQUIRE(rev.status.state == FeatureState::Ok);
                REQUIRE(post.status.state == FeatureState::Ok);
                CHECK(model.Volume() - c.lathe == doctest::Approx(PostUnder(20)).epsilon(1e-3));
            }
}

TEST_CASE("extrude up to a cone, a torus and a sphere picked on the seam") {
    for (const int kind : {0, 1, 2}) {
        CAPTURE(kind);
        double built[2] = {};
        for (const double y : {0.0, 3.0}) {
            doc::Document d;
            auto& sk = AddSketch(d, doc::origin::kPlaneXZ);
            double rho = 0;   // distance from the axis under the post's corner (1, y)
            if (kind == 0) {
                AddPolygon(d, sk, {{-30, 30}, {30, 15}, {30, 40}, {-30, 40}});   // radius 10..25
                rho = 17.75;
            } else if (kind == 1) {
                AddCircle(d, sk, {0, 20}, 8);   // a ring: 20 from the axis, 8 thick
                rho = 20 + std::sqrt(63.0);
            } else {
                auto& s = sk.sketch;
                const ObjectId o = s.AddPoint(d.Ids(), {0, 40});
                const ObjectId a = s.AddPoint(d.Ids(), {-20, 40}), b = s.AddPoint(d.Ids(), {20, 40});
                s.AddArc(d.Ids(), o, a, b);
                s.AddLine(d.Ids(), b, a);
                rho = std::sqrt(399.0);
            }
            auto& rev = AddRevolve(d, sk.id, {doc::RevolveAxisKind::SketchLine, AddAxis(d, sk, {-40, 40}, {40, 40})});
            const double z = 40 - std::sqrt(rho * rho - y * y);
            auto& post = AddPostUpTo(d, rev.id, {1, y, z}, {0, y, z - 40});
            kernel::Model model;
            model.Rebuild(d);
            REQUIRE(rev.status.state == FeatureState::Ok);
            REQUIRE(post.status.state == FeatureState::Ok);
            built[y == 0 ? 0 : 1] = model.Volume();
        }
        CHECK(built[0] == doctest::Approx(built[1]));   // the same post wherever the face was picked
    }
}

TEST_CASE("extrude reaches a distant slanted work plane on either sweep side") {
    for (const double offset : {10.0, 3000.0, -3000.0}) {
        CAPTURE(offset);
        doc::Document d;
        auto& sketch = AddSketch(d);
        AddRect(d, sketch, {-5, -5}, {5, 5});

        const ObjectId target = AddWorkPlane(d, offset, 1, 0);
        auto& post = AddExtrude(d, sketch.id, "1", BooleanOp::NewBody);
        post.extent = doc::ExtentType::ToPlane;
        post.toPlane = target;
        post.reversed = offset < 0;
        kernel::Model model;
        model.Rebuild(d);
        REQUIRE(post.status.state == FeatureState::Ok);
        const auto bounds = model.BoundingBox();
        REQUIRE(bounds.has_value());
        const double tip = offset > 0 ? bounds->max.z : bounds->min.z;
        CHECK(tip == doctest::Approx(offset + (offset > 0 ? 5 : -5)).epsilon(1e-8));
        // For z = offset + x on a symmetric 10-by-10 footprint, the mean
        // height is |offset|; the formula uses no result from the CAD kernel.
        CHECK(model.Volume() == doctest::Approx(100 * std::abs(offset)).epsilon(1e-8));
    }
}

TEST_CASE("extrude to a slanted work plane derives depth from the shifted profile") {
    for (const double sign : {1.0, -1.0}) {
        CAPTURE(sign);
        doc::Document d;
        auto& sketch = AddSketch(d);
        AddRect(d, sketch, {120, 40}, {130, 50});
        const ObjectId target = AddWorkPlane(d, 3000 * sign, sign, 2 * sign);
        auto& post = AddExtrude(d, sketch.id, "1", BooleanOp::NewBody);
        post.extent = doc::ExtentType::ToPlane;
        post.toPlane = target;
        post.reversed = sign < 0;
        kernel::Model model;
        model.Rebuild(d);
        REQUIRE(post.status.state == FeatureState::Ok);
        const auto bounds = model.BoundingBox();
        REQUIRE(bounds.has_value());
        const double tip = sign > 0 ? bounds->max.z : bounds->min.z;
        const double base = sign > 0 ? bounds->min.z : bounds->max.z;
        CHECK(tip == doctest::Approx(sign * 3230).epsilon(1e-8));
        CHECK(std::abs(base) < 1e-6);
        // Corner depths 3200, 3210, 3220, 3230 average to 3215 mm.
        CHECK(model.Volume() == doctest::Approx(321500).epsilon(1e-8));
    }
}

TEST_CASE("extrude to a slanted work plane crossing the profile keeps the forward wedge") {
    doc::Document d;
    auto& sketch = AddSketch(d);
    AddRect(d, sketch, {-5, -5}, {5, 5});
    const ObjectId target = AddWorkPlane(d, 0, 1, 0);
    auto& post = AddExtrude(d, sketch.id, "1", BooleanOp::NewBody);
    post.extent = doc::ExtentType::ToPlane;
    post.toPlane = target;
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(post.status.state == FeatureState::Ok);
    const auto bounds = model.BoundingBox();
    REQUIRE(bounds.has_value());
    CHECK(bounds->max.z == doctest::Approx(5.0).epsilon(1e-6));
    // The part on x >= 0 has a triangular section 5 by 5, width 10.
    CHECK(model.Volume() == doctest::Approx(125).epsilon(1e-8));
}

TEST_CASE("extrude rejects a slanted work plane entirely behind the sweep") {
    doc::Document d;
    auto& sketch = AddSketch(d);
    AddRect(d, sketch, {-5, -5}, {5, 5});
    const ObjectId target = AddWorkPlane(d, -20, 1, 0);
    auto& post = AddExtrude(d, sketch.id, "1", BooleanOp::NewBody);
    post.extent = doc::ExtentType::ToPlane;
    post.toPlane = target;
    kernel::Model model;
    model.Rebuild(d);
    CHECK(post.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(0.0));
}

TEST_CASE("extrude preserves the rise of a shallow slanted work plane") {
    doc::Document d;
    auto& sketch = AddSketch(d);
    AddRect(d, sketch, {100, 0}, {200, 10});
    const ObjectId target = AddWorkPlane(d, 10, 0.00004, 0);
    auto& post = AddExtrude(d, sketch.id, "1", BooleanOp::NewBody);
    post.extent = doc::ExtentType::ToPlane;
    post.toPlane = target;
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(post.status.state == FeatureState::Ok);
    const auto bounds = model.BoundingBox();
    REQUIRE(bounds.has_value());
    CHECK(bounds->max.z == doctest::Approx(10.008).epsilon(1e-6));
    CHECK(model.Volume() == doctest::Approx(10006).epsilon(1e-7));
}

TEST_CASE("extrude to a curved face rejects a profile outside the cylinder") {
    doc::Document d;
    auto& cylinder = AddLathe(d, {{-30, 20}, {30, 20}, {30, 40}, {-30, 40}});
    auto& post = AddPostUpTo(d, cylinder.id, {1, 0, 20}, {0, 0, -1});
    auto* profile = d.FindAs<doc::SketchFeature>(post.sketch);
    REQUIRE(profile);

    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(cylinder.status.state == FeatureState::Ok);
    REQUIRE(post.status.state == FeatureState::Ok);
    const double cylinderVolume = kPi * 400 * 60;
    CHECK(model.Volume() - cylinderVolume == doctest::Approx(PostUnder(20)).epsilon(1e-3));

    AddRect(d, *profile, {10, -5}, {20, 5});
    d.MarkChanged(static_cast<std::size_t>(d.IndexOf(profile->id)));
    model.Rebuild(d);
    REQUIRE(post.status.state == FeatureState::Ok);
    CHECK(model.Volume() - cylinderVolume == doctest::Approx(2 * PostUnder(20)).epsilon(1e-3));

    // This profile's +Z rays stay at y >= 26, outside the radius-20 surface.
    AddRect(d, *profile, {-5, 26}, {5, 36});
    d.MarkChanged(static_cast<std::size_t>(d.IndexOf(profile->id)));
    model.Rebuild(d);
    CHECK(post.status.state == FeatureState::Error);
    CHECK(model.Volume() == doctest::Approx(cylinderVolume).epsilon(1e-8));
}

TEST_CASE("extrude stop sources keep their precedence") {
    doc::Document d;
    auto& supportSketch = AddSketch(d);
    AddRect(d, supportSketch, {20, 0}, {30, 10});
    const ObjectId support = AddExtrude(d, supportSketch.id, "13", BooleanOp::NewBody).id;

    const ObjectId workPlane = AddWorkPlane(d, 7, 0, 0);
    auto& sketch = AddSketch(d);
    AddRect(d, sketch, {0, 0}, {10, 10});
    auto& post = AddExtrude(d, sketch.id, "3", BooleanOp::NewBody);
    post.toPlane = workPlane;
    post.toFace = {.normal = {0, 0, 1}, .point = {25, 5, 13}};
    post.toFaceBody = support;
    post.toContext.emplace();
    post.toContext->plane = *doc::origin::PlaneFrame(doc::origin::kPlaneXY);
    post.toContext->plane.origin.z = 11;

    kernel::Model model;
    const auto rebuild = [&] {
        d.MarkChanged(static_cast<std::size_t>(d.IndexOf(post.id)));
        model.Rebuild(d);
    };
    const auto expectHeight = [&](double height) {
        rebuild();
        REQUIRE(post.status.state == FeatureState::Ok);
        CHECK(model.Volume() == doctest::Approx(100 * (13 + height)));
    };
    expectHeight(3);   // Distance ignores the saved stop sources.
    post.extent = doc::ExtentType::ToPlane;
    expectHeight(11);  // Remembered face of another part.
    post.toContext.reset();
    expectHeight(7);   // Explicit work plane wins over the flat face.

    post.toPlane = sketch.id;   // A selected but unusable plane must not fall through to the face.
    rebuild();
    CHECK(post.status.state == FeatureState::Error);
    CHECK(post.status.message == "Выберите плоскость или грань, до которой выдавливать");
    CHECK(model.Volume() == doctest::Approx(1300));
    post.toPlane = {};
    expectHeight(13);  // Without an explicit plane, use the actual cap of the other body.

    post.toFace.curved = true;   // The owner exists but only has planes.
    rebuild();
    CHECK(post.status.state == FeatureState::Error);
    CHECK(post.status.message == "Грань «до» не найдена: выберите её заново");
    CHECK(model.Volume() == doctest::Approx(1300));
}

TEST_CASE("extrude stop follows its saved body, not another body with the same face") {
    doc::Document d;
    auto& supportSketch = AddSketch(d);
    AddRect(d, supportSketch, {20, 0}, {30, 10});
    auto& support = AddExtrude(d, supportSketch.id, "13");
    auto& secondSketch = AddSketch(d);
    AddRect(d, secondSketch, {-30, 0}, {-20, 10});
    auto& second = AddExtrude(d, secondSketch.id, "20");
    auto& twin = AddExtrude(d, supportSketch.id, "13");

    auto& sketch = AddSketch(d);
    AddRect(d, sketch, {0, 0}, {10, 10});
    auto& post = AddExtrude(d, sketch.id, "1");
    post.extent = doc::ExtentType::ToPlane;
    post.toFace = {.normal = {0, 0, 1}, .point = {25, 5, 13}};
    post.toFaceBody = support.id;

    const auto replay = [&](const std::string& json, ObjectId expectedOwner, double volume, const char* error = nullptr) {
        auto opened = doc::DocumentFromJson(json);
        REQUIRE(opened);
        auto* feature = opened->FindAs<doc::ExtrudeFeature>(post.id);
        REQUIRE(feature);
        CHECK(feature->toFace == post.toFace);
        CHECK(feature->toFaceBody == expectedOwner);
        kernel::Model model;
        model.Rebuild(*opened);
        CHECK(model.Volume() == doctest::Approx(volume));
        if (error) {
            CHECK(feature->status.state == FeatureState::Error);
            CHECK(feature->status.message == error);
        } else {
            CHECK_MESSAGE(feature->status.state == FeatureState::Ok, feature->status.message);
        }
    };
    // Two later bodies: one with a different height, one geometrically identical.
    // 10 × 10 mm² for each plus the post; the selected body's ID is the only link.
    replay(doc::DocumentToJson(d), support.id, 100 * (13 + 13 + 20 + 13));

    d.Move(second.id, static_cast<std::size_t>(d.IndexOf(twin.id)));
    support.distance.expression = "17";
    replay(doc::DocumentToJson(d), support.id, 100 * (17 + 13 + 20 + 17));

    support.suppressed = true;
    replay(doc::DocumentToJson(d), support.id, 100 * (13 + 20),
           "Тело для грани «до» не найдено: выберите грань заново");

    // A legacy file contains the same face geometry but no way to recover who owned it.
    support.suppressed = false;
    nlohmann::json legacy = nlohmann::json::parse(doc::DocumentToJson(d));
    legacy.at("features").back().at("toFace").erase("body");
    replay(legacy.dump(), {}, 100 * (17 + 13 + 20),
           "Не сохранено тело для грани «до»: выберите грань заново");
}

TEST_SUITE_END();
