#include "kernel/Model.h"
#include <gp_Pnt.hxx>

#include <Standard_Version.hxx>

#include "core/FaultGuard.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Monitor.h"
#include "document/CoilFeature.h"
#include "document/SectionFeature.h"
#include "document/EdgeFeature.h"
#include "document/HoleFeature.h"
#include "document/ExtrudeFeature.h"
#include "document/Recompute.h"
#include "document/RevolveFeature.h"
#include "document/LoftFeature.h"
#include "document/Origin.h"
#include "document/PatternFeature.h"
#include "document/SketchFeature.h"
#include "document/SweepFeature.h"
#include "document/SheetMetalFeature.h"
#include "document/ShellFeature.h"
#include "document/SurfaceFeature.h"
#include "document/ImportFeature.h"
#include "kernel/occt/Import.h"
#include "document/ThreadFeature.h"
#include "document/WorkAxisFeature.h"
#include "document/WorkPointFeature.h"
#include "document/WorkPlaneFeature.h"
#include "kernel/occt/Coil.h"
#include "kernel/occt/Section.h"
#include "kernel/occt/EdgeMatch.h"
#include "kernel/occt/SketchSource.h"
#include "kernel/occt/Extrude.h"
#include "kernel/occt/FaceMatch.h"
#include "kernel/occt/Fillet.h"
#include "kernel/occt/Points.h"
#include "kernel/occt/SheetMetal.h"
#include "kernel/occt/Shell.h"
#include "kernel/occt/Surfaces.h"
#include "kernel/occt/Hole.h"
#include "kernel/occt/Loft.h"
#include "kernel/occt/ModelImpl.h"
#include "kernel/occt/Project.h"
#include "kernel/occt/Revolve.h"
#include "kernel/ProjectionSources.h"
#include "kernel/occt/Sweep.h"
#include "kernel/occt/Thread.h"

#include <BOPAlgo_Options.hxx>
#include <TopoDS.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <IntCurvesFace_ShapeIntersector.hxx>
#include <gp_Lin.hxx>
#include <TopExp_Explorer.hxx>
#include <BRep_Tool.hxx>
#include <TopExp.hxx>
#include <TopoDS_Vertex.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <TopoDS_Compound.hxx>
#include <BRep_Builder.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepGProp.hxx>
#include <BRepTools.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <Message.hxx>
#include <Standard_Failure.hxx>
#include <Message_Messenger.hxx>
#include <Message_Printer.hxx>
#include <unordered_map>
#include <unordered_set>
#include <format>
#include <gp_Ax1.hxx>
#include <gp_Ax2.hxx>
#include <gp_Ax3.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <mutex>

namespace bz::kernel {
namespace {

using doc::FeatureState;

/// A surface or even a closed shell without a solid has no material. In
/// placed components (a mixed compound), do not integrate its loose faces.
void MaterialVolume(const Body& body, GProp_GProps& out) {
    if (!body.HasSurface()) {
        BRepGProp::VolumeProperties(body.shape, out);
        return;
    }
    for (TopExp_Explorer e(body.shape, TopAbs_SOLID); e.More(); e.Next()) {
        GProp_GProps solid;
        BRepGProp::VolumeProperties(e.Current(), solid, true);
        out.Add(solid);
    }
}

/// Length that surely crosses every body, for "through all".
double ThroughAllLength(const std::vector<Body>& bodies, const Frame& frame) {
    Bnd_Box box;
    for (const Body& b : bodies) if (b.IsSolidTarget()) BRepBndLib::Add(b.shape, box);
    if (box.IsVoid()) return 1000.0;
    const double diagonal = std::sqrt(box.SquareExtent());
    double xmin, ymin, zmin, xmax, ymax, zmax;
    box.Get(xmin, ymin, zmin, xmax, ymax, zmax);
    const Vec3 center{(xmin + xmax) / 2, (ymin + ymax) / 2, (zmin + zmax) / 2};
    return 2.0 * (diagonal + (center - frame.origin).Length()) + 1.0;
}

std::string NextBodyName(const std::vector<Body>& bodies) {
    int largest = 0;
    for (const Body& b : bodies) {
        const std::string prefix = "Тело";
        if (b.name.rfind(prefix, 0) == 0) largest = std::max(largest, std::atoi(b.name.c_str() + prefix.size()));
    }
    return std::format("Тело{}", largest + 1);
}

/// Whether `tool` shares material with `body` — or, with `touching`, also
/// just meets it (a boss standing on a face). Boxes first: most bodies of a
/// part are far from the tool and need no boolean.
bool Meets(const TopoDS_Shape& body, const TopoDS_Shape& tool, bool touching) {
    Bnd_Box a, b;
    BRepBndLib::Add(body, a);
    BRepBndLib::Add(tool, b);
    if (a.IsVoid() || b.IsVoid()) return false;
    a.Enlarge(1e-4);
    if (a.IsOut(b)) return false;
    try {
        BRepAlgoAPI_Common common(body, tool);
        if (common.IsDone()) {
            GProp_GProps props;
            BRepGProp::VolumeProperties(common.Shape(), props);
            if (props.Mass() > 1e-6) return true;
        }
        if (!touching) return false;
        // Touching: fused, they make fewer pieces than apart. (Not by the
        // distance between them: BRepExtrema_DistShapeShape between solids
        // crashes in OCCT 8, see FaceMatch.cpp.)
        const auto pieces = [](const TopoDS_Shape& s) {
            int n = 0;
            for (TopExp_Explorer e(s, TopAbs_SOLID); e.More(); e.Next()) ++n;
            return n;
        };
        BRepAlgoAPI_Fuse fuse(body, tool);
        return fuse.IsDone() && !fuse.Shape().IsNull() && pieces(fuse.Shape()) < pieces(body) + pieces(tool);
    } catch (const Standard_Failure&) {
        return false;
    }
}

/// Indices of the bodies `tool` acts on (see Meets), in body order.
std::vector<std::size_t> BodiesMet(const std::vector<Body>& bodies, const TopoDS_Shape& tool, bool touching) {
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < bodies.size(); ++i)
        if (bodies[i].IsSolidTarget() && Meets(bodies[i].shape, tool, touching)) out.push_back(i);
    return out;
}

/// The most recent body an operation on solids can change (not a mesh).
Body* LastSolid(std::vector<Body>& bodies) {
    for (auto it = bodies.rbegin(); it != bodies.rend(); ++it)
        if (it->IsSolidTarget()) return &*it;
    return nullptr;
}
const Body* LastSolid(const std::vector<Body>& bodies) { return LastSolid(const_cast<std::vector<Body>&>(bodies)); }

/// `n` points spread evenly (by length) along the polyline `points`; the
/// same points when there are `n` of them already.
std::vector<Vec2> ResampleAlong(const std::vector<Vec2>& points, std::size_t n) {
    if (points.size() == n || n < 2) return points;
    std::vector<double> run{0.0};
    for (std::size_t i = 1; i < points.size(); ++i) run.push_back(run.back() + (points[i] - points[i - 1]).Length());
    std::vector<Vec2> out;
    std::size_t k = 1;
    for (std::size_t i = 0; i < n; ++i) {
        const double s = run.back() * static_cast<double>(i) / static_cast<double>(n - 1);
        while (k + 1 < run.size() && run[k] < s) ++k;
        const double span = run[k] - run[k - 1];
        const double t = span > 0 ? std::clamp((s - run[k - 1]) / span, 0.0, 1.0) : 0.0;
        out.push_back(points[k - 1] + (points[k] - points[k - 1]) * t);
    }
    out.front() = points.front();
    out.back() = points.back();
    return out;
}

/// Every exact body of the part as one shape (meshes left out): what a
/// projected edge or face is looked for on. Only the most recent body was
/// searched — an edge of any other body of a multi-body part was «lost» on
/// the next rebuild, or worse, swapped for a look-alike edge of the last one.
TopoDS_Shape AllExactBodies(const std::vector<Body>& bodies, bool includeSurfaces) {
    const Body* only = nullptr;
    int count = 0;
    for (const Body& b : bodies)
        if (!b.mesh && (includeSurfaces || b.IsSolidTarget()) && !b.shape.IsNull()) {
            only = &b;
            ++count;
        }
    if (count == 0) return {};
    if (count == 1) return only->shape;
    TopoDS_Compound all;
    BRep_Builder builder;
    builder.MakeCompound(all);
    for (const Body& b : bodies)
        if (!b.mesh && (includeSurfaces || b.IsSolidTarget()) && !b.shape.IsNull()) builder.Add(all, b.shape);
    return all;
}

/// Maximum distance from the sketch plane to the end of the extrusion.
std::optional<double> MeasureExtrusionDepth(const doc::ExtrudeFeature& extrusion, const TopoDS_Shape& tool,
                                            const std::vector<Body>& bodies, const Frame& frame) {
    try {
        TopoDS_Shape measured = tool;
        if (extrusion.extent == doc::ExtentType::ThroughAll) {
            const TopoDS_Shape material = AllExactBodies(bodies, false);
            if (material.IsNull()) return std::nullopt;
            const auto overlap = occt::ApplyBoolean(material, tool, doc::BooleanOp::Intersect);
            if (!overlap) return std::nullopt;
            measured = *overlap;
        }
        gp_Trsf toSketch;
        toSketch.SetTransformation(gp_Ax3(gp_Pnt(frame.origin.x, frame.origin.y, frame.origin.z),
                                          gp_Dir(frame.normal.x, frame.normal.y, frame.normal.z)));
        Bnd_Box bounds;
        BRepBndLib::AddOptimal(measured.Moved(TopLoc_Location(toSketch)), bounds, false, false);
        if (bounds.IsVoid()) return std::nullopt;
        return std::max(std::abs(bounds.CornerMin().Z()), std::abs(bounds.CornerMax().Z()));
    } catch (const Standard_Failure&) {
        return std::nullopt;
    }
}

/// The last step of every operation that makes a solid: keep it as a new
/// body, or join, cut or intersect it with the bodies it reaches. A join
/// merges every body it touches into the first of them; a cut and an
/// intersection change every body they cross. A tool that reaches no body
/// is reported: a cut that misses is a warning (nothing changed), a join
/// goes to the most recent body as a separate piece. The solid is also kept
/// as the operation's tool for patterns and mirrors.
/// The warning for a strip a hair wide left by an operation (FindNewSliver).
std::string SliverMessage(const Vec3& at) {
    return std::format("Операция оставила полоску тоньше 0,05 мм у точки ({:.2f}; {:.2f}; {:.2f}): две поверхности почти совпадают, "
                       "но не точно. Такая полоска видна линией и не даёт скруглить рёбра рядом — задайте эти размеры одним выражением "
                       "(совпадут точно) или разнесите их хотя бы на 0,05 мм",
                       at.x, at.y, at.z);
}

void CombineSolid(ObjectId id, doc::BooleanOp op, const TopoDS_Shape& tool, Model::Impl& impl, std::vector<Body>& bodies,
                  doc::FeatureStatus& status) {
    // A new body copied by a pattern joins the body it started.
    if (op != doc::BooleanOp::Intersect) impl.tools[id] = {tool, op == doc::BooleanOp::Cut ? doc::BooleanOp::Cut : doc::BooleanOp::Join, {}};
    else impl.intersections[id] = tool;   // the panel's preview ghost

    if (op == doc::BooleanOp::NewBody || !LastSolid(bodies)) {
        if (op == doc::BooleanOp::Cut || op == doc::BooleanOp::Intersect) {
            status = {FeatureState::Error, "Нет тела, к которому применить операцию"};
            return;
        }
        bodies.push_back({id, NextBodyName(bodies), tool});
        status = {FeatureState::Ok, {}};
        return;
    }
    if (op == doc::BooleanOp::Cut) {
        // Every body whose box the tool reaches is cut; the cut itself says
        // whether it reached the material (no intersection of the two first,
        // as Meets does: on a body with hundreds of faces — a «Пружина» cut
        // into it — that doubled the time of every cut after it).
        Bnd_Box toolBox;
        BRepBndLib::Add(tool, toolBox);
        bool reached = false, partial = false;
        std::optional<Vec3> sliver;
        for (Body& body : bodies) {
            if (!body.IsSolidTarget()) continue;   // a mesh or sheet stays as a reference
            Bnd_Box box;
            BRepBndLib::Add(body.shape, box);
            if (box.IsVoid() || toolBox.IsVoid()) continue;
            box.Enlarge(1e-4);
            if (box.IsOut(toolBox)) continue;
            occt::BooleanNote note;
            Expected<TopoDS_Shape> result = occt::ApplyBoolean(body.shape, tool, op, &note);
            if (!result) {
                status = {FeatureState::Error, std::format("«{}»: {}", body.name, result.GetError().message)};
                return;
            }
            if (!note.touched && !note.partial) continue;
            if (!sliver) sliver = occt::FindNewSliver(body.shape, *result, tool);
            body.shape = *result;
            reached = true;
            partial = partial || note.partial;
        }
        if (!reached) status = {FeatureState::Warning, "Вырез не задел ни одного тела — ничего не изменилось"};
        else if (partial)
            status = {FeatureState::Warning,
                      "Вырез получился частичным: профиль касается поверхности тела — сдвиньте его на 0,01–0,05 мм внутрь или наружу"};
        else if (sliver) status = {FeatureState::Warning, SliverMessage(*sliver)};
        else status = {FeatureState::Ok, {}};
        return;
    }
    const std::vector<std::size_t> met = BodiesMet(bodies, tool, op == doc::BooleanOp::Join);
    if (met.empty()) {
        if (op == doc::BooleanOp::Intersect) {
            status = {FeatureState::Error, "Пересечение пустое: ни одно тело не перекрывается с операцией"};
            return;
        }
        Body& last = *LastSolid(bodies);
        Expected<TopoDS_Shape> result = occt::ApplyBoolean(last.shape, tool, op);
        if (!result) {
            status = {FeatureState::Error, result.GetError().message};
            return;
        }
        last.shape = *result;
        status = {FeatureState::Warning,
                  std::format("Не касается ни одного тела: добавлено к «{}» отдельным куском", last.name)};
        return;
    }
    if (op == doc::BooleanOp::Join) {
        // Every touched body and the tool become the first touched body.
        std::vector<TopoDS_Shape> tools{tool};
        for (std::size_t k = 1; k < met.size(); ++k) tools.push_back(bodies[met[k]].shape);
        Expected<TopoDS_Shape> result = occt::ApplyBoolean(bodies[met.front()].shape, tools, op);
        if (!result) {
            status = {FeatureState::Error, result.GetError().message};
            return;
        }
        // A join that added nothing (its material is all inside the body
        // already) is said so, as a cut that missed is: "ok" hid a wrong
        // direction or a wrong sketch.
        const auto volumeOf = [](const TopoDS_Shape& shape) {
            GProp_GProps props;
            BRepGProp::VolumeProperties(shape, props);
            return props.Mass();
        };
        double before = 0;
        for (std::size_t k : met) before += volumeOf(bodies[k].shape);
        const bool added = volumeOf(*result) > before + std::max(1e-6, before * 1e-9);
        const std::optional<Vec3> sliver = occt::FindNewSliver(bodies[met.front()].shape, *result, tool);
        bodies[met.front()].shape = *result;
        for (std::size_t k = met.size(); k-- > 1;) bodies.erase(bodies.begin() + static_cast<std::ptrdiff_t>(met[k]));
        if ((added || met.size() > 1) && sliver) status = {FeatureState::Warning, SliverMessage(*sliver)};
        else if (added || met.size() > 1) status = {FeatureState::Ok, {}};
        else
            status = {FeatureState::Warning,
                      "Добавление ничего не изменило: материал операции целиком внутри тела — проверьте направление и эскиз"};
        return;
    }
    for (std::size_t i : met) {   // an intersection
        Expected<TopoDS_Shape> result = occt::ApplyBoolean(bodies[i].shape, tool, op);
        if (!result) {
            status = {FeatureState::Error, std::format("«{}»: {}", bodies[i].name, result.GetError().message)};
            return;
        }
        bodies[i].shape = *result;
    }
    status = {FeatureState::Ok, {}};
}

/// The whole open or closed sketch chain translated into a zero-thickness
/// BRep sheet. Deliberately separate from CombineSolid and its copy tools.
void ApplySurfaceExtrude(doc::SurfaceExtrudeFeature& f, std::vector<Body>& bodies, const doc::Document& doc) {
    const int sourceIndex = doc.IndexOf(f.sketch);
    const auto* sketch = doc.FindAs<doc::SketchFeature>(f.sketch);
    if (!sketch || sourceIndex < 0 || sourceIndex >= doc.IndexOf(f.id) || sketch->status.state != FeatureState::Ok) {
        f.status = {FeatureState::Error, "Профиль поверхности не найден или содержит ошибки"};
        return;
    }
    if (f.distance.HasError() || !std::isfinite(f.distance.value) || f.distance.value <= 0.0) {
        f.status = {FeatureState::Error, f.distance.HasError() ? f.distance.error : "Длина поверхности должна быть положительной"};
        return;
    }
    const auto profile = occt::SurfaceProfile(*sketch);
    if (!profile) {
        f.status = {FeatureState::Error, profile.GetError().message};
        return;
    }
    const auto surface = occt::MakeExtrudedSurface(*profile, sketch->placement.frame.normal,
                                                    f.reversed ? -f.distance.value : f.distance.value);
    if (!surface) {
        f.status = {FeatureState::Error, surface.GetError().message};
        return;
    }
    bodies.push_back({f.id, f.name, *surface, false, true});
    f.status = {FeatureState::Ok, {}};
}

/// Consumes the unique referenced sheet only after a real valid solid is
/// built. The preceding feature state still owns the original sheet for
/// editing, suppression and undo.
void ApplySurfaceThicken(doc::SurfaceThickenFeature& f, Model::Impl& impl, std::vector<Body>& bodies) {
    if (f.thickness.HasError() || !std::isfinite(f.thickness.value) || f.thickness.value <= 0.0) {
        f.status = {FeatureState::Error, f.thickness.HasError() ? f.thickness.error : "Толщина поверхности должна быть положительной"};
        return;
    }
    const auto match = [&](const Body& b) { return b.id == f.surface && b.surface; };
    const auto target = std::ranges::find_if(bodies, match);
    if (target == bodies.end() || std::ranges::count_if(bodies, match) != 1) {
        f.status = {FeatureState::Error, "Укажите одну существующую незамкнутую поверхность"};
        return;
    }
    const auto solid = occt::ThickenSurface(target->shape, f.reversed ? -f.thickness.value : f.thickness.value);
    if (!solid) {
        f.status = {FeatureState::Error, solid.GetError().message};
        return;
    }
    bodies.erase(target);
    CombineSolid(f.id, doc::BooleanOp::NewBody, *solid, impl, bodies, f.status);
}

Expected<TopoDS_Wire> PreviousSurfaceProfile(const doc::Document& doc, ObjectId id, ObjectId current) {
    const auto* sketch = doc.FindAs<doc::SketchFeature>(id);
    const int index = doc.IndexOf(id);
    if (!sketch || index < 0 || index >= doc.IndexOf(current) || sketch->status.state != FeatureState::Ok)
        return Error{"Профиль поверхности не найден или содержит ошибки"};
    return occt::SurfaceProfile(*sketch);
}

void ApplySurfaceLoft(doc::SurfaceLoftFeature& f, std::vector<Body>& bodies, const doc::Document& doc) {
    std::vector<TopoDS_Wire> sections;
    std::unordered_set<ObjectId> seen;
    for (ObjectId id : f.sections) {
        if (!seen.insert(id).second) {
            f.status = {FeatureState::Error, "Сечения поверхности не должны повторяться"};
            return;
        }
        auto p = PreviousSurfaceProfile(doc, id, f.id);
        if (!p) {
            f.status = {FeatureState::Error, p.GetError().message};
            return;
        }
        sections.push_back(*p);
    }
    const auto surface = occt::MakeLoftSurface(sections, f.ruled);
    if (!surface) {
        f.status = {FeatureState::Error, surface.GetError().message};
        return;
    }
    bodies.push_back({f.id, f.name, *surface, false, true});
    f.status = {FeatureState::Ok, {}};
}

void ApplySurfaceFill(doc::SurfaceFillFeature& f, std::vector<Body>& bodies, const doc::Document& doc) {
    const auto profile = PreviousSurfaceProfile(doc, f.sketch, f.id);
    if (!profile) {
        f.status = {FeatureState::Error, profile.GetError().message};
        return;
    }
    const auto surface = occt::FillPlanarSurface(*profile);
    if (!surface) {
        f.status = {FeatureState::Error, surface.GetError().message};
        return;
    }
    bodies.push_back({f.id, f.name, *surface, false, true});
    f.status = {FeatureState::Ok, {}};
}

void ApplySurfaceSew(doc::SurfaceSewFeature& f, Model::Impl& impl, std::vector<Body>& bodies) {
    std::vector<TopoDS_Shape> sheets;
    std::unordered_set<ObjectId> seen;
    for (ObjectId id : f.surfaces) {
        const auto match = [&](const Body& b) { return b.id == id && b.surface; };
        const auto it = std::ranges::find_if(bodies, match);
        if (!seen.insert(id).second || it == bodies.end() || std::ranges::count_if(bodies, match) != 1) {
            f.status = {FeatureState::Error, "Укажите разные существующие незамкнутые поверхности"};
            return;
        }
        sheets.push_back(it->shape);
    }
    const auto solid = occt::SewSurfacesToSolid(sheets);
    if (!solid) {
        f.status = {FeatureState::Error, solid.GetError().message};
        return;
    }
    std::erase_if(bodies, [&](const Body& b) { return b.surface && seen.contains(b.id); });
    CombineSolid(f.id, doc::BooleanOp::NewBody, *solid, impl, bodies, f.status);
}

/// A loft through the sections' outlines, then combined like any solid.
void ApplyLoft(doc::LoftFeature& f, Model::Impl& impl, std::vector<Body>& bodies, const doc::Document& doc) {
    if (f.sections.size() < 2) {
        f.status = {FeatureState::Error, "Выберите хотя бы два эскиза-сечения"};
        return;
    }
    const bool guided = !f.guides.empty();
    if (guided && f.ruled) {
        f.status = {FeatureState::Error, "Для лофта с направляющими выберите плавные переходы"};
        return;
    }
    std::vector<ObjectId> used;
    std::vector<TopoDS_Wire> outlines;
    for (ObjectId id : f.sections) {
        if (guided && std::ranges::find(used, id) != used.end()) {
            f.status = {FeatureState::Error, "Сечения и направляющие не должны повторяться"};
            return;
        }
        used.push_back(id);
        const auto* sketch = doc.FindAs<doc::SketchFeature>(id);
        const auto profile = impl.sketches.find(id);
        if (!sketch || profile == impl.sketches.end() || sketch->status.state == FeatureState::Error ||
            (guided && (sketch->suppressed || sketch->status.state != FeatureState::Ok ||
                        doc.IndexOf(id) >= doc.IndexOf(f.id)))) {
            f.status = {FeatureState::Error, "Сечение лофта не найдено или содержит ошибки"};
            return;
        }
        const std::vector<TopoDS_Face> faces = occt::SelectFaces(profile->second, {});
        if (faces.size() != 1) {
            f.status = {FeatureState::Error, std::format("В «{}» должен быть ровно один замкнутый контур", sketch->name)};
            return;
        }
        if (guided) {
            TopExp_Explorer wires(faces.front(), TopAbs_WIRE);
            if (!wires.More()) {
                f.status = {FeatureState::Error, "Сечение лофта не содержит контура"};
                return;
            }
            wires.Next();
            if (wires.More()) {
                f.status = {FeatureState::Error, "Лофт с направляющими пока не поддерживает внутренние контуры"};
                return;
            }
        }
        outlines.push_back(BRepTools::OuterWire(faces.front()));
    }
    std::vector<TopoDS_Wire> rails;
    for (ObjectId id : f.guides) {
        if (std::ranges::find(used, id) != used.end()) {
            f.status = {FeatureState::Error, "Сечения и направляющие не должны повторяться"};
            return;
        }
        used.push_back(id);
        const auto* sk = doc.FindAs<doc::SketchFeature>(id);
        if (!sk || sk->suppressed || sk->status.state != FeatureState::Ok ||
            !impl.sketches.contains(id) || doc.IndexOf(id) >= doc.IndexOf(f.id)) {
            f.status = {FeatureState::Error, "Направляющая лофта не найдена или содержит ошибки"};
            return;
        }
        // BuildPath intentionally ignores degenerate/text geometry in general.
        // Guided loft must never quietly discard a second active entity.
        const auto active = [](const auto& entity) { return !entity.construction; };
        const auto& geo = sk->sketch;
        if (std::ranges::count_if(geo.lines, active) + std::ranges::count_if(geo.arcs, active) +
            std::ranges::count_if(geo.splines, active) != 1 ||
            std::ranges::any_of(geo.circles, active) || std::ranges::any_of(geo.ellipses, active) ||
            std::ranges::any_of(geo.texts, active)) {
            f.status = {FeatureState::Error, "В направляющей лофта должна быть одна открытая кривая"};
            return;
        }
        auto path = occt::BuildPath(*sk);
        if (!path) {
            f.status = {FeatureState::Error, path.GetError().message};
            return;
        }
        rails.push_back(*path);
    }
    Expected<TopoDS_Shape> solid = guided ? occt::MakeGuidedLoft(outlines, rails) : occt::MakeLoft(outlines, f.ruled);
    if (!solid) {
        f.status = {FeatureState::Error, solid.GetError().message};
        return;
    }
    CombineSolid(f.id, f.operation, *solid, impl, bodies, f.status);
}

/// Common path of every sketch-to-solid operation: check the sketch, build
/// the tool solid from the chosen regions with `makeTool`, then add it as a
/// new body or combine it with the most recent body.
template <class MakeTool>
void ApplySketchSolid(const doc::SketchSolidFeature& f, Model::Impl& impl, std::vector<Body>& bodies,
                      doc::FeatureStatus& status, const doc::Document& doc, MakeTool makeTool, const Parameter* output = nullptr) {
    const auto* sketch = doc.FindAs<doc::SketchFeature>(f.sketch);
    const auto profile = impl.sketches.find(f.sketch);
    if (!sketch || profile == impl.sketches.end()) {
        status = {FeatureState::Error, "Эскиз операции не найден"};
        return;
    }
    if (sketch->status.state == FeatureState::Error || sketch->status.state == FeatureState::NotComputed) {
        status = {FeatureState::Error, "Эскиз операции содержит ошибки"};
        return;
    }
    for (const Parameter* p : f.Parameters())
        if (p != output && p->HasError()) {
            status = {FeatureState::Error, p->error};
            return;
        }

    const std::vector<TopoDS_Face> faces = occt::SelectFaces(profile->second, f.profiles);
    if (faces.empty() && !f.profiles.automatic && !profile->second.faces.empty()) {
        status = {FeatureState::Error, "Щёлкните замкнутый контур эскиза, который использовать"};
        return;
    }
    auto _t0 = std::chrono::steady_clock::now();
    Expected<TopoDS_Shape> tool = makeTool(faces, *sketch, profile->second.frame);
    log::Info("TOOL {}: {:.0f} ms", f.name, std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-_t0).count());
    if (!tool) {
        status = {FeatureState::Error, tool.GetError().message};
        return;
    }
    auto _t1 = std::chrono::steady_clock::now();
    CombineSolid(f.id, f.operation, *tool, impl, bodies, status);
    log::Info("COMBINE {}: {:.0f} ms", f.name, std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-_t1).count());
}

/// Distance from `p` to `shape`, mm (1e300 when it cannot be measured).
double DistanceTo(const TopoDS_Shape& shape, const Vec3& p) {
    const TopoDS_Vertex probe = BRepBuilderAPI_MakeVertex(gp_Pnt(p.x, p.y, p.z));
    BRepExtrema_DistShapeShape distance(probe, shape);
    return distance.IsDone() && distance.NbSolution() > 0 ? distance.Value() : 1e300;
}

/// How far the face `ref` found on `body` is from where it was picked: the
/// body that has the face is the one where it is nearest (a face with the
/// same normal is found on any body — the matching follows model changes).
double FaceMiss(const TopoDS_Shape& body, const doc::FaceReference& ref) {
    const auto face = ref.curved ? occt::ResolveAnyFace(body, ref) : occt::ResolveFace(body, ref);
    return face ? DistanceTo(*face, ref.point) : 1e300;
}

/// Fillet and chamfer: find the referenced edges on the body that has them
/// and modify it. Edges that no longer exist are reported, not fatal while
/// at least one is still there.
template <class MakeShape>
void ApplyEdgeFeature(const doc::EdgeFeature& f, std::vector<Body>& bodies, doc::FeatureStatus& status, MakeShape make) {
    if (!LastSolid(bodies)) {
        status = {FeatureState::Error, "Нет тела, к которому применить операцию"};
        return;
    }
    for (const Parameter* p : f.Parameters())
        if (p->HasError()) {
            status = {FeatureState::Error, p->error};
            return;
        }
    // The body that has the most of the edges, and of those the one where
    // they are nearest where they were picked (the most recent on a tie).
    Body* target = LastSolid(bodies);
    std::vector<TopoDS_Edge> edges;
    std::vector<std::size_t> kept;   // index in f.edges of each found edge
    std::vector<bool> ambiguous;
    bool targetHasAmbiguousEdges = false;
    double bestMiss = 1e300;
    for (auto it = bodies.rbegin(); it != bodies.rend(); ++it) {
        if (!it->IsSolidTarget()) continue;
        std::vector<TopoDS_Edge> found;
        std::vector<std::size_t> which;
        double miss = 0;
        // A signature has neither edge length nor body ID. Prefer an unchanged
        // edge only on a single body, preserving the existing choice across bodies.
        const auto resolved = occt::ResolveEdges(f.edges, it->shape, &ambiguous, nullptr, bodies.size() == 1);
        for (std::size_t k = 0; k < resolved.size(); ++k)
            if (resolved[k]) {
                found.push_back(*resolved[k]);
                which.push_back(k);
                miss += DistanceTo(*resolved[k], f.edges[k].middle);
            }
        if (found.empty()) continue;
        if (found.size() > edges.size() || (found.size() == edges.size() && miss < bestMiss - 1e-6)) {
            edges = std::move(found);
            kept = std::move(which);
            bestMiss = miss;
            target = &*it;
            targetHasAmbiguousEdges = std::ranges::any_of(ambiguous, [](bool flag) { return flag; });
        }
    }
    const std::size_t lost = f.edges.size() - edges.size();
    if (edges.empty() && !f.edges.empty()) {
        status = {FeatureState::Error, "Рёбра операции не найдены: модель изменилась слишком сильно"};
        return;
    }
    // Молчаливый перескок на похожее ребро запрещён: ссылка, разрешившаяся
    // неоднозначно, — ошибка, а не ближайший кандидат (FreeCAD берёт уехавшую
    // ссылку только при единственном совпадении).
    if (targetHasAmbiguousEdges) {
        status = {FeatureState::Error, "Ребро не найдено однозначно: выберите заново"};
        return;
    }
    std::string partly;
    Expected<TopoDS_Shape> result = make(target->shape, edges, kept, &partly);
    if (!result) {
        status = {FeatureState::Error, result.GetError().message};
        return;
    }
    target->shape = *result;
    if (lost) {
        std::string message = std::format("Не найдено рёбер: {}", lost);
        if (!partly.empty()) message += ". " + partly;
        status = {FeatureState::Warning, std::move(message)};
    } else if (!partly.empty()) status = {FeatureState::Warning, std::move(partly)};
    else status = {FeatureState::Ok, {}};
}

/// Operations that change one body (hole, shell): `miss` says how far the
/// operation's face is from a body (FaceMiss); the nearest body is changed,
/// the most recent one on a tie or when `miss` is not given. `make` turns
/// its shape into the new one.
template <class Miss, class Make>
void ApplyToBody(std::vector<Body>& bodies, doc::FeatureStatus& status, const char* noBody, Miss&& miss, Make&& make) {
    Body* target = LastSolid(bodies);
    if (!target) {
        status = {FeatureState::Error, noBody};
        return;
    }
    double best = 1e300;
    for (auto it = bodies.rbegin(); it != bodies.rend(); ++it)
        if (const double m = !it->IsSolidTarget() ? 1e300 : miss(it->shape); m < best - 1e-6) {
            best = m;
            target = &*it;
        }
    Expected<TopoDS_Shape> result = make(target->shape);
    if (!result) {
        status = {FeatureState::Error, result.GetError().message};
        return;
    }
    target->shape = *result;
    status = {FeatureState::Ok, {}};
}

template <class Make>
void ApplyToLastBody(std::vector<Body>& bodies, doc::FeatureStatus& status, const char* noBody, Make&& make) {
    ApplyToBody(bodies, status, noBody, [](const TopoDS_Shape&) { return 0.0; }, std::forward<Make>(make));
}

/// A thread is cut from the body that has its face (the most recent one first).
void ApplyThread(doc::ThreadFeature& thread, Model::Impl& impl, std::vector<Body>& bodies) {
    thread.site.reset();
    Body* target = LastSolid(bodies);
    if (!target) {
        thread.status = {FeatureState::Error, "Нет тела, на котором делать резьбу"};
        return;
    }
    if (thread.face)
        for (auto it = bodies.rbegin(); it != bodies.rend(); ++it) {
            if (!it->IsSolidTarget()) continue;
            if (const auto site = occt::FindThreadSite(it->shape, *thread.face)) {
                thread.site = doc::ThreadFeature::Site{site->external, site->nominal, site->length};
                target = &*it;
                break;
            }
        }
    if (thread.cosmetic) {   // drawn on the face only; exports cut it (Model::WithRealThreads)
        const Expected<TopoDS_Shape> drawn = occt::CosmeticThread(target->shape, thread);
        if (!drawn) {
            thread.status = {FeatureState::Error, drawn.GetError().message};
            return;
        }
        impl.decorations[thread.id] = *drawn;
        thread.status = {FeatureState::Ok, {}};
        return;
    }
    const Expected<TopoDS_Shape> tool = occt::ThreadTool(target->shape, thread);
    Expected<TopoDS_Shape> result = tool ? occt::ApplyBoolean(target->shape, *tool, doc::BooleanOp::Cut) : tool;
    if (!result) {
        thread.status = {FeatureState::Error, result.GetError().message};
        return;
    }
    impl.tools[thread.id] = {*tool, doc::BooleanOp::Cut, {}};
    target->shape = *result;
    thread.status = {FeatureState::Ok, {}};
}

/// Patterns and mirrors: the tools of the source operations, moved by each
/// of `placements`, joined to or cut from the bodies they reach.
void ApplyCopies(const doc::CopyFeature& f, const std::vector<gp_Trsf>& placements, Model::Impl& impl,
                 std::vector<Body>& bodies, doc::FeatureStatus& status, const doc::Document& doc) {
    if (bodies.empty()) {
        status = {FeatureState::Error, "Нет тела, к которому применить копии"};
        return;
    }
    if (f.sources.empty()) {
        status = {FeatureState::Error, "Выберите операции, которые нужно скопировать"};
        return;
    }
    std::vector<TopoDS_Shape> joins, cuts;
    Model::Impl::CopyPreview& preview = impl.copyPreviews[f.id];
    preview = {};
    for (ObjectId source : f.sources) {
        const auto tool = impl.tools.find(source);
        if (tool == impl.tools.end()) {
            const doc::Feature* sf = doc.Find(source);
            status = {FeatureState::Error, std::format("«{}» нельзя скопировать: копируются операции без ошибок, которые добавляют или вырезают материал "
                                                       "(выдавливание, вращение, сдвиг, лофт, пружина, отверстие, резьба, массив, зеркало); "
                                                       "скругление, фаска и оболочка — нет",
                                                       sf ? sf->name : std::string("?"))};
            return;
        }
        preview.sources.push_back(tool->second.shape);
        // A pattern's tool is a compound of copies that may overlap one
        // another: a boolean must get them as separate tools (an
        // overlapping compound is invalid input and can crash OCCT).
        const auto add = [](std::vector<TopoDS_Shape>& to, const TopoDS_Shape& shape) {
            if (shape.ShapeType() != TopAbs_COMPOUND) {
                to.push_back(shape);
                return;
            }
            for (TopExp_Explorer e(shape, TopAbs_SOLID); e.More(); e.Next()) to.push_back(e.Current());
        };
        for (const gp_Trsf& t : placements) {
            const TopoDS_Shape copy = BRepBuilderAPI_Transform(tool->second.shape, t, true).Shape();
            add(tool->second.op == doc::BooleanOp::Cut ? cuts : joins, copy);
            preview.copies.push_back(copy);
            if (!tool->second.cuts.IsNull()) add(cuts, BRepBuilderAPI_Transform(tool->second.cuts, t, true).Shape());
        }
    }
    // What this operation added and cut: a later pattern or mirror can copy it in turn.
    const auto compound = [](const std::vector<TopoDS_Shape>& shapes) {
        TopoDS_Compound c;
        BRep_Builder builder;
        builder.MakeCompound(c);
        for (const TopoDS_Shape& s : shapes) builder.Add(c, s);
        return TopoDS_Shape(c);
    };
    if (!joins.empty()) impl.tools[f.id] = {compound(joins), doc::BooleanOp::Join, cuts.empty() ? TopoDS_Shape() : compound(cuts)};
    else if (!cuts.empty()) impl.tools[f.id] = {compound(cuts), doc::BooleanOp::Cut, {}};
    // Each copy goes to the bodies it reaches: added ones to the body they
    // touch, cut ones from every body they cross. Added copies that touch
    // nothing go to the most recent body (as separate pieces, reported).
    std::vector<std::vector<TopoDS_Shape>> joinsOf(bodies.size()), cutsOf(bodies.size());
    std::size_t loose = 0, missed = 0;
    for (const TopoDS_Shape& t : joins) {
        const std::vector<std::size_t> met = BodiesMet(bodies, t, true);
        if (met.empty()) ++loose;
        joinsOf[met.empty() ? bodies.size() - 1 : met.front()].push_back(t);
    }
    for (const TopoDS_Shape& t : cuts) {
        const std::vector<std::size_t> met = BodiesMet(bodies, t, false);
        if (met.empty()) ++missed;
        for (std::size_t i : met) cutsOf[i].push_back(t);
    }
    for (std::size_t i = 0; i < bodies.size(); ++i)
        for (auto [tools, op] : {std::pair{&joinsOf[i], doc::BooleanOp::Join}, {&cutsOf[i], doc::BooleanOp::Cut}}) {
            Expected<TopoDS_Shape> result = occt::ApplyBoolean(bodies[i].shape, *tools, op);
            if (!result) {
                status = {FeatureState::Error, result.GetError().message};
                return;
            }
            bodies[i].shape = *result;
        }
    if (loose > 0)
        status = {FeatureState::Warning, std::format("Копий не касается тела: {} — добавлены к «{}» отдельными кусками", loose,
                                                     bodies.back().name)};
    else if (missed > 0 && missed == cuts.size())
        status = {FeatureState::Warning, "Ни одна копия выреза не задела тело — ничего не изменилось"};
    else
        status = {FeatureState::Ok, {}};
}

/// Placements of a pattern's copies.
Expected<std::vector<gp_Trsf>> PatternPlacements(const doc::PatternFeature& f, const doc::Document& doc) {
    const auto copies = f.Copies();
    if (!copies) return copies.GetError();
    Vec3 base{}, a = doc::AxisDirection(f.axis);
    if (f.workAxis) {
        const auto* wa = doc.FindAs<doc::WorkAxisFeature>(f.workAxis);
        if (!wa || !wa->line) return Error{"Рабочая ось массива не построена"};
        base = wa->line->first;
        a = wa->line->second;
    }
    const gp_Ax1 axis(gp_Pnt(base.x, base.y, base.z), gp_Dir(a.x, a.y, a.z));
    std::vector<gp_Trsf> placements;
    for (const doc::PatternFeature::Copy& c : *copies) {
        gp_Trsf turn, move;
        turn.SetRotation(axis, c.turn);
        move.SetTranslation(gp_Vec(c.offset.x, c.offset.y, c.offset.z));
        placements.push_back(move * turn);   // turn first, then move
    }
    return placements;
}

/// Frame of an origin plane or of a placed work plane; nullopt otherwise.
std::optional<Frame> PlaneOf(ObjectId id, const doc::Document& doc) {
    if (const auto origin = doc::origin::PlaneFrame(id)) return origin;
    if (const auto* wp = doc.FindAs<doc::WorkPlaneFeature>(id); wp && wp->frame) return wp->frame;
    return std::nullopt;
}

void ApplySurfaceTrim(doc::SurfaceTrimFeature& f, const doc::Document& doc, std::vector<Body>& bodies) {
    if (!doc::origin::PlaneFrame(f.plane)) {
        const auto* wp = doc.FindAs<doc::WorkPlaneFeature>(f.plane);
        if (!wp || wp->status.state != FeatureState::Ok || doc.IndexOf(f.plane) >= doc.IndexOf(f.id)) {
            f.status = {FeatureState::Error, "Плоскость обрезки не найдена или содержит ошибки"};
            return;
        }
    }
    const auto plane = PlaneOf(f.plane, doc);
    if (!plane) {
        f.status = {FeatureState::Error, "Плоскость обрезки не найдена или содержит ошибки"};
        return;
    }
    const auto match = [&](const Body& b) { return b.id == f.surface && b.surface; };
    const auto target = std::ranges::find_if(bodies, match);
    if (target == bodies.end() || std::ranges::count_if(bodies, match) != 1) {
        f.status = {FeatureState::Error, "Укажите одну существующую незамкнутую поверхность"};
        return;
    }
    const auto trimmed = occt::TrimSurfaceByPlane(target->shape, *plane, f.flipped);
    if (!trimmed) {
        f.status = {FeatureState::Error, trimmed.GetError().message};
        return;
    }
    *target = {f.id, f.name, *trimmed, false, true};
    f.status = {FeatureState::Ok, {}};
}

/// Points picked for a plane or an axis, moved to where they are now: work
/// points where they were placed, vertices found again by an edge ending
/// there. False (with `error`) when a work point is missing or not placed.
bool ResolvePointPicks(std::vector<Vec3>& points, std::vector<std::optional<doc::EdgeReference>>& edges,
                       std::vector<ObjectId>& workPoints, const doc::Document& doc, const std::vector<Body>& bodies,
                       const char*& error) {
    edges.resize(points.size());
    workPoints.resize(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (workPoints[i]) {
            const auto* wp = doc.FindAs<doc::WorkPointFeature>(workPoints[i]);
            if (!wp || !wp->position) {
                error = "Рабочая точка не построена";
                return false;
            }
            points[i] = *wp->position;
            continue;
        }
        if (!edges[i]) continue;
        for (auto it = bodies.rbegin(); it != bodies.rend(); ++it) {
            doc::EdgeReference ref = *edges[i];
            if (const auto at = occt::ResolveVertex(ref, points[i], it->shape)) {
                points[i] = *at;
                edges[i] = ref;
                break;
            }
        }
    }
    return true;
}

/// The edge `ref` on the most recent body that has it. `ambiguous` (when
/// given) tells that the edge is still there, but on no body the match was
/// unique — the user must pick it again.
std::optional<TopoDS_Edge> FindEdge(const doc::EdgeReference& ref, const std::vector<Body>& bodies, bool* ambiguous = nullptr) {
    bool amb = false;
    for (auto it = bodies.rbegin(); it != bodies.rend(); ++it) {
        std::vector<bool> flags;
        if (auto e = occt::ResolveEdges({ref}, it->shape, &flags).front()) return e;
        amb = amb || (!flags.empty() && flags[0]);
    }
    if (ambiguous) *ambiguous = amb;
    return std::nullopt;
}

/// Puts a work point where its method says.
void PlaceWorkPoint(doc::WorkPointFeature& wp, const doc::Document& doc, const std::vector<Body>& bodies) {
    const auto fail = [&](const char* message) {
        wp.position.reset();
        wp.status = {FeatureState::Error, message};
    };
    using doc::WorkPointMethod;
    switch (wp.method) {
        case WorkPointMethod::Vertex: {
            if (!wp.edge) return fail("Щёлкните вершину тела");
            std::optional<Vec3> at;
            for (auto it = bodies.rbegin(); it != bodies.rend() && !at; ++it) {
                doc::EdgeReference ref = *wp.edge;   // updated only where the vertex is found
                if ((at = occt::ResolveVertex(ref, wp.vertex, it->shape))) wp.edge = ref;
            }
            if (!at) return fail("Вершина не найдена: модель изменилась слишком сильно");
            wp.vertex = *at;
            wp.position = *at;
            break;
        }
        case WorkPointMethod::Center: {
            if (wp.sphere) {
                std::optional<Vec3> c;
                for (auto it = bodies.rbegin(); it != bodies.rend() && !c; ++it)
                    if (const auto face = occt::ResolveAnyFace(it->shape, *wp.sphere)) c = occt::SphereCenter(*face);
                if (!c) return fail("Сферическая грань не найдена");
                wp.position = c;
                break;
            }
            if (!wp.edge) return fail("Щёлкните круглое ребро или сферу");
            bool ambiguous = false;
            const auto edge = FindEdge(*wp.edge, bodies, &ambiguous);
            if (!edge)
                return fail(ambiguous ? "Ребро не найдено однозначно: выберите заново"
                                      : "Ребро не найдено: модель изменилась слишком сильно");
            const auto c = occt::EdgeCenter(*edge);
            if (!c) return fail("У ребра нет центра: нужна окружность, дуга или эллипс");
            wp.position = c;
            break;
        }
        case WorkPointMethod::Midpoint: {
            if (!wp.edge) return fail("Щёлкните ребро");
            bool ambiguous = false;
            const auto edge = FindEdge(*wp.edge, bodies, &ambiguous);
            if (!edge)
                return fail(ambiguous ? "Ребро не найдено однозначно: выберите заново"
                                      : "Ребро не найдено: модель изменилась слишком сильно");
            wp.position = occt::EdgeMiddle(*edge);
            break;
        }
        case WorkPointMethod::Intersection: {
            std::optional<std::pair<Vec3, Vec3>> line;
            if (wp.axis) {
                const auto* wa = doc.FindAs<doc::WorkAxisFeature>(wp.axis);
                if (wa) line = wa->line;
            } else if (wp.edge) {
                for (auto it = bodies.rbegin(); it != bodies.rend() && !line; ++it) line = occt::ResolveLine(*wp.edge, it->shape);
            }
            if (!line) return fail("Щёлкните прямое ребро или рабочую ось");
            const std::optional<Frame> plane = PlaneOf(wp.plane, doc);
            if (!plane) return fail("Выберите плоскость");
            const double along = line->second.Dot(plane->normal);
            if (std::abs(along) < 1e-9) return fail("Линия параллельна плоскости — пересечения нет");
            const double t = (plane->origin - line->first).Dot(plane->normal) / along;
            wp.position = line->first + line->second * t;
            break;
        }
        case WorkPointMethod::Coordinates:
            for (const Parameter* p : {&wp.x, &wp.y, &wp.z})
                if (p->HasError()) return fail("Координата задана с ошибкой");
            wp.position = Vec3{wp.x.value, wp.y.value, wp.z.value};
            break;
    }
    wp.status = {FeatureState::Ok, {}};
}

/// Puts a work axis where its edge, cylinder or two planes say.
void PlaceWorkAxis(doc::WorkAxisFeature& wa, const doc::Document& doc, const std::vector<Body>& bodies) {
    const auto fail = [&](const char* message) {
        wa.line.reset();
        wa.status = {FeatureState::Error, message};
    };
    switch (wa.method) {
        case doc::WorkAxisMethod::Edge: {
            if (!wa.edge) return fail("Щёлкните прямое ребро");
            std::optional<std::pair<Vec3, Vec3>> line;
            for (auto it = bodies.rbegin(); it != bodies.rend() && !line; ++it) line = occt::ResolveLine(*wa.edge, it->shape);
            if (!line) return fail("Ребро не найдено или оно не прямое");
            wa.line = line;
            break;
        }
        case doc::WorkAxisMethod::Cylinder: {
            if (!wa.cylinder) return fail("Щёлкните цилиндрическую грань");
            std::optional<doc::CylinderTouch> now;
            for (auto it = bodies.rbegin(); it != bodies.rend() && !now; ++it) now = occt::ResolveCylinder(it->shape, *wa.cylinder);
            if (!now) return fail("Цилиндрическая грань не найдена: модель изменилась слишком сильно");
            wa.line = std::make_pair(now->axisPoint, now->axisDir.Normalized());
            break;
        }
        case doc::WorkAxisMethod::Planes: {
            const std::optional<Frame> a = PlaneOf(wa.plane1, doc), b = PlaneOf(wa.plane2, doc);
            if (!a || !b) return fail("Выберите две плоскости");
            const Vec3 dir = a->normal.Cross(b->normal);
            const double len2 = dir.Dot(dir);
            if (len2 < 1e-12) return fail("Плоскости параллельны — линии пересечения нет");
            // The point of the line nearest the origin.
            const double d1 = a->normal.Dot(a->origin), d2 = b->normal.Dot(b->origin);
            const Vec3 p = (b->normal.Cross(dir) * d1 + dir.Cross(a->normal) * d2) * (1.0 / len2);
            wa.line = std::make_pair(p, dir.Normalized());
            break;
        }
        case doc::WorkAxisMethod::Points: {
            if (wa.points.size() < 2) return fail("Выберите две точки");
            const char* error = nullptr;
            if (!ResolvePointPicks(wa.points, wa.pointEdges, wa.pointFeatures, doc, bodies, error)) return fail(error);
            const Vec3 dir = wa.points[1] - wa.points[0];
            if (dir.Length() < 1e-9) return fail("Точки совпадают — ось через них не одна");
            wa.line = std::make_pair(wa.points[0], dir.Normalized());
            break;
        }
    }
    wa.status = {FeatureState::Ok, {}};
}

/// Every body cut by the section plane; bodies wholly on the far side go.
void ApplySection(doc::SectionFeature& section, const doc::Document& doc, std::vector<Body>& bodies) {
    std::optional<Frame> plane;
    if (section.face.IsSet()) {
        for (auto it = bodies.rbegin(); it != bodies.rend() && !plane; ++it) plane = occt::ResolvePlaneFrame(it->shape, section.face);
        if (!plane) {
            section.status = {FeatureState::Error, "Грань сечения не найдена: модель изменилась слишком сильно"};
            return;
        }
    } else {
        plane = PlaneOf(section.plane, doc);
    }
    if (!plane) {
        section.status = {FeatureState::Error, "Выберите плоскость или плоскую грань сечения"};
        return;
    }
    if (bodies.empty() || (!LastSolid(bodies) && std::ranges::any_of(bodies, [](const Body& b) { return b.HasSurface(); }))) {
        section.status = {FeatureState::Error, "Нет тела, которое рассечь"};
        return;
    }
    std::vector<Body> kept;
    for (Body& body : bodies) {
        if (!body.IsSolidTarget()) {   // a mesh or sheet stays as a reference
            kept.push_back(body);
            continue;
        }
        const auto cut = occt::CutByPlane(body.shape, *plane, section.flipped);
        if (!cut) {
            section.status = {FeatureState::Error, cut.GetError().message};
            return;
        }
        if (*cut) {
            body.shape = **cut;
            kept.push_back(body);
        }
    }
    section.status = kept.empty() ? doc::FeatureStatus{FeatureState::Warning, "Плоскость отсекла всю модель — переверните сторону"}
                                  : doc::FeatureStatus{FeatureState::Ok, {}};
    bodies = std::move(kept);
}


/// The reflection of a mirror, about an origin plane, a work plane or a
/// flat face of a body.
Expected<gp_Trsf> MirrorPlacement(const doc::MirrorFeature& f, const doc::Document& doc, const std::vector<Body>& bodies) {
    std::optional<Frame> plane = f.plane ? PlaneOf(f.plane, doc) : std::nullopt;
    if (!f.plane && f.face.IsSet()) {
        for (auto it = bodies.rbegin(); it != bodies.rend() && !plane; ++it) plane = occt::ResolvePlaneFrame(it->shape, f.face);
        if (!plane) return Error{"Грань плоскости зеркала не найдена: выберите плоскость заново"};
    }
    if (!plane) return Error{"Выберите плоскость зеркала"};
    gp_Trsf mirror;
    mirror.SetMirror(gp_Ax2(gp_Pnt(plane->origin.x, plane->origin.y, plane->origin.z),
                            gp_Dir(plane->normal.x, plane->normal.y, plane->normal.z)));
    return mirror;
}

/// Puts a work plane where its base (origin plane, work plane or face of a
/// body) and offset say.
void PlaceWorkPlane(doc::WorkPlaneFeature& wp, const doc::Document& doc, const std::vector<Body>& bodies) {
    using doc::WorkPlaneMethod;
    const auto fail = [&](const char* message) {
        wp.frame.reset();
        wp.status = {FeatureState::Error, message};
    };
    // A start: a flat face of a body, an origin plane or a work plane before.
    const auto start = [&](ObjectId base, const doc::FaceReference& face) -> std::optional<Frame> {
        if (face.IsSet()) {
            for (auto it = bodies.rbegin(); it != bodies.rend(); ++it)
                if (auto f = occt::ResolvePlaneFrame(it->shape, face)) return f;
            return std::nullopt;
        }
        if (const auto originPlane = doc::origin::PlaneFrame(base)) return originPlane;
        if (const auto* other = doc.FindAs<doc::WorkPlaneFeature>(base); other && other->frame) return other->frame;
        return std::nullopt;
    };
    if (wp.method == WorkPlaneMethod::Tangent) {
        if (!wp.cylinder) return fail("Щёлкните цилиндрическую грань");
        std::optional<doc::CylinderTouch> now;
        for (auto it = bodies.rbegin(); it != bodies.rend() && !now; ++it) now = occt::ResolveCylinder(it->shape, *wp.cylinder);
        if (!now) return fail("Цилиндрическая грань не найдена: модель изменилась слишком сильно");
        const Vec3 n = (now->radial * (wp.reversed ? -1.0 : 1.0)).Normalized();
        Frame f;
        f.origin = now->axisPoint + now->radial * now->radius;
        f.normal = n;
        f.xDir = now->axisDir.Normalized();
        wp.frame = f;
        wp.status = {FeatureState::Ok, {}};
        return;
    }
    if (wp.method == WorkPlaneMethod::ThreePoints) {
        if (wp.points.size() < 3) return fail("Выберите три точки");
        const char* error = nullptr;
        if (!ResolvePointPicks(wp.points, wp.pointEdges, wp.pointFeatures, doc, bodies, error)) return fail(error);
        const Vec3 a = wp.points[0], u = wp.points[1] - a, v = wp.points[2] - a;
        const Vec3 n = u.Cross(v);
        if (n.Length() < 1e-9 * std::max(1.0, u.Length() * v.Length())) return fail("Точки лежат на одной прямой — плоскость через них не одна");
        Frame f;
        f.origin = a;
        f.xDir = u.Normalized();
        f.normal = n.Normalized() * (wp.reversed ? -1.0 : 1.0);
        wp.frame = f;
        wp.status = {FeatureState::Ok, {}};
        return;
    }
    const std::optional<Frame> first = start(wp.base, wp.face);
    if (!first) {
        return fail(wp.face.IsSet() ? "Грань рабочей плоскости не найдена: модель изменилась слишком сильно"
                                    : "Не задана плоскость, от которой строить");
    }
    switch (wp.method) {
        case WorkPlaneMethod::Offset:
            if (wp.offset.HasError()) return fail("Смещение задано с ошибкой");
            wp.frame = doc::OffsetFrame(*first, wp.reversed ? -wp.offset.value : wp.offset.value);
            break;
        case WorkPlaneMethod::Midplane: {
            const std::optional<Frame> second = start(wp.base2, wp.face2);
            if (!second) return fail("Выберите вторую плоскость или грань");
            if (std::abs(std::abs(first->normal.Dot(second->normal)) - 1.0) > 1e-6)
                return fail("Плоскости не параллельны — середины между ними нет");
            const double gap = (second->origin - first->origin).Dot(first->normal);
            if (std::abs(gap) < 1e-9) return fail("Это одна и та же плоскость");
            wp.frame = doc::OffsetFrame(*first, gap / 2);
            break;
        }
        case WorkPlaneMethod::ThreePoints:
        case WorkPlaneMethod::Tangent: break;   // handled above
        case WorkPlaneMethod::Angle: {
            if (!wp.edge) return fail("Выберите прямое ребро — ось поворота плоскости");
            if (wp.angle.HasError()) return fail("Угол задан с ошибкой");
            std::optional<std::pair<Vec3, Vec3>> line;
            for (auto it = bodies.rbegin(); it != bodies.rend() && !line; ++it) line = occt::ResolveLine(*wp.edge, it->shape);
            if (!line) return fail("Ребро не найдено или оно не прямое");
            const auto& [point, axis] = *line;
            // The start's normal made square to the edge (unchanged when the
            // edge is parallel to the start), then turned about the edge.
            const Vec3 across = first->normal - axis * first->normal.Dot(axis);
            if (across.Length() < 1e-6) return fail("Ребро перпендикулярно плоскости, от которой строить — повернуть её вокруг него нельзя");
            const Vec3 n0 = across.Normalized();
            const double t = wp.reversed ? -wp.angle.value : wp.angle.value;
            Frame f;
            f.origin = point;
            f.normal = (n0 * std::cos(t) + axis.Cross(n0) * std::sin(t)).Normalized();
            f.xDir = axis;
            wp.frame = f;
            break;
        }
    }
    wp.status = {FeatureState::Ok, {}};
}

/// Puts a projected sketch curve where its edge projects now. False when the
/// curve is gone or the edge now projects as a different kind of curve.
/// Lines go as they come: see PlaceProjectedCurves for which way round.
bool PlaceProjected(sketch::Sketch& sk, ObjectId curve, const ProjectedCurve& pc) {
    const auto move = [&](ObjectId point, Vec2 to) {
        if (sketch::Point* p = sk.FindPoint(point)) p->pos = to;
    };
    switch (pc.kind) {
        case ProjectedCurve::Kind::Line:
            if (const sketch::Line* l = sk.FindLine(curve)) {
                move(l->start, pc.start);
                move(l->end, pc.end);
                return true;
            }
            return false;
        case ProjectedCurve::Kind::Circle:
            if (sketch::Circle* c = sk.FindCircle(curve)) {
                move(c->center, pc.centre);
                c->radius = pc.radius;
                return true;
            }
            return false;
        case ProjectedCurve::Kind::Arc:
            if (const sketch::Arc* a = sk.FindArc(curve)) {
                move(a->center, pc.centre);
                move(a->start, pc.start);
                move(a->end, pc.end);
                return true;
            }
            return false;
        case ProjectedCurve::Kind::Ellipse:
            if (const sketch::Ellipse* e = sk.FindEllipse(curve)) {
                move(e->center, pc.centre);
                move(e->major, pc.start);
                move(e->minor, pc.end);
                return true;
            }
            return false;
        case ProjectedCurve::Kind::Spline:
            // Its points move; as many as it has (the edge, changed, may ask
            // for another count: then the new points are spread evenly along it).
            if (const sketch::Spline* s = sk.FindSpline(curve); s && s->points.size() >= 2 && pc.points.size() >= 2) {
                const std::vector<Vec2> at = ResampleAlong(pc.points, s->points.size());
                for (std::size_t i = 0; i < at.size(); ++i) move(s->points[i], at[i]);
                return true;
            }
            return false;
    }
    return false;
}

/// Projected model edges follow the model: each is found again on the most
/// recent body and its curve moved, then the sketch is solved again so what
/// is constrained to them follows too. Returns false when an edge is lost
/// (its curve then stays where it was). The lost curves are kept on the
/// sketch (lostProjections), with the sketch as it was before they broke.
bool IsSheetOperationOf(const doc::Feature& f, ObjectId base);

/// Where projection `p` (not of a model edge) lies now, or why it is lost.
/// `sheets` and `index`: the sheet metal parts built before the sketch.
Expected<ProjectedItem> FollowOther(const doc::Projection& p, const doc::SketchFeature& sk, const doc::Document& doc, std::size_t index,
                                    const std::unordered_map<ObjectId, SheetInfo>& sheets) {
    const Frame& plane = sk.placement.frame;
    switch (p.of) {
        case doc::Projection::Of::Work: {
            // A line keeps the length it has in the sketch (the user may have trimmed it).
            double half = 50.0;
            if (const sketch::Line* l = sk.sketch.FindLine(p.curve))
                half = std::max((sk.sketch.PositionOf(l->end) - sk.sketch.PositionOf(l->start)).Length() / 2.0, 1e-3);
            return ProjectWork(doc, p.work, plane, half);
        }
        case doc::Projection::Of::Sketch: {
            // Only a sketch above this one in the tree: below, it is not built yet.
            const int other = doc.IndexOf(p.source.sketch);
            if (other < 0 || static_cast<std::size_t>(other) >= index) return Error{"Эскиз-источник ниже по дереву"};
            return ProjectSketchEntity(doc, p.source, plane);
        }
        case doc::Projection::Of::Flat: {
            const SheetInfo* sheet = nullptr;
            for (std::size_t k = std::min(index, doc.Features().size()); k-- > 0;) {
                const doc::Feature& g = *doc.Features()[k];
                if (!doc.IsActive(k) || g.suppressed || !IsSheetOperationOf(g, p.work)) continue;
                if (const auto it = sheets.find(g.id); it != sheets.end()) sheet = &it->second;
                break;
            }
            if (!sheet) return Error{"Листовая деталь не построена"};
            const std::vector<PlanarCurve> curves = FlatPatternCurves(*sheet);
            if (p.part < 0 || static_cast<std::size_t>(p.part) >= curves.size()) return Error{"Развёртка изменилась: этой кривой больше нет"};
            return ProjectPlanar(sheet->frame, curves[static_cast<std::size_t>(p.part)], plane);
        }
        default: return Error{"не тот вид проекции"};
    }
}

/// Projected model edges follow the model: each is found again on the most
/// recent body and its curve moved, then the sketch is solved again so what
/// is constrained to them follows too. Returns false when an edge is lost
/// (its curve then stays where it was). The lost curves are kept on the
/// sketch (lostProjections), with the sketch as it was before they broke.
/// Vertices, work geometry, other sketches and flat patterns follow the same way.
bool UpdateProjections(doc::SketchFeature& sk, const std::vector<Body>& bodies, const doc::Document& doc, std::size_t index,
                       const std::unordered_map<ObjectId, SheetInfo>& sheets) {
    if (sk.projections.empty()) {
        sk.lostProjections.clear();
        return true;
    }
    using Of = doc::Projection::Of;
    const bool wasBroken = sk.HasBrokenProjections();
    const sketch::Sketch before = sk.sketch;
    sk.lostProjections.clear();
    bool allFound = true;
    // All edges found in one pass: describing the body's edges is the costly part.
    std::vector<doc::EdgeReference> refs;
    std::vector<std::size_t> byEdge;   // the projections that go by an edge
    for (std::size_t i = 0; i < sk.projections.size(); ++i)
        if (sk.projections[i].of == Of::Edge || sk.projections[i].of == Of::Vertex) {
            refs.push_back(sk.projections[i].edge);
            byEdge.push_back(i);
        }
    const TopoDS_Shape body = AllExactBodies(bodies, true);
    const std::vector<std::optional<TopoDS_Edge>> found =
        body.IsNull() || refs.empty() ? std::vector<std::optional<TopoDS_Edge>>(refs.size())
                                      : occt::ResolveEdges(refs, body, nullptr, nullptr, true);
    std::vector<std::optional<TopoDS_Edge>> edges(sk.projections.size());
    for (std::size_t k = 0; k < byEdge.size(); ++k) edges[byEdge[k]] = found[k];
    std::vector<std::pair<ObjectId, ProjectedCurve>> place;
    const auto lose = [&](ObjectId curve) {
        sk.lostProjections.insert(curve);
        allFound = false;
    };
    const auto movePoint = [&](ObjectId point, Vec2 to) {
        sketch::Point* pt = sk.sketch.FindPoint(point);
        if (!pt) return false;
        pt->pos = to;
        return true;
    };
    for (std::size_t i = 0; i < sk.projections.size(); ++i) {
        doc::Projection& p = sk.projections[i];
        if (p.of == Of::Edge || p.of == Of::Vertex) {
            // A projection that knows the profile its edge was made from follows
            // the profile: a fillet or chamfer on the edge does not lose it.
            const std::optional<TopoDS_Edge> edge = occt::FollowProjection(body, edges[i], &doc, index, p.edge, p.source);
            if (p.of == Of::Vertex) {
                // The end of the edge nearest where the vertex was.
                if (!edge) {
                    lose(p.curve);
                    continue;
                }
                TopoDS_Vertex v0, v1;
                TopExp::Vertices(*edge, v0, v1);
                if (v0.IsNull() || v1.IsNull()) {
                    lose(p.curve);
                    continue;
                }
                const gp_Pnt a = BRep_Tool::Pnt(v0), b = BRep_Tool::Pnt(v1);
                const gp_Pnt was(p.at.x, p.at.y, p.at.z);
                const gp_Pnt now = a.Distance(was) <= b.Distance(was) ? a : b;
                p.at = {now.X(), now.Y(), now.Z()};
                if (!movePoint(p.curve, sk.placement.frame.ToLocal(p.at))) lose(p.curve);
                continue;
            }
            const Expected<ProjectedCurve> projected =
                edge ? occt::ProjectEdge(*edge, sk.placement.frame) : Expected<ProjectedCurve>(Error{"ребро не найдено"});
            if (projected) place.emplace_back(p.curve, *projected);
            else lose(p.curve);
            continue;
        }
        const Expected<ProjectedItem> item = FollowOther(p, sk, doc, index, sheets);
        // A point stays a point, a curve a curve (an axis turned square to the sketch is lost).
        const bool isPoint = sk.sketch.KindOf(p.curve) == sketch::EntityKind::Point;
        if (!item || isPoint != item->point.has_value()) {
            lose(p.curve);
            continue;
        }
        if (item->point) {
            if (!movePoint(p.curve, *item->point)) lose(p.curve);
        } else {
            place.emplace_back(p.curve, *item->curve);
        }
    }
    // All at once: a line's ends are shared with its neighbours.
    const std::vector<bool> placed = PlaceProjectedCurves(sk.sketch, place);
    for (std::size_t i = 0; i < place.size(); ++i)
        if (!placed[i]) lose(place[i].first);
    doc::SolveSketch(sk);
    sk.NoteProjectionsUpdated(before, wasBroken);
    return allFound;
}

/// A sketch on a work plane moves with it; a sketch on a face moves along
/// the face's normal when the face moved. Sketch coordinates stay the same.
/// Returns false when the face is gone (the sketch then stays where it was).
bool FollowSupport(doc::SketchFeature& sk, const doc::Document& doc, const std::vector<Body>& bodies) {
    doc::SketchPlacement& p = sk.placement;
    if (const auto* wp = doc.FindAs<doc::WorkPlaneFeature>(p.support); wp && wp->frame) {
        p.frame = *wp->frame;
        return true;
    }
    if (!p.onFace || !p.face.IsSet()) return true;
    // The face was made by `support`: with that feature suppressed or rolled
    // back the face is gone, and a portrait match anywhere else is another
    // face (a sketch on a suppressed boss took the plate's top, 10 mm lower).
    if (const doc::Feature* support = doc.Find(p.support)) {
        const int at = doc.IndexOf(p.support);
        if (support->suppressed || (at >= 0 && !doc.IsActive(static_cast<std::size_t>(at)))) return false;
    }
    for (auto it = bodies.rbegin(); it != bodies.rend(); ++it)
        if (const auto plane = occt::ResolvePlaneFrame(it->shape, p.face)) {
            // The face's clean plane (FaceMatch), not the normal stored when
            // the face was picked: a sketch on the face of a square part is
            // square, so what it makes meets the part exactly. The sketch's
            // own x axis is kept (squared to the normal, cleaned): sketch
            // coordinates stay the same.
            const Vec3 n = plane->normal;
            const double shift = (plane->origin - p.frame.origin).Dot(n);
            p.frame.xDir = CleanDirection(p.frame.xDir - n * p.frame.xDir.Dot(n));
            p.frame.normal = n;
            p.frame.origin = CleanPosition(p.frame.origin + n * shift);
            p.face.point = p.face.point + n * shift;   // keep the reference on the face as it is now
            p.face.normal = n;
            return true;
        }
    return false;
}

// --- Sheet metal (src/sheetmetal; docs/ADR/0007-sheet-metal.md) -------------------

/// True when `f` changes bodies: anything but sketches and work geometry.
bool ChangesBodies(const doc::Feature& f) {
    return !dynamic_cast<const doc::SketchFeature*>(&f) && !dynamic_cast<const doc::WorkPlaneFeature*>(&f) &&
           !dynamic_cast<const doc::WorkAxisFeature*>(&f) && !dynamic_cast<const doc::WorkPointFeature*>(&f);
}

bool IsSheetOperationOf(const doc::Feature& f, ObjectId base) {
    if (const auto* s = dynamic_cast<const doc::SheetMetalFeature*>(&f)) return s->id == base;
    if (const auto* fl = dynamic_cast<const doc::FlangeFeature*>(&f)) return fl->sheet == base;
    if (const auto* c = dynamic_cast<const doc::SheetCutFeature*>(&f)) return c->sheet == base;
    return false;
}

/// The sheet as the sheet operation before feature `index` left it; nullptr
/// and `error` when there is none or an ordinary operation stands between.
const SheetInfo* PreviousSheet(const Model::Impl& impl, const doc::Document& doc, std::size_t index, ObjectId sheet, const char* what,
                               std::string& error) {
    const SheetInfo* previous = nullptr;
    const doc::Feature* between = nullptr;
    bool found = false;
    for (std::size_t k = index; k-- > 0;) {
        const doc::Feature& g = *doc.Features()[k];
        if (!doc.IsActive(k) || g.suppressed) continue;
        if (IsSheetOperationOf(g, sheet)) {
            if (const auto it = impl.sheets.find(g.id); it != impl.sheets.end()) previous = &it->second;
            found = true;
            break;
        }
        if (ChangesBodies(g)) between = &g;
    }
    if (!found || !previous) {
        error = found ? "Предыдущая операция листа не построилась" : "Лист не найден";
        return nullptr;
    }
    if (between) {
        error = std::format("Между листом и операцией «{}» стоит «{}»: перенесите её выше обычных операций", what, between->name);
        return nullptr;
    }
    return previous;
}

/// Builds the sheet's body from `info` and keeps `info` as the sheet after operation `id`.
/// `flange`: the flange this operation added (checked for going into the rest of the part).
void PutSheet(SheetInfo info, ObjectId id, ObjectId sheet, Model::Impl& impl, std::vector<Body>& bodies, doc::FeatureStatus& status,
              std::optional<std::size_t> flange = std::nullopt) {
    const auto body = std::find_if(bodies.begin(), bodies.end(), [&](const Body& b) { return b.id == sheet; });
    if (body == bodies.end()) {
        status = {FeatureState::Error, "Тело листа не найдено"};
        return;
    }
    std::vector<std::size_t> clashes;
    Expected<TopoDS_Shape> shape = occt::MakeSheetBody(info.part, info.layout, info.frame, flange ? &clashes : nullptr);
    if (!shape) {
        status = {FeatureState::Error, shape.GetError().message};
        return;
    }
    body->shape = *shape;
    impl.sheets[id] = std::move(info);
    status = {FeatureState::Ok, {}};
    if (flange && std::find(clashes.begin(), clashes.end(), *flange) != clashes.end())
        status = {FeatureState::Warning, "Полка врезается в другую часть листа: измените высоту, угол, ширину или направление"};
}

/// «Лист»: one sketch region becomes a plate; the part starts here.
void ApplySheet(doc::SheetMetalFeature& f, Model::Impl& impl, std::vector<Body>& bodies, const doc::Document& doc) {
    f.operation = doc::BooleanOp::NewBody;
    f.ApplyAuto();
    if (!f.thickness.HasError() && f.thickness.value <= 0.0) {
        f.status = {FeatureState::Error, "Толщина листа должна быть больше нуля"};
        return;
    }
    ApplySketchSolid(f, impl, bodies, f.status, doc,
                     [&](const std::vector<TopoDS_Face>& faces, const doc::SketchFeature&, const Frame& frame) -> Expected<TopoDS_Shape> {
                         if (faces.empty()) return Error{"В эскизе нет замкнутого контура для листа"};
                         if (faces.size() > 1) return Error{"Для листа нужен один замкнутый контур: щёлкните его в эскизе"};
                         Expected<sheet::Region> region = occt::RegionFromFace(faces[0], frame);
                         if (!region) return region.GetError();
                         SheetInfo info;
                         info.base = f.id;
                         info.frame = frame;
                         info.part.rules = f.Rules();
                         info.part.base = std::move(*region);
                         info.part.reversed = f.reversed;
                         Expected<sheet::Layout> layout = sheet::Solve(info.part);
                         if (!layout) return layout.GetError();
                         info.layout = std::move(*layout);
                         Expected<TopoDS_Shape> body = occt::MakeSheetBody(info.part, info.layout, frame);
                         if (body) impl.sheets[f.id] = std::move(info);
                         return body;
                     });
    if (f.status.state != FeatureState::Ok) impl.sheets.erase(f.id);
}

/// «Отбортовка»: the part of the sheet's previous operation plus this flange;
/// the sheet's body is built again from it.
void ApplyFlange(doc::FlangeFeature& f, Model::Impl& impl, std::vector<Body>& bodies, const doc::Document& doc, std::size_t index) {
    for (const Parameter* p : f.Parameters())
        if (p->HasError()) {
            f.status = {FeatureState::Error, p->error};
            return;
        }
    if (!f.edgeSet && !f.onFlange) {
        f.status = {FeatureState::Error, "Щёлкните ребро листа, на котором сделать отбортовку"};
        return;
    }
    std::string error;
    const SheetInfo* previous = PreviousSheet(impl, doc, index, f.sheet, "Отбортовка", error);
    if (!previous) {
        f.status = {FeatureState::Error, error};
        return;
    }
    SheetInfo info = *previous;
    int parent = -1;
    if (f.onFlange) {
        const auto it = std::find(info.flangeIds.begin(), info.flangeIds.end(), f.onFlange);
        if (it == info.flangeIds.end()) {
            f.status = {FeatureState::Error, "Полка, на которой стоит отбортовка, не найдена (удалена или погашена)"};
            return;
        }
        parent = static_cast<int>(it - info.flangeIds.begin());
    }
    sheet::Flange fl{info.frame.ToLocal(f.edge), f.height.value, f.angle.value, f.down, parent};
    fl.onEdge = f.onEdge;
    if (parent < 0 && f.widthMode == doc::FlangeWidth::Offsets) fl.offsetStart = f.offset1.value, fl.offsetEnd = f.offset2.value;
    if (parent < 0 && f.widthMode == doc::FlangeWidth::Centered) fl.centered = true, fl.width = f.width.value;
    info.part.flanges.push_back(fl);
    info.flangeIds.push_back(f.id);
    std::size_t failed = 0;
    Expected<sheet::Layout> layout = sheet::Solve(info.part, &failed);
    if (!layout) {
        std::string text = layout.GetError().message;
        if (failed + 1 == info.part.flanges.size())
            if (const auto colon = text.find(": "); colon != std::string::npos && text.starts_with("Отбортовка")) text = text.substr(colon + 2);
        f.status = {FeatureState::Error, text};
        return;
    }
    info.layout = std::move(*layout);
    const sheet::BentFlange& placed = info.layout.flanges.back();
    if (parent < 0) {
        f.edge = info.frame.ToWorld(placed.edgeMiddle);   // follows the edge as it is now
        info.part.flanges.back().edgePoint = placed.edgeMiddle;
    } else {   // the middle of the edge it stands on, in model space
        const Vec3 m = placed.start + placed.along * (placed.width / 2);
        f.edge = info.frame.ToWorld({m.x, m.y}) + info.frame.normal * m.z;
    }
    f.edgeSet = true;
    const std::size_t added = info.part.flanges.size() - 1;
    PutSheet(std::move(info), f.id, f.sheet, impl, bodies, f.status, added);
}

/// «Отверстие по эскизу»: the hole's centres are the centres of its sketch's
/// circles (not construction ones), and its face the body's flat face lying
/// in the sketch's plane — the one facing along the sketch's normal or against
/// it, whichever is nearer (a sketch on the bottom face of a plate faces into it).
Status HoleCentresFromSketch(const TopoDS_Shape& body, const doc::Document& doc, const Model::Impl& impl, doc::HoleFeature& hole) {
    const auto* sk = doc.FindAs<doc::SketchFeature>(hole.sketch);
    if (!sk || sk->status.state == FeatureState::Error) return Error{"Эскиз отверстия не найден или с ошибками"};
    const auto solved = impl.sketches.find(hole.sketch);
    const Frame& frame = solved != impl.sketches.end() ? solved->second.frame : sk->placement.frame;
    std::vector<Vec3> world;
    for (const sketch::Circle& c : sk->sketch.circles)
        if (!c.construction) world.push_back(frame.ToWorld(sk->sketch.PositionOf(c.center)));
    if (world.empty()) return Error{"В эскизе отверстия нет окружностей: центры отверстий — их центры"};
    std::optional<doc::FaceReference> best;
    double bestOffset = 1e300;
    for (const double side : {1.0, -1.0}) {
        const doc::FaceReference face{frame.normal * side, frame.origin};
        const std::optional<Frame> plane = occt::ResolvePlaneFrame(body, face);
        if (!plane) continue;
        const double offset = std::abs((plane->origin - frame.origin).Dot(frame.normal));
        if (offset < bestOffset - 1e-6) {
            best = face;
            bestOffset = offset;
        }
    }
    if (!best) return Error{"У тела нет плоской грани, параллельной эскизу отверстия"};
    hole.face = *best;
    hole.concentric.clear();
    hole.centres.clear();
    const Frame plane = doc::PlaneFrame(hole.face);
    for (const Vec3& p : world) hole.centres.push_back(plane.ToLocal(p));
    return Status::Ok();
}

/// «Вырез»: the sketch's contours, on a face of the sheet, through it.
void ApplySheetCut(doc::SheetCutFeature& f, Model::Impl& impl, std::vector<Body>& bodies, const doc::Document& doc, std::size_t index) {
    std::string error;
    const SheetInfo* previous = PreviousSheet(impl, doc, index, f.sheet, "Вырез", error);
    if (!previous) {
        f.status = {FeatureState::Error, error};
        return;
    }
    const auto* sk = doc.FindAs<doc::SketchFeature>(f.sketch);
    const auto profile = impl.sketches.find(f.sketch);
    if (!sk || profile == impl.sketches.end() || sk->status.state == FeatureState::Error) {
        f.status = {FeatureState::Error, "Эскиз выреза не найден или с ошибками"};
        return;
    }
    const std::vector<TopoDS_Face> faces = occt::SelectFaces(profile->second, f.profiles);
    if (faces.empty()) {
        f.status = {FeatureState::Error, "Щёлкните замкнутый контур эскиза, который вырезать"};
        return;
    }
    SheetInfo info = *previous;
    const Frame& sketchFrame = profile->second.frame;
    const Frame& part = info.frame;
    const double s = info.part.rules.thickness, z0 = info.part.reversed ? -s : 0.0;
    const auto toPart = [&](Vec3 w) {
        const Vec3 d = w - part.origin;
        return Vec3{d.Dot(part.xDir), d.Dot(part.YDir()), d.Dot(part.normal)};
    };
    const Vec3 n = toPart(part.origin + sketchFrame.normal);   // the sketch's normal, part coordinates
    const Vec3 o = toPart(sketchFrame.origin);
    // Which face the sketch lies on: the plate's top or bottom, or a side of a flange's strip.
    int face = -2;
    Vec3 faceOrigin, faceX, faceY;
    const auto onPlane = [&](Vec3 normal, Vec3 point) {
        if (std::abs(n.Dot(normal)) < 1 - 1e-6) return false;
        const double off = (o - point).Dot(normal);
        return std::abs(off) < 1e-3 || std::abs(off - s) < 1e-3;
    };
    if (onPlane({0, 0, 1}, {0, 0, z0})) face = -1, faceOrigin = {0, 0, 0}, faceX = {1, 0, 0}, faceY = {0, 1, 0};
    for (std::size_t k = 0; k < info.layout.flanges.size() && face == -2; ++k) {
        const sheet::BentFlange& b = info.layout.flanges[k];
        if (onPlane(b.stripNormal, b.stripStart)) face = static_cast<int>(k), faceOrigin = b.stripStart, faceX = b.along, faceY = b.stripOut;
    }
    if (face == -2) {
        f.status = {FeatureState::Error, "Эскиз выреза должен лежать на грани листа или полки (на плоской части)"};
        return;
    }
    const auto toFace = [&](Vec2 p) {
        const Vec3 q = toPart(sketchFrame.ToWorld(p)) - faceOrigin;
        return Vec2{q.Dot(faceX), q.Dot(faceY)};
    };
    const Vec2 ex = toFace({1, 0}) - toFace({0, 0}), ey = toFace({0, 1}) - toFace({0, 0});
    const bool flips = ex.Cross(ey) < 0;
    for (const TopoDS_Face& region : faces) {
        Expected<sheet::Region> r = occt::RegionFromFace(region, sketchFrame);
        if (!r) {
            f.status = {FeatureState::Error, r.GetError().message};
            return;
        }
        if (!r->holes.empty()) {
            f.status = {FeatureState::Error, "Контур выреза с островом внутри пока нельзя: остров выпадет"};
            return;
        }
        sheet::Loop mapped;
        for (const sheet::Segment& sg : r->outer) {
            sheet::Segment m = sg;
            m.a = toFace(sg.a), m.b = toFace(sg.b), m.center = toFace(sg.center);
            if (flips) m.ccw = !m.ccw;
            mapped.push_back(m);
        }
        info.part.cuts.push_back({face, std::move(mapped)});
    }
    std::size_t failed = 0;
    Expected<sheet::Layout> layout = sheet::Solve(info.part, &failed);
    if (!layout) {
        std::string text = layout.GetError().message;
        if (failed >= info.part.flanges.size())
            if (const auto colon = text.find(": "); colon != std::string::npos && text.starts_with("Вырез")) text = text.substr(colon + 2);
        f.status = {FeatureState::Error, text};
        return;
    }
    info.layout = std::move(*layout);
    PutSheet(std::move(info), f.id, f.sheet, impl, bodies, f.status);
}

/// «Импортированное тело»: the bodies kept in the feature, each a body of
/// its own. Decoding a large block takes a while, so the result is kept
/// until the block changes.
void ApplyImported(doc::ImportFeature& f, Model::Impl& impl, std::vector<Body>& bodies) {
    Model::Impl::Decoded& cache = impl.imported[f.id];
    if (cache.data != f.data || cache.shapes.empty()) {
        cache = {};
        Expected<std::vector<TopoDS_Shape>> shapes = occt::DecodeImported(f);
        if (!shapes) {
            impl.imported.erase(f.id);
            f.status = {FeatureState::Error, shapes.GetError().message};
            return;
        }
        cache = {f.data, std::move(*shapes)};
    }
    int open = 0;
    for (const TopoDS_Shape& shape : cache.shapes) {
        const bool mesh = occt::IsMesh(shape);
        if (!mesh && shape.ShapeType() != TopAbs_SOLID) ++open;
        const bool surface = !mesh && !TopExp_Explorer(shape, TopAbs_SOLID).More() && occt::HasLooseSurface(shape);
        bodies.push_back({f.id, NextBodyName(bodies), shape, mesh, surface});
    }
    f.status = open > 0 ? doc::FeatureStatus{FeatureState::Warning,
                                             std::format("Незамкнутых поверхностей: {} — у них нет объёма", open)}
                        : doc::FeatureStatus{FeatureState::Ok, {}};
}

/// OCCT prints progress reports (STEP statistics...) to stdout; keep only
/// warnings and errors, our own log covers the rest.
/// Process-wide OCCT setup: fewer messages, booleans on the calling thread.
void SetUpOcct() {
    static std::once_flag once;
    std::call_once(once, [] {
        // Booleans on the thread that asked for them, not OCCT's worker pool:
        // FaultGuard catches a fault only on the thread that called
        // RunGuarded, so a fault in a worker closed the program (audit B-08;
        // the author's decision 2026-10-13: stability first, a 2-core laptop
        // loses little speed).
        BOPAlgo_Options::SetParallelMode(false);
        const Handle(Message_Messenger)& messenger = Message::DefaultMessenger();
        // Range-for works with both OCCT 7.x and 8.x sequence types.
        for (const auto& printer : messenger->Printers()) printer->SetTraceLevel(Message_Info);
    });
}

} // namespace

Model::Model() : myImpl(std::make_unique<Impl>()) { SetUpOcct(); }
Model::~Model() = default;
Model::Model(Model&&) noexcept = default;
Model& Model::operator=(Model&&) noexcept = default;

void Model::Rebuild(doc::Document& doc) { RebuildUpTo(doc, static_cast<std::size_t>(-1), Stopped::KeepShown); }

void Model::RebuildUpTo(doc::Document& doc, std::size_t last, Stopped shown) { RebuildSlice(doc, last, shown, -1.0); }

Model::Progress Model::RebuildProgress() const { return {myImpl->sliceDone, myImpl->sliceTotal}; }

bool Model::RebuildSlice(doc::Document& doc, std::size_t last, Stopped shown, double budgetMs) {
    Impl& impl = *myImpl;
    const auto sliceStart = std::chrono::steady_clock::now();
    const bool orderedSketches = std::ranges::any_of(doc.Features(), [](const auto& feature) {
        const auto* extrusion = dynamic_cast<const doc::ExtrudeFeature*>(feature.get());
        return extrusion && extrusion->UsesComputedDepth();
    });
    doc::RecomputeModel(doc, !orderedSketches);

    const std::size_t count = doc.FeatureCount();
    const std::size_t start = FirstToRebuild(doc);
    impl.cachedOrder.resize(count);
    impl.bodiesAfter.resize(count);

    std::vector<Body> bodies = start > 0 ? impl.bodiesAfter[start - 1] : std::vector<Body>{};
    const std::size_t end = last < count ? last + 1 : count;
    if (!impl.slicing || start < impl.sliceFirst) {   // a new rebuild (or an edit went further back)
        impl.sliceFirst = start;
        impl.slicing = true;
    }
    impl.sliceTotal = end > impl.sliceFirst ? end - impl.sliceFirst : 0;
    std::size_t stoppedAt = end;
    for (std::size_t i = start; i < end; ++i) {
        // Out of time (after at least one operation): the rest next time.
        if (budgetMs >= 0 && i > start &&
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sliceStart).count() > budgetMs) {
            stoppedAt = i;
            break;
        }
        impl.sliceDone = i - std::min(i, impl.sliceFirst);
        doc::Feature& f = *doc.Features()[i];
        impl.cachedOrder[i] = f.id;
        impl.tools.erase(f.id);   // set again below if the operation succeeds
        impl.intersections.erase(f.id);
        impl.decorations.erase(f.id);
        impl.sheets.erase(f.id);

        const auto featureStart = std::chrono::steady_clock::now();
        const bool skip = !doc.IsActive(i) || f.suppressed;
        auto* extrusion = dynamic_cast<doc::ExtrudeFeature*>(&f);
        const auto previousDepth = extrusion ? extrusion->computedDepth : std::nullopt;
        if (extrusion) extrusion->computedDepth.reset();
        // Known long work: the hang guard waits for it, the status bar names it.
        if (!skip) mon::Work("Перестроение", f.name, impl.sliceDone, impl.sliceTotal);
        // One failing operation must not take the program down: whatever OCCT
        // or our code throws becomes that operation's error, and the bodies
        // stay as they were before it.
        const std::vector<Body> before = skip ? std::vector<Body>{} : bodies;
        // A crash inside OCCT itself (it happens on some degenerate shapes)
        // costs this operation only: RunGuarded stops it and the part goes on.
        std::string fault;
        const bool survived = skip || guard::RunGuarded([&] { try {
            if (auto* sk = dynamic_cast<doc::SketchFeature*>(&f)) {
                if (orderedSketches) doc::SolveSketch(*sk);
                const bool placed = FollowSupport(*sk, doc, bodies);
                const bool projectedFound = UpdateProjections(*sk, bodies, doc, i, impl.sheets);
                Expected<occt::SketchProfile> profile = occt::BuildProfile(*sk);
                if (profile) {
                    impl.sketches[sk->id] = std::move(*profile);
                } else {
                    impl.sketches.erase(sk->id);
                    sk->status = {FeatureState::Error, profile.GetError().message};
                }
                if (!placed && sk->status.state == FeatureState::Ok)
                    sk->status = {FeatureState::Warning, "Грань эскиза не найдена: эскиз остался на прежнем месте"};
                if (!projectedFound && sk->status.state == FeatureState::Ok)
                    sk->status = {FeatureState::Warning, "Часть проецированных рёбер не найдена: они остались на прежнем месте"};
                // Edges of other parts lost in the assembly, or constraints on a
                // projection that no longer hold: the projection is broken too.
                if (sk->status.state == FeatureState::Ok && sk->HasBrokenProjections())
                    sk->status = {FeatureState::Warning, N_("Проекция потеряла своё ребро или не сходится с эскизом после изменений выше по дереву")};
            } else if (auto* ex = extrusion) {
                ApplySketchSolid(*ex, impl, bodies, ex->status, doc,
                                 [&](const std::vector<TopoDS_Face>& faces, const doc::SketchFeature&, const Frame& frame) {
                                     std::optional<Frame> target;
                                     std::optional<TopoDS_Face> until;
                                     if (ex->extent == doc::ExtentType::ToPlane) {
                                         if (ex->toContext) target = ex->toContext->plane;   // another part's face, as last placed
                                         else if (ex->toPlane) target = PlaneOf(ex->toPlane, doc);
                                         else if (ex->toFace.IsSet() && ex->toFace.curved) {
                                             for (auto it = bodies.rbegin(); it != bodies.rend() && !until; ++it)
                                                 until = occt::ResolveAnyFace(it->shape, ex->toFace);
                                             if (!until) return Expected<TopoDS_Shape>(Error{"Грань «до» не найдена: выберите её заново"});
                                         } else if (ex->toFace.IsSet())
                                             for (auto it = bodies.rbegin(); it != bodies.rend() && !target; ++it)
                                                 target = occt::ResolvePlaneFrame(it->shape, ex->toFace);
                                     }
                                     auto tool = occt::MakeExtrusion(faces, *ex, frame, ThroughAllLength(bodies, frame), target, until);
                                     if (tool && ex->UsesComputedDepth())
                                         ex->computedDepth = MeasureExtrusionDepth(*ex, *tool, bodies, frame);
                                     return tool;
                                 }, ex->UsesComputedDepth() ? &ex->distance : nullptr);
            } else if (auto* rev = dynamic_cast<doc::RevolveFeature*>(&f)) {
                ApplySketchSolid(*rev, impl, bodies, rev->status, doc,
                                 [&](const std::vector<TopoDS_Face>& faces, const doc::SketchFeature& profile, const Frame& frame) {
                                     return occt::MakeRevolution(faces, *rev, profile.sketch, frame);
                                 });
            } else if (auto* fillet = dynamic_cast<doc::FilletFeature*>(&f)) {
                ApplyEdgeFeature(*fillet, bodies, fillet->status,
                                 [&](const TopoDS_Shape& body, const std::vector<TopoDS_Edge>& edges, const auto&, std::string* warning) {
                                     return occt::MakeFillet(body, edges, fillet->radius.value, warning);
                                 });
            } else if (auto* chamfer = dynamic_cast<doc::ChamferFeature*>(&f)) {
                ApplyEdgeFeature(*chamfer, bodies, chamfer->status,
                                 [&](const TopoDS_Shape& body, const std::vector<TopoDS_Edge>& edges,
                                     const std::vector<std::size_t>& kept, std::string* warning) {
                                     occt::ChamferSize size{chamfer->mode, chamfer->distance.value, chamfer->distance2.value,
                                                            chamfer->angle.value, chamfer->flipped, {}};
                                     // Per edge: its own turn of side (the global one is `flipped`).
                                     for (const std::size_t k : kept) size.flips.push_back(chamfer->FlippedAt(k) != chamfer->flipped);
                                     return occt::MakeChamfer(body, edges, size, warning);
                                 });
            } else if (auto* hole = dynamic_cast<doc::HoleFeature*>(&f)) {
                ApplyToBody(bodies, hole->status, "Нет тела, в котором делать отверстие",
                                [&](const TopoDS_Shape& body) { return FaceMiss(body, hole->face); },
                                [&](const TopoDS_Shape& body) -> Expected<TopoDS_Shape> {
                                    // «По эскизу»: the centres of the sketch's circles, on the body's
                                    // flat face in the sketch's plane (facing either way).
                                    if (hole->sketch) {
                                        if (Status s = HoleCentresFromSketch(body, doc, impl, *hole); !s) return s.GetError();
                                    }
                                    const Frame previousPlane = doc::PlaneFrame(hole->face);
                                    // Keep the reference on the face as it is now, so the
                                    // panel draws the centres where the holes are.
                                    if (const auto plane = occt::ResolvePlaneFrame(body, hole->face)) {
                                        const Vec3 n = hole->face.normal;
                                        hole->face.point = hole->face.point + n * (plane->origin - hole->face.point).Dot(n);
                                    }
                                    // Centres held coaxial with a round edge or a cylinder go
                                    // where that axis is now.
                                    if (occt::FollowAxes(body, *hole, previousPlane) > 0)
                                        return Error{"Кромка или цилиндр, с которыми отверстие соосно, не найдены: укажите их заново"};
                                    const Expected<TopoDS_Shape> tools = occt::HoleTools(body, *hole);
                                    if (!tools) return tools.GetError();
                                    impl.tools[hole->id] = {*tools, doc::BooleanOp::Cut, {}};
                                    return occt::ApplyBoolean(body, *tools, doc::BooleanOp::Cut);
                                });
            } else if (auto* shell = dynamic_cast<doc::ShellFeature*>(&f)) {
                if (shell->thickness.HasError()) {
                    shell->status = {FeatureState::Error, shell->thickness.error};
                } else {
                    std::size_t lost = 0;
                    const auto openFaceMiss = [&](const TopoDS_Shape& body) {
                        double miss = 0;   // a closed shell (no faces): the most recent body
                        for (const doc::FaceReference& r : shell->faces) miss += std::min(FaceMiss(body, r), 1e6);
                        return miss;
                    };
                    ApplyToBody(bodies, shell->status, "Нет тела, из которого делать оболочку", openFaceMiss,
                                    [&](const TopoDS_Shape& body) -> Expected<TopoDS_Shape> {
                                        std::vector<TopoDS_Face> open;
                                        for (const doc::FaceReference& r : shell->faces) {
                                            const auto face = r.curved ? occt::ResolveAnyFace(body, r) : occt::ResolveFace(body, r);
                                            if (face) open.push_back(*face);
                                            else ++lost;
                                        }
                                        if (open.empty() && !shell->faces.empty())
                                            return Error{"Грани оболочки не найдены: модель изменилась слишком сильно"};
                                        return occt::MakeShell(body, open, shell->thickness.value, shell->outward);
                                    });
                    if (lost > 0 && shell->status.state == FeatureState::Ok)
                        shell->status = {FeatureState::Warning, std::format("Не найдено граней: {}", lost)};
                }
            } else if (auto* thread = dynamic_cast<doc::ThreadFeature*>(&f)) {
                ApplyThread(*thread, impl, bodies);
            } else if (auto* pattern = dynamic_cast<doc::PatternFeature*>(&f)) {
                if (const auto placements = PatternPlacements(*pattern, doc))
                    ApplyCopies(*pattern, *placements, impl, bodies, pattern->status, doc);
                else
                    pattern->status = {FeatureState::Error, placements.GetError().message};
            } else if (auto* mirror = dynamic_cast<doc::MirrorFeature*>(&f)) {
                const auto placement = MirrorPlacement(*mirror, doc, bodies);
                if (!placement) {
                    mirror->status = {FeatureState::Error, placement.GetError().message};
                } else if (mirror->wholeBody) {
                    // The body and its mirror image, joined (touching halves become one).
                    ApplyToLastBody(bodies, mirror->status, "Нет тела, которое отражать",
                                    [&](const TopoDS_Shape& body) -> Expected<TopoDS_Shape> {
                                        const TopoDS_Shape image = BRepBuilderAPI_Transform(body, *placement, true).Shape();
                                        impl.tools[mirror->id] = {image, doc::BooleanOp::Join, {}};
                                        return occt::ApplyBoolean(body, image, doc::BooleanOp::Join);
                                    });
                } else {
                    ApplyCopies(*mirror, {*placement}, impl, bodies, mirror->status, doc);
                }
            } else if (auto* sweep = dynamic_cast<doc::SweepFeature*>(&f)) {
                const auto* pathSketch = doc.FindAs<doc::SketchFeature>(sweep->path);
                const Expected<TopoDS_Wire> path =
                    pathSketch ? occt::BuildPath(*pathSketch) : Expected<TopoDS_Wire>(Error{"Выберите эскиз траектории"});
                if (!path)
                    sweep->status = {FeatureState::Error, path.GetError().message};
                else
                    ApplySketchSolid(*sweep, impl, bodies, sweep->status, doc,
                                     [&](const std::vector<TopoDS_Face>& faces, const doc::SketchFeature&, const Frame&) {
                                         return occt::MakeSweep(faces, *path);
                                     });
            } else if (auto* coil = dynamic_cast<doc::CoilFeature*>(&f)) {
                ApplySketchSolid(*coil, impl, bodies, coil->status, doc,
                                 [&](const std::vector<TopoDS_Face>& faces, const doc::SketchFeature& profile, const Frame& frame) {
                                     return occt::MakeCoil(faces, *coil, profile.sketch, frame);
                                 });
            } else if (auto* imported = dynamic_cast<doc::ImportFeature*>(&f)) {
                ApplyImported(*imported, impl, bodies);
            } else if (auto* surface = dynamic_cast<doc::SurfaceExtrudeFeature*>(&f)) {
                ApplySurfaceExtrude(*surface, bodies, doc);
            } else if (auto* thicken = dynamic_cast<doc::SurfaceThickenFeature*>(&f)) {
                ApplySurfaceThicken(*thicken, impl, bodies);
            } else if (auto* surfaceLoft = dynamic_cast<doc::SurfaceLoftFeature*>(&f)) {
                ApplySurfaceLoft(*surfaceLoft, bodies, doc);
            } else if (auto* surfaceFill = dynamic_cast<doc::SurfaceFillFeature*>(&f)) {
                ApplySurfaceFill(*surfaceFill, bodies, doc);
            } else if (auto* surfaceSew = dynamic_cast<doc::SurfaceSewFeature*>(&f)) {
                ApplySurfaceSew(*surfaceSew, impl, bodies);
            } else if (auto* surfaceTrim = dynamic_cast<doc::SurfaceTrimFeature*>(&f)) {
                ApplySurfaceTrim(*surfaceTrim, doc, bodies);
            } else if (auto* loft = dynamic_cast<doc::LoftFeature*>(&f)) {
                ApplyLoft(*loft, impl, bodies, doc);
            } else if (auto* wp = dynamic_cast<doc::WorkPlaneFeature*>(&f)) {
                PlaceWorkPlane(*wp, doc, bodies);
            } else if (auto* wa = dynamic_cast<doc::WorkAxisFeature*>(&f)) {
                PlaceWorkAxis(*wa, doc, bodies);
            } else if (auto* wpt = dynamic_cast<doc::WorkPointFeature*>(&f)) {
                PlaceWorkPoint(*wpt, doc, bodies);
            } else if (auto* section = dynamic_cast<doc::SectionFeature*>(&f)) {
                ApplySection(*section, doc, bodies);
            } else if (auto* sheetBase = dynamic_cast<doc::SheetMetalFeature*>(&f)) {
                ApplySheet(*sheetBase, impl, bodies, doc);
            } else if (auto* flange = dynamic_cast<doc::FlangeFeature*>(&f)) {
                ApplyFlange(*flange, impl, bodies, doc, i);
            } else if (auto* sheetCut = dynamic_cast<doc::SheetCutFeature*>(&f)) {
                ApplySheetCut(*sheetCut, impl, bodies, doc, i);
            } else if (f.status.state == FeatureState::NotComputed) {
                f.status = {FeatureState::Error, "Операция этого типа не поддерживается"};
            }
        } catch (const Standard_Failure& failure) {
            bodies = before;
            f.status = {FeatureState::Error, std::format("Ошибка геометрического ядра: {}", failure.GetMessageString())};
        } catch (const std::exception& e) {
            bodies = before;
            f.status = {FeatureState::Error, std::format("Внутренняя ошибка: {}", e.what())};
        } }, &fault);
        if (!survived) {
            bodies = before;
            f.status = {FeatureState::Error, "Геометрическое ядро не смогло выполнить операцию (сбой внутри OpenCASCADE): измените параметры или геометрию"};
            log::Error("{}: OCCT fault ({}) — operation skipped", f.name, fault);
        }
        if (f.status.state == FeatureState::Error) {
            log::Warn("{}: {}", f.name, f.status.message);
            // An operation that failed changes nothing: no half-applied cut
            // (the first of two bodies already cut), and nothing for a
            // pattern or a mirror to copy — "копируются операции без ошибок".
            if (!skip) bodies = before;
            impl.tools.erase(f.id);
        }
        if (extrusion) {
            if (f.status.state == FeatureState::Error) extrusion->computedDepth.reset();
            if (previousDepth != extrusion->computedDepth) doc.EvaluateParameters();
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - featureStart).count();
        if (!skip) impl.costMs[f.id] = ms;
        if (ms > 50) log::Info("Rebuild: {} took {:.0f} ms", f.name, ms);
        impl.bodiesAfter[i] = bodies;
    }

    if (stoppedAt < end) {   // a slice: the part shown stays until the rebuild is done
        doc.KeepDirtyFrom(stoppedAt);
        impl.sliceDone = stoppedAt - std::min(stoppedAt, impl.sliceFirst);
        return false;
    }
    impl.slicing = false;
    impl.sliceDone = impl.sliceTotal = 0;
    mon::WorkDone();
    // The visible result is the state at the end-of-part marker (or, while
    // an operation is edited, right after it).
    if (end < count) {
        doc.KeepDirtyFrom(end);
        if (shown == Stopped::ShowAtStop) {
            impl.bodies = end > 0 ? impl.bodiesAfter[end - 1] : std::vector<Body>{};
            impl.bodiesSet = true;
        }
    } else {
        const std::size_t marker = std::min(doc.EndMarker(), count);
        impl.bodies = marker > 0 ? impl.bodiesAfter[marker - 1] : std::vector<Body>{};
        impl.bodiesSet = true;
        doc.ClearDirty();
    }
    impl.infos.clear();
    for (const Body& b : impl.bodies) impl.infos.push_back({b.id, b.name, b.surface});
    // Drawings of features deleted or past the end-of-part marker go.
    std::erase_if(impl.decorations, [&](const auto& d) {
        const int i = doc.IndexOf(d.first);
        return i < 0 || !doc.IsActive(static_cast<std::size_t>(i));
    });
    ++impl.revision;
    return true;
}

std::size_t Model::FirstToRebuild(const doc::Document& doc) const {
    // Cached results are reused up to the first changed feature, as long as
    // the order of features has not changed before that point.
    const std::size_t start = std::min(doc.DirtyFrom(), doc.FeatureCount());
    for (std::size_t i = 0; i < start; ++i)
        if (i >= myImpl->cachedOrder.size() || myImpl->cachedOrder[i] != doc.Features()[i]->id) return i;
    return start;
}

double Model::EstimateRebuildMs(const doc::Document& doc, std::size_t last) const {
    constexpr double kNeverBuilt = 1000.0;
    const std::size_t count = doc.FeatureCount();
    const std::size_t end = last < count ? last + 1 : count;
    double total = 0;
    for (std::size_t i = FirstToRebuild(doc); i < end; ++i) {
        const doc::Feature& f = *doc.Features()[i];
        if (!doc.IsActive(i) || f.suppressed) continue;
        const auto it = myImpl->costMs.find(f.id);
        total += it != myImpl->costMs.end() ? it->second : kNeverBuilt;
    }
    return total;
}

Model Model::Fork(std::size_t start) const {
    const Impl& a = *myImpl;
    Model fork;
    Impl& b = *fork.myImpl;
    b.cachedOrder = a.cachedOrder;
    b.bodiesAfter.resize(a.bodiesAfter.size());
    b.costMs = a.costMs;
    b.revision = a.revision;   // `bodies` stays empty: the shown ones are not the fork's to touch
    start = std::min(start, a.bodiesAfter.size());

    // Every shape the rebuild can start from, copied in one go so shapes
    // that shared parts still share them in the copy.
    TopoDS_Compound all;
    BRep_Builder builder;
    builder.MakeCompound(all);
    const auto add = [&](const TopoDS_Shape& s) {
        if (!s.IsNull()) builder.Add(all, s);
    };
    if (start > 0)
        for (const Body& body : a.bodiesAfter[start - 1])
            if (!body.mesh) add(body.shape);   // a mesh never changes: shared, not copied (Copy drops its triangles)
    for (const auto& [id, tool] : a.tools) {
        add(tool.shape);
        add(tool.cuts);
    }
    for (const auto& [id, profile] : a.sketches)
        for (const TopoDS_Face& face : profile.faces) add(face);
    BRepBuilderAPI_Copy copier(all, true, false);
    const auto copied = [&](const TopoDS_Shape& s) {
        if (s.IsNull()) return s;
        TopoDS_Shape image = copier.ModifiedShape(s);
        image.Orientation(s.Orientation());
        return image;
    };

    if (start > 0)
        for (const Body& body : a.bodiesAfter[start - 1])
            b.bodiesAfter[start - 1].push_back({body.id, body.name, body.mesh ? body.shape : copied(body.shape), body.mesh, body.surface});
    for (const auto& [id, tool] : a.tools) b.tools[id] = {copied(tool.shape), tool.op, copied(tool.cuts)};
    for (const auto& [id, profile] : a.sketches) {
        occt::SketchProfile& p = b.sketches[id];
        p.frame = profile.frame;
        p.regions = profile.regions;
        for (const TopoDS_Face& face : profile.faces) p.faces.push_back(TopoDS::Face(copied(face)));
    }
    b.sheets = a.sheets;   // plain data, no shapes
    return fork;
}

void Model::Adopt(Model&& fork, std::size_t start) {
    Impl& a = *myImpl;
    Impl& b = *fork.myImpl;
    a.cachedOrder = b.cachedOrder;
    a.bodiesAfter.resize(b.bodiesAfter.size());
    for (std::size_t i = start; i < b.bodiesAfter.size(); ++i) a.bodiesAfter[i] = std::move(b.bodiesAfter[i]);
    // What the features from `start` on made; earlier ones keep their own shapes.
    for (std::size_t i = start; i < b.cachedOrder.size(); ++i) {
        const ObjectId id = b.cachedOrder[i];
        const auto take = [id](auto& to, auto& from) {
            if (const auto it = from.find(id); it != from.end()) to[id] = std::move(it->second);
            else to.erase(id);
        };
        take(a.tools, b.tools);
        take(a.intersections, b.intersections);
        take(a.sketches, b.sketches);
        take(a.copyPreviews, b.copyPreviews);
        take(a.decorations, b.decorations);
        take(a.sheets, b.sheets);
    }
    std::erase_if(a.decorations, [&](const auto& d) { return std::ranges::find(a.cachedOrder, d.first) == a.cachedOrder.end(); });
    a.costMs = std::move(b.costMs);
    if (b.bodiesSet) {   // otherwise the part shown stays as it was
        a.bodies = std::move(b.bodies);
        a.infos = std::move(b.infos);
    }
    a.slicing = false;
    a.sliceDone = a.sliceTotal = 0;
    a.revision = std::max(a.revision, b.revision) + 1;
}

std::uint64_t Model::Revision() const { return myImpl->revision; }

const std::vector<BodyInfo>& Model::Bodies() const { return myImpl->infos; }

ObjectId Model::BodyNearest(Vec3 point) const {
    const TopoDS_Vertex probe = BRepBuilderAPI_MakeVertex(gp_Pnt(point.x, point.y, point.z));
    ObjectId best;
    double bestDistance = 1e300;
    for (const Body& b : myImpl->bodies) {
        if (b.mesh) {
            if (const double d = occt::MeshDistance(b.shape, gp_Pnt(point.x, point.y, point.z)); d < bestDistance) {
                best = b.id;
                bestDistance = d;
            }
            continue;
        }
        BRepExtrema_DistShapeShape distance(probe, b.shape);
        if (!distance.IsDone() || distance.Value() >= bestDistance) continue;
        best = b.id;
        bestDistance = distance.Value();
    }
    return best;
}

std::optional<Bounds> Model::BoundingBox() const {
    Bnd_Box box;
    for (const Body& b : myImpl->bodies) BRepBndLib::Add(b.shape, box);
    if (box.IsVoid()) return std::nullopt;
    double xmin, ymin, zmin, xmax, ymax, zmax;
    box.Get(xmin, ymin, zmin, xmax, ymax, zmax);
    return Bounds{{xmin, ymin, zmin}, {xmax, ymax, zmax}};
}

const std::vector<SketchRegion>* Model::Regions(ObjectId sketchFeature) const {
    const auto it = myImpl->sketches.find(sketchFeature);
    return it != myImpl->sketches.end() ? &it->second.regions : nullptr;
}

Expected<ProjectedCurve> Model::ProjectEdge(const doc::EdgeReference& edge, const Frame& plane, std::size_t featureIndex) const {
    const auto& after = myImpl->bodiesAfter;
    if (featureIndex == 0 || featureIndex > after.size()) return Error{"Нет тела, с которого проецировать"};
    const TopoDS_Shape bodies = AllExactBodies(after[featureIndex - 1], true);
    if (bodies.IsNull()) return Error{"Нет тела, с которого проецировать"};
    const std::optional<TopoDS_Edge> found = occt::ResolveEdges({edge}, bodies, nullptr, nullptr, true).front();
    if (!found) return Error{"Ребро не найдено"};
    return occt::ProjectEdge(*found, plane);
}

Expected<std::vector<ProjectedCurve>> Model::ProjectEdges(const std::vector<doc::EdgeReference>& edges,
                                                          const Frame& plane, std::size_t featureIndex) const {
    const auto& after = myImpl->bodiesAfter;
    if (featureIndex == 0 || featureIndex > after.size() || edges.empty())
        return Error{"Нет рёбер, с которых проецировать"};
    const TopoDS_Shape bodies = AllExactBodies(after[featureIndex - 1], true);
    if (bodies.IsNull()) return Error{"Нет тела, с которого проецировать"};
    try {
        const auto found = occt::ResolveEdges(edges, bodies, nullptr, nullptr, true, true);
        std::vector<ProjectedCurve> out;
        out.reserve(found.size());
        for (const auto& edge : found) {
            if (!edge) return Error{"Ребро изменилось или неоднозначно — выберите заново"};
            auto curve = occt::ProjectEdge(*edge, plane);
            if (!curve) return curve.GetError();
            out.push_back(std::move(*curve));
        }
        return out;
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка проекции: {}", failure.GetMessageString())};
    }
}

bool Model::ProjectionFaceMatches(const doc::FaceReference& face, const Frame& plane, std::size_t featureIndex) const {
    const auto& after = myImpl->bodiesAfter;
    if (featureIndex == 0 || featureIndex > after.size()) return false;
    const auto body = AllExactBodies(after[featureIndex - 1], true);
    if (body.IsNull()) return false;
    try {
        const auto actual = occt::ResolvePlaneFrame(body, face);
        return actual && actual->normal.Dot(plane.normal) > 1.0 - 1e-8 &&
               std::abs((actual->origin - plane.origin).Dot(plane.normal)) < 1e-5;
    } catch (const Standard_Failure&) {
        return false;
    }
}

std::vector<ProjectedCurve> Model::ProjectSection(const Frame& plane, std::size_t featureIndex) const {
    const auto& after = myImpl->bodiesAfter;
    if (featureIndex == 0 || featureIndex > after.size()) return {};
    std::vector<ProjectedCurve> out;
    for (const Body& b : after[featureIndex - 1]) {
        std::vector<ProjectedCurve> cut = b.mesh ? occt::SectionMesh(b.shape, plane) : occt::ProjectSection(b.shape, plane);
        out.insert(out.end(), cut.begin(), cut.end());
    }
    return out;
}

Expected<RevolvedProjection> Model::ProjectRevolved(const doc::FaceReference& face, const Frame& plane, std::size_t featureIndex,
                                                     bool fullTurnOnly) const {
    const auto& after = myImpl->bodiesAfter;
    if (featureIndex == 0 || featureIndex > after.size()) return Error{"Нет тела, с которого проецировать"};
    // Picked points on a curved tessellation can sit slightly off the B-rep.
    // Keep the nearest face across all bodies in that case.
    const Body* body = nullptr;
    std::optional<TopoDS_Face> source;
    double bestMiss = std::numeric_limits<double>::infinity();
    for (auto it = after[featureIndex - 1].rbegin(); it != after[featureIndex - 1].rend(); ++it) {
        if (!it->IsSolidTarget()) continue;
        const std::optional<TopoDS_Face> found = occt::ResolveAnyFace(it->shape, face);
        if (!found) continue;
        const double miss = DistanceTo(*found, face.point);
        if (miss >= bestMiss) continue;
        bestMiss = miss;
        source = found;
        body = &*it;
        if (miss < 1e-7) break;
    }
    if (!source) return Error{"Грань не найдена"};
    return occt::ProjectRevolved(body->shape, *source, plane, fullTurnOnly);
}

int Model::MaterialSide(const Frame& frame, const std::vector<Vec2>& samples, std::size_t featureIndex) const {
    const auto& after = myImpl->bodiesAfter;
    if (featureIndex == 0 || featureIndex > after.size() || after[featureIndex - 1].empty() || samples.empty()) return 0;
    const std::vector<Body>& bodies = after[featureIndex - 1];
    constexpr double reach = 1e8;   // mm: any body of a model, however far beside the plane
    std::vector<std::unique_ptr<BRepClass3d_SolidClassifier>> classifiers;
    for (const Body& b : bodies)
        if (b.IsSolidTarget()) classifiers.push_back(std::make_unique<BRepClass3d_SolidClassifier>(b.shape));
    const auto inside = [&](Vec3 p) {
        for (auto& c : classifiers) {
            c->Perform(gp_Pnt(p.x, p.y, p.z), 1e-7);
            if (c->State() == TopAbs_IN) return true;
        }
        return false;
    };
    // Nearest crossing of the bodies' surface along the ray from `at` (none: infinity).
    std::vector<std::unique_ptr<IntCurvesFace_ShapeIntersector>> rays;
    for (const Body& b : bodies) {
        if (!b.IsSolidTarget()) continue;
        rays.push_back(std::make_unique<IntCurvesFace_ShapeIntersector>());
        rays.back()->Load(b.shape, 1e-7);
    }
    const auto nearest = [&](Vec3 at, Vec3 dir) {
        double best = std::numeric_limits<double>::infinity();
        const gp_Lin line(gp_Pnt(at.x, at.y, at.z), gp_Dir(dir.x, dir.y, dir.z));
        for (auto& r : rays) {
            r->Perform(line, 1e-6, reach);
            if (!r->IsDone()) continue;
            for (int i = 1; i <= r->NbPnt(); ++i) best = std::min(best, r->WParameter(i));
        }
        return best;
    };
    // Each sample votes for the side where material starts: right at the
    // plane (a sketch on a face), else the side the bodies are met first
    // (a plane beside them). In the body on both sides: for neither.
    int votes = 0;
    constexpr double kNear = 0.01;
    for (const Vec2 s : samples) {
        const Vec3 at = frame.ToWorld(s);
        const bool up = inside(at + frame.normal * kNear), down = inside(at - frame.normal * kNear);
        if (up != down) {
            votes += up ? 1 : -1;
            continue;
        }
        if (up) continue;
        const double ahead = nearest(at, frame.normal), behind = nearest(at, frame.normal * -1.0);
        if (ahead < behind) ++votes;
        else if (behind < ahead) --votes;
    }
    return votes > 0 ? 1 : votes < 0 ? -1 : 0;
}

std::optional<SheetInfo> Model::Sheet(const doc::Document& doc, ObjectId base) const {
    const auto& features = doc.Features();
    for (std::size_t k = features.size(); k-- > 0;) {
        const doc::Feature& g = *features[k];
        if (!doc.IsActive(k) || g.suppressed || !IsSheetOperationOf(g, base)) continue;
        if (const auto it = myImpl->sheets.find(g.id); it != myImpl->sheets.end()) return it->second;
    }
    return std::nullopt;
}

std::optional<SheetInfo> Model::SheetBefore(const doc::Document& doc, ObjectId base, std::size_t index) const {
    const auto& features = doc.Features();
    for (std::size_t k = std::min(index, features.size()); k-- > 0;) {
        const doc::Feature& g = *features[k];
        if (!doc.IsActive(k) || g.suppressed || !IsSheetOperationOf(g, base)) continue;
        if (const auto it = myImpl->sheets.find(g.id); it != myImpl->sheets.end()) return it->second;
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<SheetInfo> Model::SheetAt(ObjectId operation) const {
    if (const auto it = myImpl->sheets.find(operation); it != myImpl->sheets.end()) return it->second;
    return std::nullopt;
}

std::optional<MassProperties> Model::Properties() const {
    if (myImpl->bodies.empty()) return std::nullopt;
    GProp_GProps volume, surface;
    Bnd_Box box;
    // Meshes are measured by their triangles (BRepGProp needs surfaces).
    double meshVolume = 0.0, meshArea = 0.0;
    gp_XYZ meshMoment(0, 0, 0);
    for (const Body& b : myImpl->bodies) {
        if (b.mesh) {
            const occt::MeshProperties mesh = occt::MeasureMesh(b.shape);
            meshVolume += mesh.volume;
            meshMoment += mesh.centre.XYZ() * mesh.volume;
            meshArea += mesh.area;
            box.Add(mesh.box);
            continue;
        }
        // BRepGProp overwrites its output, so each body is measured alone
        // and added to the totals.
        GProp_GProps bodyVolume, bodySurface;
        MaterialVolume(b, bodyVolume);
        BRepGProp::SurfaceProperties(b.shape, bodySurface);
        volume.Add(bodyVolume);
        surface.Add(bodySurface);
        BRepBndLib::AddOptimal(b.shape, box, false);      // exact, not padded by tolerances
    }
    if (box.IsVoid()) return std::nullopt;
    MassProperties p;
    p.volume = volume.Mass() + meshVolume;
    p.area = surface.Mass() + meshArea;
    gp_XYZ centre = volume.Mass() > 0 ? volume.CentreOfMass().XYZ() * volume.Mass() : gp_XYZ(0, 0, 0);
    centre += meshMoment;
    if (std::abs(p.volume) > 1e-12) centre /= p.volume;
    p.centre = {centre.X(), centre.Y(), centre.Z()};
    double xmin, ymin, zmin, xmax, ymax, zmax;
    box.Get(xmin, ymin, zmin, xmax, ymax, zmax);
    p.bounds = {{xmin, ymin, zmin}, {xmax, ymax, zmax}};
    return p;
}

const std::vector<Interference>& Model::Interferences() const {
    Impl& m = *myImpl;
    if (m.interferenceRevision == m.revision) return m.interferences;
    m.interferences.clear();
    m.overlaps.clear();
    m.interferenceRevision = m.revision;
    std::vector<Bnd_Box> boxes(m.bodies.size());
    // An assembly component may flatten to a compound containing both
    // sheets and solid material. Interference concerns the material only:
    // skipping that entire component would silently miss real collisions.
    std::vector<TopoDS_Shape> material(m.bodies.size());
    for (std::size_t i = 0; i < m.bodies.size(); ++i) {
        const Body& body = m.bodies[i];
        if (body.mesh) continue;
        if (!body.HasSurface()) material[i] = body.shape;
        else {
            TopoDS_Compound solids;
            BRep_Builder builder;
            builder.MakeCompound(solids);
            bool any = false;
            for (TopExp_Explorer e(body.shape, TopAbs_SOLID); e.More(); e.Next()) {
                builder.Add(solids, e.Current());
                any = true;
            }
            if (any) material[i] = solids;
        }
        if (!material[i].IsNull()) BRepBndLib::Add(material[i], boxes[i]);
    }
    for (std::size_t i = 0; i < m.bodies.size(); ++i)
        for (std::size_t j = i + 1; j < m.bodies.size(); ++j) {
            if (material[i].IsNull() || material[j].IsNull()) continue;   // no material to share
            if (boxes[i].IsOut(boxes[j])) continue;
            try {
                BRepAlgoAPI_Common common(material[i], material[j]);
                if (!common.IsDone()) continue;
                GProp_GProps props;
                BRepGProp::VolumeProperties(common.Shape(), props);
                if (props.Mass() < 1e-6) continue;   // only touching
                const gp_Pnt c = props.CentreOfMass();
                m.interferences.push_back({i, j, props.Mass(), {c.X(), c.Y(), c.Z()}});
                m.overlaps.push_back(common.Shape());
            } catch (const Standard_Failure&) {
                // a pair OCCT cannot intersect is left out rather than failing the check
            }
        }
    return m.interferences;
}

ObjectId Model::FeatureAt(Vec3 point, const doc::Document& doc, std::size_t beforeIndex) const {
    const TopoDS_Vertex probe = BRepBuilderAPI_MakeVertex(gp_Pnt(point.x, point.y, point.z));
    // A clicked point lies on the displayed triangles, not the exact
    // surface: allow for the tessellation (a small share of the model size).
    double tolerance = 0.05;
    if (const auto bounds = BoundingBox()) tolerance = std::max(tolerance, (bounds->max - bounds->min).Length() * 0.003);
    for (std::size_t i = std::min(beforeIndex, doc.FeatureCount()); i-- > 0;) {
        const ObjectId id = doc.Features()[i]->id;
        const auto tool = myImpl->tools.find(id);
        if (tool == myImpl->tools.end()) continue;
        // Face by face: measured against a solid, a point inside it counts
        // as on it (and OCCT 8 can crash in that inside test).
        for (const TopoDS_Shape* s : {&tool->second.shape, &tool->second.cuts}) {
            if (s->IsNull()) continue;
            Bnd_Box box;
            BRepBndLib::Add(*s, box);
            box.Enlarge(tolerance);
            if (box.IsOut(gp_Pnt(point.x, point.y, point.z))) continue;
            for (TopExp_Explorer e(*s, TopAbs_FACE); e.More(); e.Next()) {
                BRepExtrema_DistShapeShape distance(probe, e.Current());
                if (distance.IsDone() && distance.Value() < tolerance) return id;
            }
        }
    }
    return {};
}

double Model::Volume() const {
    double volume = 0.0;
    for (const Body& b : myImpl->bodies) {
        if (b.mesh) {
            volume += occt::MeasureMesh(b.shape).volume;
            continue;
        }
        GProp_GProps props;
        MaterialVolume(b, props);
        volume += props.Mass();
    }
    return volume;
}

std::string GeometryKernelVersion() { return std::string("OpenCASCADE ") + OCC_VERSION_COMPLETE; }

bool PlaceProjectedCurve(sketch::Sketch& sk, ObjectId curve, const ProjectedCurve& projected) {
    return PlaceProjectedCurves(sk, {{curve, projected}}).front();
}

std::vector<bool> PlaceProjectedCurves(sketch::Sketch& sk, const std::vector<std::pair<ObjectId, ProjectedCurve>>& curves) {
    // An edge has a direction, a sketch line has its start and end: after a
    // rebuild the same edge may come the other way round. Put as it came,
    // the line's ends swapped places and dragged every curve sharing them —
    // an arc's end 50 mm away, a sketch of projections "contradicting"
    // itself with no constraint in it. So each line takes the way round that
    // agrees with what the other curves put at its ends; where nothing else
    // is at an end, with where the end was.
    struct Target {
        std::size_t item;
        Vec2        at;
    };
    std::unordered_map<ObjectId, std::vector<Target>> wanted;   // point -> what the curves want of it
    const auto want = [&](std::size_t item, ObjectId point, Vec2 at) { wanted[point].push_back({item, at}); };
    std::vector<int> reversed(curves.size(), -1);   // lines: -1 undecided, 0 as it came, 1 the other way
    // The two ends of a line or of an open spline (what may come reversed).
    const auto endsOf = [&](ObjectId curve) -> std::optional<std::pair<ObjectId, ObjectId>> {
        if (const sketch::Line* l = sk.FindLine(curve)) return std::pair{l->start, l->end};
        if (const sketch::Spline* s = sk.FindSpline(curve); s && !s->Closed() && s->points.size() >= 2)
            return std::pair{s->points.front(), s->points.back()};
        return std::nullopt;
    };
    for (std::size_t i = 0; i < curves.size(); ++i) {
        const auto& [curve, pc] = curves[i];
        if (pc.kind == ProjectedCurve::Kind::Line || pc.kind == ProjectedCurve::Kind::Spline) {
            if (endsOf(curve)) reversed[i] = 0;
            continue;
        }
        if (pc.kind == ProjectedCurve::Kind::Circle) {
            if (const sketch::Circle* c = sk.FindCircle(curve)) want(i, c->center, pc.centre);
        } else if (pc.kind == ProjectedCurve::Kind::Arc) {
            if (const sketch::Arc* a = sk.FindArc(curve)) {
                want(i, a->center, pc.centre);
                want(i, a->start, pc.start);
                want(i, a->end, pc.end);
            }
        } else if (const sketch::Ellipse* e = sk.FindEllipse(curve)) {
            want(i, e->center, pc.centre);
            want(i, e->major, pc.start);
            want(i, e->minor, pc.end);
        }
    }
    // How far an end at `at` is from what the others want of `point`.
    const auto misfit = [&](std::size_t self, ObjectId point, Vec2 at) {
        double best = -1;
        if (const auto it = wanted.find(point); it != wanted.end())
            for (const Target& t : it->second)
                if (t.item != self) {
                    const double d = (t.at - at).Length();
                    best = best < 0 ? d : std::min(best, d);
                }
        if (best >= 0) return best;
        const sketch::Point* p = sk.FindPoint(point);
        return p ? (p->pos - at).Length() : 0.0;
    };
    // Lines decide in turns: one next to an arc first, then those next to
    // them, until nothing changes (a few rounds even for long chains).
    for (int round = 0; round < 8; ++round) {
        bool changed = false;
        for (std::size_t i = 0; i < curves.size(); ++i) {
            if (reversed[i] < 0) continue;
            const auto [first, last] = *endsOf(curves[i].first);
            const ProjectedCurve& pc = curves[i].second;
            const double asCame = misfit(i, first, pc.start) + misfit(i, last, pc.end);
            const double turned = misfit(i, first, pc.end) + misfit(i, last, pc.start);
            const int now = turned + 1e-9 < asCame ? 1 : 0;
            if (round > 0 && now == reversed[i]) continue;
            // Replace what this line wanted of its ends.
            for (ObjectId point : {first, last}) std::erase_if(wanted[point], [&](const Target& t) { return t.item == i; });
            want(i, first, now ? pc.end : pc.start);
            want(i, last, now ? pc.start : pc.end);
            changed = changed || now != reversed[i];
            reversed[i] = now;
        }
        if (!changed && round > 0) break;
    }
    std::vector<bool> out(curves.size(), false);
    for (std::size_t i = 0; i < curves.size(); ++i) {
        ProjectedCurve pc = curves[i].second;
        if (reversed[i] == 1) {
            std::swap(pc.start, pc.end);
            std::reverse(pc.points.begin(), pc.points.end());
        }
        out[i] = PlaceProjected(sk, curves[i].first, pc);
    }
    return out;
}

bool CurveMatches(const sketch::Sketch& sk, ObjectId curve, const ProjectedCurve& pc, double tolerance) {
    const auto at = [&](ObjectId point, Vec2 want) {
        const sketch::Point* p = sk.FindPoint(point);
        return p && (p->pos - want).Length() <= tolerance;
    };
    switch (pc.kind) {
        case ProjectedCurve::Kind::Line:   // either way round: a line has no direction of its own
            if (const sketch::Line* l = sk.FindLine(curve))
                return (at(l->start, pc.start) && at(l->end, pc.end)) || (at(l->start, pc.end) && at(l->end, pc.start));
            return false;
        case ProjectedCurve::Kind::Circle:
            if (const sketch::Circle* c = sk.FindCircle(curve)) return at(c->center, pc.centre) && std::abs(c->radius - pc.radius) <= tolerance;
            return false;
        case ProjectedCurve::Kind::Arc:
            if (const sketch::Arc* a = sk.FindArc(curve)) return at(a->center, pc.centre) && at(a->start, pc.start) && at(a->end, pc.end);
            return false;
        case ProjectedCurve::Kind::Ellipse:
            if (const sketch::Ellipse* e = sk.FindEllipse(curve)) return at(e->center, pc.centre) && at(e->major, pc.start) && at(e->minor, pc.end);
            return false;
        case ProjectedCurve::Kind::Spline:
            if (const sketch::Spline* s = sk.FindSpline(curve); s && s->points.size() >= 2 && pc.points.size() >= 2) {
                const std::vector<Vec2> want = ResampleAlong(pc.points, s->points.size());
                bool asCame = true, turned = true;
                for (std::size_t i = 0; i < want.size(); ++i) {
                    asCame = asCame && at(s->points[i], want[i]);
                    turned = turned && at(s->points[i], want[want.size() - 1 - i]);
                }
                return asCame || turned;
            }
            return false;
    }
    return false;
}

} // namespace bz::kernel
