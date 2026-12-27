#include "render/BodyPalette.h"

#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Pln.hxx>
#include <doctest.h>

using namespace bz;

TEST_CASE("Default presentation distinguishes sheets from solid bodies and mesh placeholders" * doctest::test_suite("fast")) {
    const TopoDS_Shape solid = BRepPrimAPI_MakeBox(2, 3, 4).Shape();
    const TopoDS_Face sheet = BRepBuilderAPI_MakeFace(gp_Pln(gp::XOY()), 0, 3, 0, 4).Face();
    TopoDS_Compound mixed;
    TopoDS_Face meshFace;   // no analytic surface: do not recolour it as a CAD sheet
    BRep_Builder builder;
    builder.MakeCompound(mixed);
    builder.Add(mixed, solid);
    builder.Add(mixed, sheet);
    builder.MakeFace(meshFace);

    render::ViewportColors c;
    c.body = Color::Hex(0x123456);
    c.edges = Color::Hex(0x654321);
    c.surface = Color::Hex(0x789ABC);
    c.surfaceEdges = Color::Hex(0xCBA987);
    for (const TopoDS_Shape& s : {solid, TopoDS_Shape(mixed), TopoDS_Shape(meshFace)}) {
        const auto result = render::ResolveBodyPalette(s, c, false, nullptr, false);
        CHECK(result.face == c.body);
        CHECK(result.edges == c.edges);
        CHECK(result.transparency == 0.0);
    }
    const auto result = render::ResolveBodyPalette(sheet, c, false, nullptr, false);
    CHECK(result.face == *c.surface);
    CHECK(result.edges == *c.surfaceEdges);
    CHECK(result.transparency == 0.0);

    c.surfaceEdges.reset();
    const auto partial = render::ResolveBodyPalette(sheet, c, false, nullptr, false);
    CHECK(partial.face == *c.surface);
    CHECK(partial.edges == c.edges);
    c.surface.reset();
    CHECK(render::ResolveBodyPalette(sheet, c, false, nullptr, false).face == c.body);
}

TEST_CASE("Assigned material and glass alpha take precedence over presentation defaults" * doctest::test_suite("fast")) {
    const TopoDS_Face sheet = BRepBuilderAPI_MakeFace(gp_Pln(gp::XOY()), 0, 2, 0, 1).Face();
    render::ViewportColors c;
    c.surface = Color::Hex(0x789ABC);
    c.surfaceEdges = Color::Hex(0xCBA987);
    doc::Appearance look;
    look.face = Color::Hex(0x214365, 0.25f);
    look.edges = Color::Hex(0xA1B2C3);
    look.finish = doc::Finish::Glass;
    const auto assigned = render::ResolveBodyPalette(sheet, c, false, &look, false);
    CHECK(assigned.face == look.face.WithAlpha(1.0f));
    CHECK(assigned.edges == look.edges);
    CHECK(assigned.transparency == doctest::Approx(0.75));
    const auto hovered = render::ResolveBodyPalette(sheet, c, true, &look, false);
    CHECK(hovered.face == c.hover);
    CHECK(hovered.edges == look.edges);
    CHECK(hovered.transparency == assigned.transparency);
    const auto transparent = render::ResolveBodyPalette(sheet, c, false, &look, true);
    CHECK(transparent.transparency == doctest::Approx(0.55));
    CHECK(render::ResolveBodyPalette(sheet, c, false, nullptr, true).transparency == doctest::Approx(0.55));
}
