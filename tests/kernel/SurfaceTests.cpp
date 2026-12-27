#include "../Fixtures.h"
#include "document/BzcFile.h"
#include "document/Commands.h"
#include "document/FeatureRegistry.h"
#include "document/JsonIO.h"
#include "document/SurfaceFeature.h"
#include "document/WorkPlaneFeature.h"
#include "kernel/Model.h"
#include "kernel/AssemblyModel.h"
#include "assembly/Assembly.h"
#include "kernel/occt/ModelImpl.h"
#include "app/features/ModelProjection.h"
#include "kernel/occt/ProjectionBoundary.h"
#include "kernel/occt/FaceMatch.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <BRepGProp.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <gp_Pln.hxx>
#include <GProp_GProps.hxx>
#include <STEPControl_Reader.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <chrono>
#include <fstream>

#include <doctest.h>
#include <filesystem>

TEST_SUITE_BEGIN("fast");
using namespace bz;
using namespace bz::test;
using doc::FeatureState;
namespace {
namespace fs = std::filesystem;
struct TempDir {
    fs::path dir = fs::temp_directory_path() / ("bz_surface_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    TempDir() { REQUIRE(fs::create_directory(dir)); }
    ~TempDir() { std::error_code e; fs::remove_all(dir, e); }
};
using doc::json_io::Json;

std::unique_ptr<doc::Feature> Recipe(doc::Document& d, std::string_view type, Json params) {
    auto f = doc::FeatureRegistry::Default().Create(type);
    REQUIRE(f != nullptr);
    f->id = d.Ids().Next();
    f->name = d.UniqueFeatureName(std::string(type));
    REQUIRE(f->LoadFields(params));
    return f;
}
Json Length(doc::Document& d, const char* text) {
    Parameter p{.name = d.NextParameterName(), .expression = text, .quantity = Quantity::Length, .value = 0, .error = {}};
    return doc::json_io::ToJson(p);
}
ObjectId Insert(doc::Document& d, std::unique_ptr<doc::Feature> f) {
    auto id = f->id;
    d.Insert(std::move(f), d.FeatureCount());
    return id;
}
ObjectId SurfaceOf(doc::Document& d, ObjectId sketch, const char* depth = "10", bool reversed = false) {
    return Insert(d, Recipe(d, "surface-extrude", {{"sketch", sketch.value}, {"distance", Length(d, depth)}, {"reversed", reversed}}));
}
std::unique_ptr<doc::Feature> Thicken(doc::Document& d, ObjectId source, const char* thickness = "1", bool reversed = false) {
    return Recipe(d, "surface-thicken", {{"surface", source.value}, {"thickness", Length(d, thickness)}, {"reversed", reversed}});
}
void AddHalfCircle(doc::Document& d, doc::SketchFeature& sk, double radius = 5) {
    auto& s = sk.sketch;
    const auto c = s.AddPoint(d.Ids(), {0, 0});
    const auto a = s.AddPoint(d.Ids(), {radius, 0}), b = s.AddPoint(d.Ids(), {-radius, 0});
    s.AddArc(d.Ids(), c, a, b);
}
void CheckSheet(const kernel::Model& model, double area) {
    REQUIRE(model.GetImpl().bodies.size() == 1);
    const auto& shape = model.GetImpl().bodies.front().shape;
    REQUIRE(BRepCheck_Analyzer(shape).IsValid());
    CHECK_FALSE(TopExp_Explorer(shape, TopAbs_SOLID).More());
    CHECK(model.Volume() == doctest::Approx(0.0).epsilon(1e-10));
    auto p = model.Properties();
    REQUIRE(p);
    CHECK(p->area == doctest::Approx(area).epsilon(1e-6));
}
}

TEST_CASE("surface extrusion of a semicircle is an exact cylindrical sheet, not a solid") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddHalfCircle(d, sk);
    const ObjectId surface = SurfaceOf(d, sk.id);
    kernel::Model model;
    model.Rebuild(d);
    INFO(d.Find(surface)->status.message);
    REQUIRE(d.Find(surface)->status.state == FeatureState::Ok);
    CheckSheet(model, kPi * 5 * 10);
    const auto& shape = model.GetImpl().bodies.front().shape;
    auto e = TopExp_Explorer(shape, TopAbs_FACE);
    REQUIRE(e.More());
    BRepAdaptor_Surface cyl(TopoDS::Face(e.Current()));
    CHECK(cyl.GetType() == GeomAbs_Cylinder);
    CHECK(cyl.Cylinder().Radius() == doctest::Approx(5.0));
    CHECK(model.Bodies()[0].id == surface);
    auto bounds = model.BoundingBox();
    REQUIRE(bounds);
    CHECK(bounds->max.z - bounds->min.z == doctest::Approx(10));
}

TEST_CASE("surface/model quick projection accepts an exact planar sheet without creating material") {
    doc::Document d;
    auto& sk = AddSketch(d);
    const auto a = sk.sketch.AddPoint(d.Ids(), {0, 0});
    const auto b = sk.sketch.AddPoint(d.Ids(), {8, 0});
    sk.sketch.AddLine(d.Ids(), a, b);
    const auto surface = SurfaceOf(d, sk.id);
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(d.Find(surface)->status.state == FeatureState::Ok);
    CheckSheet(model, 80);
    const auto& shape = model.GetImpl().bodies.front().shape;
    TopExp_Explorer it(shape, TopAbs_FACE);
    REQUIRE(it.More());
    const auto face = TopoDS::Face(it.Current());
    auto normal = kernel::occt::PlanarNormal(face);
    REQUIRE(normal);
    const doc::FaceReference ref{*normal, {4, 0, 5}};
    auto frame = kernel::occt::ResolvePlaneFrame(shape, ref);
    REQUIRE(frame);
    auto edges = kernel::occt::ProjectionBoundary(face, shape, false);
    REQUIRE(edges);
    REQUIRE(edges->size() == 4);
    const app::ModelProjectionTarget target{{}, {surface, *frame, true, ref}};
    CHECK(model.ProjectionFaceMatches(ref, *frame, d.EndMarker()));
    auto draft = app::BuildModelProjection(d, model, target, *edges, true);
    REQUIRE(draft);
    CHECK((*draft)->sketch.lines.size() == 4);
    CHECK((*draft)->projections.size() == 4);
    const auto rev = d.Revision();
    const auto last = d.Ids().Last();
    auto stale = *edges;
    stale.front().middle.x += .001;
    CHECK_FALSE(app::BuildModelProjection(d, model, target, stale, true));
    CHECK(d.Revision() == rev);
    CHECK(d.Ids().Last() == last);
    const auto id = (*draft)->id;
    (*draft)->ReserveIds(d.Ids());
    doc::History h;
    h.Execute(d, doc::AddFeature(std::move(*draft), d.EndMarker()));
    model.Rebuild(d);
    REQUIRE(d.FindAs<doc::SketchFeature>(id));
    CHECK_FALSE(d.FindAs<doc::SketchFeature>(id)->HasBrokenProjections());
    CheckSheet(model, 80);
}

TEST_CASE("surface thicken converts curved sheet to a closed solid and restores source on undo") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddHalfCircle(d, sk);
    const ObjectId surface = SurfaceOf(d, sk.id);
    auto solid = Thicken(d, surface);
    const ObjectId id = solid->id;
    doc::History undo;
    undo.Execute(d, doc::AddFeature(std::move(solid), d.FeatureCount()));
    kernel::Model model;
    model.Rebuild(d);
    INFO(d.Find(id)->status.message);
    REQUIRE(d.Find(id)->status.state == FeatureState::Ok);
    REQUIRE(model.GetImpl().bodies.size() == 1);
    const auto& shape = model.GetImpl().bodies.front().shape;
    REQUIRE(shape.ShapeType() == TopAbs_SOLID);
    CHECK(BRepCheck_Analyzer(shape).IsValid());
    // On either normal side, the semicylinder wall has known volume.
    const double volume = model.Volume();
    CHECK((std::abs(volume - 55 * kPi) < 1e-4 || std::abs(volume - 45 * kPi) < 1e-4));
    CHECK(model.Bodies().front().id == id);
    undo.Undo(d);
    model.Rebuild(d);
    CheckSheet(model, kPi * 5 * 10);
    undo.Redo(d);
    model.Rebuild(d);
    CHECK(model.Volume() == doctest::Approx(volume).epsilon(1e-7));

    // Roundtrip preserves recipe IDs and all dependency links, not generated BRep bytes.
    auto restored = doc::DocumentFromJson(doc::DocumentToJson(d));
    REQUIRE(restored);
    CHECK(restored->Find(id)->Dependencies() == std::vector<ObjectId>{surface});
    kernel::Model rebuilt;
    rebuilt.Rebuild(*restored);
    CHECK(rebuilt.Volume() == doctest::Approx(volume).epsilon(1e-7));
}

TEST_CASE("invalid surface recipe does not change a pre-existing valid solid") {
    doc::Document d;
    auto& base = AddSketch(d);
    AddRect(d, base, {0, 0}, {2, 3});
    AddExtrude(d, base.id, "4");
    auto& sk = AddSketch(d);
    AddHalfCircle(d, sk);
    const auto surface = SurfaceOf(d, sk.id, "0");
    const auto thicken = Insert(d, Thicken(d, surface));
    kernel::Model model;
    model.Rebuild(d);
    CHECK(d.Find(surface)->status.state == FeatureState::Error);
    CHECK(d.Find(thicken)->status.state == FeatureState::Error);
    REQUIRE(model.Bodies().size() == 1);
    CHECK(model.Volume() == doctest::Approx(24));
}

TEST_CASE("sheet is not selected by solid booleans or written as printable geometry") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddHalfCircle(d, sk);
    SurfaceOf(d, sk.id);
    kernel::Model model;
    model.Rebuild(d);
    CheckSheet(model, kPi * 5 * 10);

    // Refuse prior to file creation, never silently emit a non-watertight object.
    const TempDir temp;
    const fs::path& dir = temp.dir;
    const fs::path stl = dir / "bz_surface_validation_only.stl";
    const fs::path mf = dir / "bz_surface_validation_only.3mf";
    fs::remove(stl); fs::remove(mf);
    CHECK_FALSE(model.ExportStl(stl));
    CHECK_FALSE(model.Export3mf(mf));
    CHECK_FALSE(fs::exists(stl));
    CHECK_FALSE(fs::exists(mf));

    auto& base = AddSketch(d);
    AddRect(d, base, {-8, -8}, {8, 8});
    AddExtrude(d, base.id, "3", doc::BooleanOp::NewBody);
    model.Rebuild(d);
    REQUIRE(model.Bodies().size() == 2);
    CHECK(model.Volume() == doctest::Approx(16 * 16 * 3));
    CHECK_FALSE(model.ExportStl(stl));
    CHECK_FALSE(fs::exists(stl));
}
TEST_CASE("surface BZC and independent STEP roundtrip preserve exact shape and edits") {
    const TempDir temp;
    doc::Document d;
    auto& sketch = AddSketch(d);
    AddHalfCircle(d, sketch);
    const auto surface = SurfaceOf(d, sketch.id);
    kernel::Model model;
    model.Rebuild(d);
    CheckSheet(model, 50 * kPi);
    const auto step = temp.dir / "surface.step";
    REQUIRE(model.ExportStep(step));
    STEPControl_Reader reader;
    REQUIRE(reader.ReadFile(step.string().c_str()) == IFSelect_RetDone);
    REQUIRE(reader.TransferRoots() > 0);
    const auto recovered = reader.OneShape();
    REQUIRE(BRepCheck_Analyzer(recovered).IsValid());
    CHECK_FALSE(TopExp_Explorer(recovered, TopAbs_SOLID).More());
    GProp_GProps a;
    BRepGProp::SurfaceProperties(recovered, a);
    CHECK(a.Mass() == doctest::Approx(50 * kPi).epsilon(1e-7));

    const auto thick = Insert(d, Thicken(d, surface));
    model.Rebuild(d);
    REQUIRE(d.Find(thick)->status.state == FeatureState::Ok);
    const double original = model.Volume();
    const auto bzc = temp.dir / "part.bzc";
    REQUIRE(doc::SaveBzc(d, bzc, "surface test"));
    auto restored = doc::LoadBzc(bzc);
    REQUIRE(restored);
    kernel::Model rebuilt;
    rebuilt.Rebuild(*restored);
    CHECK(rebuilt.Volume() == doctest::Approx(original).epsilon(1e-7));
    auto* depth = restored->FindAs<doc::SurfaceExtrudeFeature>(surface);
    REQUIRE(depth);
    depth->distance.expression = "20";
    restored->MarkChanged(restored->IndexOf(surface));
    rebuilt.Rebuild(*restored);
    CHECK(rebuilt.Volume() == doctest::Approx(original * 2).epsilon(1e-7));
    auto* thicken = restored->FindAs<doc::SurfaceThickenFeature>(thick);
    REQUIRE(thicken);
    thicken->reversed = true;
    restored->MarkChanged(restored->IndexOf(thick));
    rebuilt.Rebuild(*restored);
    REQUIRE(thicken->status.state == FeatureState::Ok);
    CHECK(rebuilt.Volume() == doctest::Approx(200 * kPi - 2 * original).epsilon(1e-6));
    thicken->thickness.expression = "0";
    restored->MarkChanged(restored->IndexOf(thick));
    rebuilt.Rebuild(*restored);
    CHECK(thicken->status.state == FeatureState::Error);
    CheckSheet(rebuilt, 100 * kPi);
}

TEST_CASE("surface rejects disconnected profiles rather than losing curves") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddHalfCircle(d, sk);
    auto a = sk.sketch.AddPoint(d.Ids(), {20, 0});
    auto b = sk.sketch.AddPoint(d.Ids(), {20, 5});
    sk.sketch.AddLine(d.Ids(), a, b);
    auto surface = SurfaceOf(d, sk.id);
    kernel::Model model;
    model.Rebuild(d);
    CHECK(d.Find(surface)->status.state == FeatureState::Error);
    CHECK(model.Bodies().empty());
}
TEST_CASE("surface mixed assembly component still reports material collisions") {
    const TempDir temp;
    doc::Document mixed;
    auto& base = AddSketch(mixed);
    AddRect(mixed, base, {0, 0}, {10, 10});
    AddExtrude(mixed, base.id, "10");
    auto& arc = AddSketch(mixed);
    AddHalfCircle(mixed, arc);
    const auto source = SurfaceOf(mixed, arc.id);
    REQUIRE(doc::SaveBzc(mixed, temp.dir / "mixed.bzc", "test"));

    doc::Document solid;
    auto& sq = AddSketch(solid);
    AddRect(solid, sq, {0, 0}, {10, 10});
    AddExtrude(solid, sq.id, "10");
    REQUIRE(doc::SaveBzc(solid, temp.dir / "solid.bzc", "test"));

    doc::Document sheet;
    auto& sk = AddSketch(sheet);
    AddHalfCircle(sheet, sk);
    SurfaceOf(sheet, sk.id);
    REQUIRE(doc::SaveBzc(sheet, temp.dir / "sheet.bzc", "test"));

    assembly::Assembly assembly;
    const auto mixedId = assembly.AddComponent("mixed.bzc", "Mixed").id;
    const auto boxId = assembly.AddComponent("solid.bzc", "Box", {bz::assembly::Rotation{}, {8, 0, 0}}).id;
    const auto sheetId = assembly.AddComponent("sheet.bzc", "Sheet").id;
    kernel::AssemblyModel m;
    std::vector<std::string> problems;
    m.Update(assembly, temp.dir / "assembly.bza", &problems);
    REQUIRE(problems.empty());
    REQUIRE(m.Shown().Bodies().size() == 3);
    CHECK(m.Shown().Volume() == doctest::Approx(2000));
    CHECK(m.Shown().Bodies()[2].id == sheetId);
    CHECK(m.Shown().Bodies()[2].surface);
    const auto& collisions = m.Shown().Interferences();
    REQUIRE(collisions.size() == 1);
    CHECK(m.Shown().Bodies()[collisions[0].first].id == mixedId);
    CHECK(m.Shown().Bodies()[collisions[0].second].id == boxId);
    CHECK(collisions[0].volume == doctest::Approx(200));
    auto placed = m.PlacedModelOf(mixedId, {});
    REQUIRE(placed);
    REQUIRE(placed->Bodies().size() == 2);
    CHECK(placed->Bodies()[1].id == source);
    CHECK(placed->Bodies()[1].surface);
    CHECK_FALSE(m.Shown().ExportStl(temp.dir / "mixed.stl"));
    CHECK_FALSE(m.Shown().Export3mf(temp.dir / "mixed.3mf"));
    CHECK_FALSE(fs::exists(temp.dir / "mixed.stl"));
    CHECK_FALSE(fs::exists(temp.dir / "mixed.3mf"));
}

TEST_CASE("surface loft makes a tapered exact ruled curved sheet between open arcs") {
    doc::Document d;
    auto& lower = AddSketch(d);
    AddHalfCircle(d, lower, 5);
    auto wp = std::make_unique<doc::WorkPlaneFeature>();
    wp->id = d.Ids().Next();
    wp->name = "Plane";
    wp->base = doc::origin::kPlaneXY;
    wp->offset.expression = "12";
    auto plane = Insert(d, std::move(wp));
    auto& upper = AddSketch(d, plane);
    AddHalfCircle(d, upper, 10);
    auto sheet = Insert(d, Recipe(d, "surface-loft", {{"sections", {lower.id.value, upper.id.value}}, {"ruled", true}}));
    kernel::Model model;
    model.Rebuild(d);
    INFO(d.Find(sheet)->status.message);
    REQUIRE(d.Find(sheet)->status.state == FeatureState::Ok);
    // Half a conical frustum: A = pi/2 (R+r) sqrt(h²+(R-r)²).
    CheckSheet(model, 97.5 * kPi);
    CHECK(model.BoundingBox()->max.z - model.BoundingBox()->min.z == doctest::Approx(12).epsilon(1e-6));
    auto solid = Insert(d, Thicken(d, sheet, "0.5"));
    model.Rebuild(d);
    INFO(d.Find(solid)->status.message);
    REQUIRE(d.Find(solid)->status.state == FeatureState::Ok);
    REQUIRE(model.GetImpl().bodies.size() == 1);
    CHECK(model.GetImpl().bodies.front().shape.ShapeType() == TopAbs_SOLID);
    CHECK(BRepCheck_Analyzer(model.GetImpl().bodies.front().shape).IsValid());
    CHECK(model.Volume() > 0);
}

TEST_CASE("surface sewing turns three exact sheets into a cylinder, not a hollow approximation") {
    doc::Document d;
    auto& lower = AddSketch(d);
    AddCircle(d, lower, {0, 0}, 5);
    const auto wall = SurfaceOf(d, lower.id, "12");
    const auto bottom = Insert(d, Recipe(d, "surface-fill", {{"sketch", lower.id.value}}));
    auto wp = std::make_unique<doc::WorkPlaneFeature>();
    wp->id = d.Ids().Next();
    wp->name = "Plane";
    wp->base = doc::origin::kPlaneXY;
    wp->offset.expression = "12";
    auto plane = Insert(d, std::move(wp));
    auto& upper = AddSketch(d, plane);
    AddCircle(d, upper, {0, 0}, 5);
    const auto top = Insert(d, Recipe(d, "surface-fill", {{"sketch", upper.id.value}}));
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(model.Bodies().size() == 3);
    CHECK(model.Volume() == doctest::Approx(0));
    // Missing lid must not create free material or consume source sheets.
    const auto bad = Insert(d, Recipe(d, "surface-sew", {{"surfaces", {wall.value, bottom.value}}}));
    model.Rebuild(d);
    CHECK(d.Find(bad)->status.state == FeatureState::Error);
    CHECK(model.Bodies().size() == 3);
    CHECK(model.Volume() == doctest::Approx(0));
    const auto good = Insert(d, Recipe(d, "surface-sew", {{"surfaces", {wall.value, bottom.value, top.value}}}));
    model.Rebuild(d);
    INFO(d.Find(good)->status.message);
    REQUIRE(d.Find(good)->status.state == FeatureState::Ok);
    REQUIRE(model.Bodies().size() == 1);
    CHECK(model.Bodies().front().id == good);
    CHECK(model.Volume() == doctest::Approx(300 * kPi).epsilon(1e-7));
    CHECK(BRepCheck_Analyzer(model.GetImpl().bodies.front().shape).IsValid());
    auto restored = doc::DocumentFromJson(doc::DocumentToJson(d));
    REQUIRE(restored);
    kernel::Model rebuilt;
    rebuilt.Rebuild(*restored);
    CHECK(rebuilt.Volume() == doctest::Approx(300 * kPi).epsilon(1e-7));
}

TEST_CASE("surface planar fill rejects open chains") {
    doc::Document d;
    auto& lower = AddSketch(d);
    AddHalfCircle(d, lower);
    const auto fill = Insert(d, Recipe(d, "surface-fill", {{"sketch", lower.id.value}}));
    kernel::Model model;
    model.Rebuild(d);
    CHECK(d.Find(fill)->status.state == FeatureState::Error);
    CHECK(model.Bodies().empty());
}
TEST_CASE("surface loft through three open arcs preserves the middle curved section") {
    doc::Document d;
    auto& first = AddSketch(d);
    AddHalfCircle(d, first, 5);
    std::vector<ObjectId> sections{first.id};
    for (int i = 1; i < 3; ++i) {
        auto wp = std::make_unique<doc::WorkPlaneFeature>();
        wp->id = d.Ids().Next();
        wp->name = d.UniqueFeatureName("Plane");
        wp->base = doc::origin::kPlaneXY;
        wp->offset.expression = std::to_string(10 * i);
        const auto plane = Insert(d, std::move(wp));
        auto& sk = AddSketch(d, plane);
        AddHalfCircle(d, sk, i == 1 ? 8 : 6);
        sections.push_back(sk.id);
    }
    const auto id = Insert(d, Recipe(d, "surface-loft", {{"sections", {sections[0].value, sections[1].value, sections[2].value}}, {"ruled", false}}));
    kernel::Model model;
    model.Rebuild(d);
    INFO(d.Find(id)->status.message);
    REQUIRE(d.Find(id)->status.state == FeatureState::Ok);
    REQUIRE(model.GetImpl().bodies.size() == 1);
    const auto& shape = model.GetImpl().bodies.front().shape;
    REQUIRE(BRepCheck_Analyzer(shape).IsValid());
    CHECK_FALSE(TopExp_Explorer(shape, TopAbs_SOLID).More());
    CHECK(model.Volume() == doctest::Approx(0));
    // Independent OCCT section of interpolated sheet at middle plane.
    BRepAlgoAPI_Section cut(shape, gp_Pln(gp_Pnt(0,0,10), gp_Dir(0,0,1)), false);
    cut.Build();
    REQUIRE(cut.IsDone());
    REQUIRE(TopExp_Explorer(cut.Shape(), TopAbs_EDGE).More());
    GProp_GProps length;
    BRepGProp::LinearProperties(cut.Shape(), length);
    CHECK(length.Mass() == doctest::Approx(8 * kPi).epsilon(1e-5));
    auto* loft = d.FindAs<doc::SurfaceLoftFeature>(id);
    REQUIRE(loft);
    loft->sections = {sections[0], sections[0]};
    d.MarkChanged(static_cast<std::size_t>(d.IndexOf(id)));
    model.Rebuild(d);
    CHECK(loft->status.state == FeatureState::Error);
    CHECK(model.Bodies().empty());
}
TEST_CASE("surface thickening refuses an inward offset reaching the cylinder axis") {
    for (bool reverse : {false, true}) {
        doc::Document d;
        auto& sk = AddSketch(d);
        AddHalfCircle(d, sk);
        const auto surface = SurfaceOf(d, sk.id);
        const auto thick = Insert(d, Thicken(d, surface, "1", reverse));
        kernel::Model model;
        model.Rebuild(d);
        REQUIRE(d.Find(thick)->status.state == FeatureState::Ok);
        if (model.Volume() > 50 * kPi) continue;  // outward side, not this case
        auto* recipe = d.FindAs<doc::SurfaceThickenFeature>(thick);
        REQUIRE(recipe);
        recipe->thickness.expression = "6";
        d.MarkChanged(static_cast<std::size_t>(d.IndexOf(thick)));
        model.Rebuild(d);
        CHECK(recipe->status.state == FeatureState::Error);
        CheckSheet(model, 50 * kPi);
    }
}
TEST_CASE("surface trim by work plane retains exact curved sheet on either side") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddHalfCircle(d, sk);
    const auto source = SurfaceOf(d, sk.id);
    auto wp = std::make_unique<doc::WorkPlaneFeature>();
    wp->id = d.Ids().Next();
    wp->name = "Trim plane";
    wp->base = doc::origin::kPlaneXY;
    wp->offset.expression = "4";
    const auto plane = Insert(d, std::move(wp));
    const auto trim = Insert(d, Recipe(d, "surface-trim", {{"surface",source.value}, {"plane",plane.value}, {"flipped",true}}));
    kernel::Model model;
    model.Rebuild(d);
    INFO(d.Find(trim)->status.message);
    REQUIRE(d.Find(trim)->status.state == FeatureState::Ok);
    CheckSheet(model, 30 * kPi);
    CHECK(model.Bodies()[0].id == trim);
    CHECK(model.BoundingBox()->min.z == doctest::Approx(4));
    CHECK(model.BoundingBox()->max.z == doctest::Approx(10));
    // Suppressed work planes must not be reused via their cached frame.
    auto* planeFeature = d.FindAs<doc::WorkPlaneFeature>(plane);
    REQUIRE(planeFeature);
    planeFeature->suppressed = true;
    d.MarkChanged(static_cast<std::size_t>(d.IndexOf(plane)));
    model.Rebuild(d);
    CHECK(d.Find(trim)->status.state == FeatureState::Error);
    CheckSheet(model, 50 * kPi);
    planeFeature->suppressed = false;
    d.MarkChanged(static_cast<std::size_t>(d.IndexOf(plane)));
    model.Rebuild(d);
    CheckSheet(model, 30 * kPi);
    auto restored = doc::DocumentFromJson(doc::DocumentToJson(d));
    REQUIRE(restored);
    // Replace the recipe at the same index to verify other side through the same persistence boundary.
    auto& tr = *restored->Find(trim);
    REQUIRE(tr.LoadFields({{"surface",source.value}, {"plane",plane.value}, {"flipped",false}}));
    restored->MarkChanged(static_cast<std::size_t>(restored->IndexOf(trim)));
    kernel::Model other;
    other.Rebuild(*restored);
    CheckSheet(other, 20 * kPi);
    CHECK(other.BoundingBox()->min.z == doctest::Approx(0).epsilon(1e-6));
    CHECK(other.BoundingBox()->max.z == doctest::Approx(4));
    auto solid = Thicken(*restored, trim, "1");
    const auto solidId = solid->id;
    doc::History undo;
    undo.Execute(*restored, doc::AddFeature(std::move(solid), restored->FeatureCount()));
    other.Rebuild(*restored);
    REQUIRE(restored->Find(solidId)->status.state == FeatureState::Ok);
    CHECK((std::abs(other.Volume() - 22*kPi) < 1e-4 || std::abs(other.Volume() - 18*kPi) < 1e-4));
    undo.Undo(*restored);
    other.Rebuild(*restored);
    CheckSheet(other, 20 * kPi);
    auto* pl = restored->FindAs<doc::WorkPlaneFeature>(plane);
    REQUIRE(pl);
    pl->offset.expression = "20";
    restored->MarkChanged(static_cast<std::size_t>(restored->IndexOf(plane)));
    other.Rebuild(*restored);
    CHECK(tr.status.state == FeatureState::Error);
    CheckSheet(other, 50 * kPi);
    CHECK(other.Bodies()[0].id == source);
}
TEST_CASE("surface recipes cannot use a suppressed sketch from previous rebuild") {
    doc::Document d;
    auto& sketch = AddSketch(d);
    AddHalfCircle(d, sketch);
    const auto id = SurfaceOf(d, sketch.id);
    kernel::Model model;
    model.Rebuild(d);
    CheckSheet(model, 50 * kPi);
    sketch.suppressed = true;
    d.MarkChanged(static_cast<std::size_t>(d.IndexOf(sketch.id)));
    model.Rebuild(d);
    CHECK(d.Find(id)->status.state == FeatureState::Error);
    CHECK(model.Bodies().empty());
    sketch.suppressed = false;
    d.MarkChanged(static_cast<std::size_t>(d.IndexOf(sketch.id)));
    model.Rebuild(d);
    CheckSheet(model, 50 * kPi);
}
TEST_SUITE_END();
