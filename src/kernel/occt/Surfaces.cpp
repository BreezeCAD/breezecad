#include "kernel/occt/Surfaces.h"
#include "kernel/occt/SketchGeometry.h"

#include <BRepAlgoAPI_Check.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepBndLib.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <Bnd_Box.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS_Iterator.hxx>
#include <gp_Ax2.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Shell.hxx>
#include <gp_Vec.hxx>

#include <algorithm>
#include <cmath>
#include <format>

namespace bz::kernel::occt {
namespace {

constexpr double kMinimumThickness = 1e-3;

bool ExactSheet(const TopoDS_Shape& s) {
    if (s.IsNull() || (s.ShapeType() != TopAbs_FACE && s.ShapeType() != TopAbs_SHELL)) return false;
    bool any = false;
    for (TopExp_Explorer e(s, TopAbs_FACE); e.More(); e.Next()) {
        any = true;
        if (BRep_Tool::Surface(TopoDS::Face(e.Current())).IsNull()) return false;
    }
    return any && !TopExp_Explorer(s, TopAbs_SOLID).More() &&
           !BRep_Tool::IsClosed(s) && BRepCheck_Analyzer(s).IsValid();
}

/// The simple offset algorithm does not resolve intersections. Do not call
/// a syntactically valid but self-intersecting BRep a usable solid.
bool NoSelfInterference(const TopoDS_Shape& s) {
    BRepAlgoAPI_Check check(s, false, true);
    return check.IsValid();
}

Expected<TopoDS_Shape> ValidateOneSolid(const TopoDS_Shape& shape) {
    TopExp_Explorer solids(shape, TopAbs_SOLID);
    if (shape.IsNull() || !solids.More() || HasLooseSurface(shape))
        return Error{"Утолщение не создало замкнутое твёрдое тело"};
    TopoDS_Solid result = TopoDS::Solid(solids.Current());
    solids.Next();
    if (solids.More() || !BRepLib::OrientClosedSolid(result) || !BRepCheck_Analyzer(result).IsValid() ||
        !NoSelfInterference(result))
        return Error{"Утолщение создало некорректное или самопересекающееся тело"};
    for (TopExp_Explorer shells(result, TopAbs_SHELL); shells.More(); shells.Next())
        if (!BRep_Tool::IsClosed(shells.Current()))
            return Error{"Утолщение оставило открытые рёбра"};
    GProp_GProps v;
    BRepGProp::VolumeProperties(result, v, true);
    if (!std::isfinite(v.Mass()) || v.Mass() <= 1e-9)
        return Error{"Утолщение не создало положительного объёма"};
    return TopoDS_Shape(result);
}

} // namespace

bool HasLooseSurface(const TopoDS_Shape& shape) {
    if (shape.IsNull() || shape.ShapeType() == TopAbs_SOLID || shape.ShapeType() == TopAbs_COMPSOLID) return false;
    for (TopExp_Explorer e(shape, TopAbs_FACE, TopAbs_SOLID); e.More(); e.Next())
        if (!BRep_Tool::Surface(TopoDS::Face(e.Current())).IsNull()) return true;
    return false;
}

Expected<TopoDS_Wire> SurfaceProfile(const doc::SketchFeature& feature) {
    const auto& sketch = feature.sketch;
    const auto count = [](const auto& items) {
        return std::ranges::count_if(items, [](const auto& item) { return !item.construction; });
    };
    if (count(sketch.texts) > 0) return Error{"Текст не входит в профиль поверхности"};
    const auto expected = count(sketch.lines) + count(sketch.arcs) + count(sketch.circles) +
                          count(sketch.splines) + count(sketch.ellipses);
    const auto path = BuildPath(feature);
    if (!path) return path.GetError();
    std::ptrdiff_t edges = 0;
    for (TopExp_Explorer e(*path, TopAbs_EDGE); e.More(); e.Next()) ++edges;
    if (edges != expected)
        return Error{"Не все кривые эскиза вошли в профиль поверхности"};
    return *path;
}

Expected<TopoDS_Shape> MakeExtrudedSurface(const TopoDS_Wire& profile, Vec3 direction, double distance) {
    if (profile.IsNull() || !std::isfinite(distance) || std::abs(distance) < 1e-6 ||
        !std::isfinite(direction.Length()) || direction.Length() < 1e-8)
        return Error{"Для поверхности нужны профиль и ненулевая длина"};
    try {
        if (!BRepCheck_Analyzer(profile).IsValid() || !NoSelfInterference(profile))
            return Error{"Профиль поверхности содержит пересечения или ошибки"};
        const Vec3 v = direction.Normalized() * distance;
        BRepPrimAPI_MakePrism prism(profile, gp_Vec(v.x, v.y, v.z), true, true);
        prism.Build();
        if (!prism.IsDone() || !ExactSheet(prism.Shape()) || !NoSelfInterference(prism.Shape()))
            return Error{"Не удалось построить корректную незамкнутую поверхность"};
        return prism.Shape();
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка построения поверхности: {}", failure.GetMessageString())};
    }
}

Expected<TopoDS_Shape> ThickenSurface(const TopoDS_Shape& surface, double distance) {
    if (!std::isfinite(distance) || std::abs(distance) < kMinimumThickness)
        return Error{"Толщина поверхности должна быть не меньше 0,001 мм"};
    try {
        if (!ExactSheet(surface) || !NoSelfInterference(surface))
            return Error{"Для утолщения нужна корректная незамкнутая поверхность"};
        BRepOffsetAPI_MakeThickSolid offset;
        offset.MakeThickSolidBySimple(surface, distance);
        if (!offset.IsDone() || offset.Shape().IsNull())
            return Error{"Утолщение не строится: проверьте толщину и кривизну поверхности"};
        return ValidateOneSolid(offset.Shape());
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка утолщения поверхности: {}", failure.GetMessageString())};
    }
}

Expected<TopoDS_Shape> MakeLoftSurface(const std::vector<TopoDS_Wire>& sections, bool ruled) {
    if (sections.size() < 2) return Error{"Для лофта поверхности нужны минимум два сечения"};
    try {
        const bool closed = BRep_Tool::IsClosed(sections.front());
        BRepOffsetAPI_ThruSections loft(false, ruled, 1e-6);
        loft.CheckCompatibility(true);
        for (const auto& wire : sections) {
            if (wire.IsNull() || BRep_Tool::IsClosed(wire) != closed ||
                !BRepCheck_Analyzer(wire).IsValid() || !NoSelfInterference(wire))
                return Error{"Сечения должны быть корректными — все открытые или все замкнутые"};
            loft.AddWire(wire);
        }
        loft.Build();
        if (!loft.IsDone() || !ExactSheet(loft.Shape()) || !NoSelfInterference(loft.Shape()))
            return Error{"Не удалось построить корректную поверхность через эти сечения"};
        return loft.Shape();
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка лофта поверхности: {}", failure.GetMessageString())};
    }
}

Expected<TopoDS_Shape> FillPlanarSurface(const TopoDS_Wire& profile) {
    try {
        if (profile.IsNull() || !BRep_Tool::IsClosed(profile) ||
            !BRepCheck_Analyzer(profile).IsValid() || !NoSelfInterference(profile))
            return Error{"Для заполнения нужен один замкнутый плоский контур"};
        BRepBuilderAPI_MakeFace fill(profile, true);
        if (!fill.IsDone() || !ExactSheet(fill.Shape()) || !NoSelfInterference(fill.Shape()))
            return Error{"Не удалось заполнить этот плоский контур"};
        GProp_GProps area;
        BRepGProp::SurfaceProperties(fill.Shape(), area);
        if (!std::isfinite(area.Mass()) || area.Mass() <= 1e-9)
            return Error{"Заполнение не создало ненулевую площадь"};
        return fill.Shape();
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка заполнения поверхности: {}", failure.GetMessageString())};
    }
}

Expected<TopoDS_Shape> SewSurfacesToSolid(const std::vector<TopoDS_Shape>& sheets) {
    if (sheets.size() < 2) return Error{"Для сшивки нужны минимум две поверхности"};
    try {
        BRepBuilderAPI_Sewing sew(1e-6, true, true, true, false);
        double totalArea = 0;
        for (const auto& sheet : sheets) {
            if (!ExactSheet(sheet) || !NoSelfInterference(sheet))
                return Error{"Сшивка принимает только корректные незамкнутые поверхности"};
            GProp_GProps area;
            BRepGProp::SurfaceProperties(sheet, area);
            totalArea += area.Mass();
            sew.Add(sheet);
        }
        sew.Perform();
        const auto shape = sew.SewedShape();
        if (shape.IsNull() || shape.ShapeType() != TopAbs_SHELL || sew.NbFreeEdges() != 0 ||
            sew.NbMultipleEdges() != 0 || sew.NbDeletedFaces() != 0 || !BRep_Tool::IsClosed(shape))
            return Error{"Сшивка не образовала одну замкнутую оболочку без открытых и кратных рёбер"};
        GProp_GProps area;
        BRepGProp::SurfaceProperties(shape, area);
        if (!std::isfinite(totalArea) || std::abs(area.Mass() - totalArea) > std::max(1e-6, totalArea * 1e-6))
            return Error{"Сшивка изменила площадь исходных поверхностей"};
        BRepBuilderAPI_MakeSolid solid(TopoDS::Shell(shape));
        if (!solid.IsDone()) return Error{"Сшивка не создала твёрдое тело"};
        auto checked = ValidateOneSolid(solid.Shape());
        if (!checked) return Error{"Сшивка создала некорректное твёрдое тело"};
        return checked;
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка сшивки поверхностей: {}", failure.GetMessageString())};
    }
}

Expected<TopoDS_Shape> TrimSurfaceByPlane(const TopoDS_Shape& sheet, const Frame& plane, bool keepFront) {
    try {
        if (!ExactSheet(sheet) || !NoSelfInterference(sheet))
            return Error{"Для обрезки нужна корректная незамкнутая поверхность"};
        Bnd_Box box;
        BRepBndLib::Add(sheet, box);
        if (box.IsVoid() || box.IsOpen()) return Error{"Не удалось определить границы поверхности"};
        double x0, y0, z0, x1, y1, z1;
        box.Get(x0,y0,z0,x1,y1,z1);
        double reach = 0;
        for (double x : {x0,x1})
            for (double y : {y0,y1})
                for (double z : {z0,z1}) reach = std::max(reach, (Vec3{x,y,z}-plane.origin).Length());
        const double size = 2 * reach + 10.0;
        if (!std::isfinite(size)) return Error{"Не удалось определить границы поверхности"};
        const gp_Dir n(plane.normal.x, plane.normal.y, plane.normal.z);
        const gp_Dir x(plane.xDir.x, plane.xDir.y, plane.xDir.z);
        const auto half = [&](bool front) -> Expected<TopoDS_Shape> {
            const Vec3 base = plane.origin - plane.xDir * (size / 2) - plane.YDir() * (size / 2) +
                              plane.normal * (front ? 0.0 : -size);
            const auto block = BRepPrimAPI_MakeBox(gp_Ax2(gp_Pnt(base.x,base.y,base.z),n,x),size,size,size).Shape();
            BRepAlgoAPI_Common common;
            TopTools_ListOfShape args, tools;
            args.Append(sheet);
            tools.Append(block);
            common.SetArguments(args);
            common.SetTools(tools);
            common.SetNonDestructive(true);
            common.Build();
            if (!common.IsDone() || common.Shape().IsNull())
                return Error{"Обрезка поверхности не строится"};
            auto result = common.Shape();
            // The common operation may add a compound wrapper. Refuse
            // disconnected pieces or a stray wire rather than discarding them.
            while (result.ShapeType() == TopAbs_COMPOUND) {
                TopoDS_Iterator it(result);
                if (!it.More()) return Error{"Плоскость не разделила поверхность"};
                const auto child = it.Value();
                it.Next();
                if (it.More()) return Error{"Обрезка разделила поверхность на несколько участков"};
                result = child;
            }
            if (!ExactSheet(result) || !NoSelfInterference(result))
                return Error{"Обрезка создала некорректную поверхность"};
            return result;
        };
        auto kept = half(keepFront);
        if (!kept) return kept.GetError();
        auto removed = half(!keepFront);
        if (!removed) return removed.GetError();
        GProp_GProps src, a, b;
        BRepGProp::SurfaceProperties(sheet, src);
        BRepGProp::SurfaceProperties(*kept, a);
        BRepGProp::SurfaceProperties(*removed, b);
        const double tolerance = std::max(1e-6, src.Mass() * 1e-6);
        if (!std::isfinite(src.Mass()) || !std::isfinite(a.Mass()) || !std::isfinite(b.Mass()) ||
            a.Mass() <= tolerance || b.Mass() <= tolerance || std::abs(a.Mass()+b.Mass()-src.Mass()) > tolerance)
            return Error{"Плоскость не разделила площадь поверхности надёжно"};
        return *kept;
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка обрезки поверхности: {}", failure.GetMessageString())};
    }
}

} // namespace bz::kernel::occt
