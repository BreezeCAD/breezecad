#pragma once
// The quick model command projects the face's actual planar wires, not all
// edges of a body or an apparent silhouette.
#include "core/Expected.h"
#include "document/EdgeReference.h"
#include "kernel/occt/EdgeMatch.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>
#include <vector>

namespace bz::kernel::occt {

inline Expected<std::vector<doc::EdgeReference>> ProjectionBoundary(const TopoDS_Face& face, const TopoDS_Shape& body,
                                                                      bool includeHoles) {
    try {
        if (face.IsNull() || body.IsNull() || BRepAdaptor_Surface(face).GetType() != GeomAbs_Plane)
            return Error{"Контур поддерживается только для плоской грани — выберите отдельное ребро"};
        if (!BRepCheck_Analyzer(face).IsValid()) return Error{"Некорректная грань — контур не проецируется"};
        const TopoDS_Wire outer = BRepTools::OuterWire(face);
        if (outer.IsNull()) return Error{"Внешний контур грани не найден"};
        std::vector<doc::EdgeReference> out;
        TopTools_IndexedMapOfShape seen;
        for (TopExp_Explorer wires(face, TopAbs_WIRE); wires.More(); wires.Next()) {
            const TopoDS_Wire wire = TopoDS::Wire(wires.Current());
            if (!includeHoles && !wire.IsSame(outer)) continue;
            const auto before = out.size();
            for (TopExp_Explorer edges(wire, TopAbs_EDGE); edges.More(); edges.Next()) {
                const TopoDS_Edge edge = TopoDS::Edge(edges.Current());
                // A seam, singular edge or repeated edge is not a simple
                // planar boundary. Refuse rather than drop geometry.
                if (BRep_Tool::Degenerated(edge) || seen.Contains(edge))
                    return Error{"Контур содержит вырожденное или повторное ребро"};
                seen.Add(edge);
                out.push_back(DescribeEdge(edge, body));
                if (out.size() > 256) return Error{"В контуре больше 256 рёбер — выберите отдельные рёбра"};
            }
            if (before == out.size()) return Error{"Пустой контур грани"};
        }
        if (out.empty()) return Error{"Контур грани не найден"};
        return out;
    } catch (const Standard_Failure&) {
        return Error{"Не удалось получить контур грани"};
    }
}

} // namespace bz::kernel::occt
