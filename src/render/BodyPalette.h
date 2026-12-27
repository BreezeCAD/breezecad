#pragma once
// The render presentation only: an explicit document Look always wins over
// the user's default palette; hover colour and transparent view stay intact.
#include "render/Viewport.h"

#include <BRep_Tool.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>

namespace bz::render {

struct BodyPresentation {
    Color face, edges;
    double transparency;
};

inline BodyPresentation ResolveBodyPalette(const TopoDS_Shape& shape, const ViewportColors& c, bool hovered,
                                           const doc::Appearance* appearance, bool transparentDisplay) {
    // Don't walk the shape for the old/default style, explicit materials,
    // or a solid. STL mesh faces do not have an analytic surface.
    bool sheet = false;
    if (!appearance && (c.surface || c.surfaceEdges) && !TopExp_Explorer(shape, TopAbs_SOLID).More())
        for (TopExp_Explorer e(shape, TopAbs_FACE); e.More() && !sheet; e.Next())
            sheet = !BRep_Tool::Surface(TopoDS::Face(e.Current())).IsNull();
    const Color face = sheet ? c.surface.value_or(c.body) : c.body;
    const Color ink = sheet ? c.surfaceEdges.value_or(c.edges) : c.edges;
    return {hovered ? c.hover : appearance ? appearance->face.WithAlpha(1.0f) : face, appearance ? appearance->edges : ink,
            transparentDisplay ? 0.55 : appearance ? 1.0 - appearance->face.a : 0.0};
}

} // namespace bz::render
