#include "app/drawing/DrawingViews.h"

#include "app/AssemblyState.h"
#include "app/Materials.h"
#include "app/Session.h"
#include "app/Workspace.h"
#include "app/drawing/DrawingState.h"
#include "core/I18n.h"
#include "core/PathText.h"
#include "document/JsonIO.h"
#include "kernel/AssemblyReadApi.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace bz::app {

namespace dw = bz::drawing;

namespace {

std::string ViewKey(const std::string& sourceKey, const dw::View& view) {
    std::string key = sourceKey + "|" + std::string(dw::DirectionId(view.direction));
    if (view.section) {   // a section: its plane and sight too
        const dw::SectionCut& c = *view.section;
        key += std::format("|{},{},{}|{},{},{}|{},{},{}", c.point.x, c.point.y, c.point.z, c.eye.x, c.eye.y, c.eye.z, c.up.x, c.up.y, c.up.z);
    }
    return key;
}

} // namespace

/// A model read here from its file (not open in a tab).
struct DrawingViews::Source {
    std::unique_ptr<Session>        session;
    std::filesystem::file_time_type written{};
    std::chrono::steady_clock::time_point checked{};
    std::string                     problem;
};

DrawingViews::~DrawingViews() {
    if (myJob.valid()) myJob.wait();
}

DrawingViews& DrawingViews::Of(DrawingState& d) {
    if (!d.views) d.views = std::make_shared<DrawingViews>();
    return *d.views;
}

std::filesystem::path DrawingViews::ModelFile(const DrawingState& d, ObjectId model) {
    for (const dw::ModelRef& m : d.drawing.models)
        if (m.id == model) {
            const std::filesystem::path p = PathFromUtf8(m.path);
            if (p.is_absolute() || d.savedAt.empty()) return p.lexically_normal();
            return (d.savedAt.parent_path() / p).lexically_normal();
        }
    return {};
}

Session* DrawingViews::SessionOf(Workspace& ws, DrawingState& d, ObjectId id, std::string& sourceKey, std::string& problem) {
    const std::filesystem::path file = ModelFile(d, id);
    if (file.empty()) {
        problem = Tr("Модели этого вида нет в чертеже");
        return nullptr;
    }
    // Open in a tab: as it is now, edits included (a part or an assembly).
    for (const auto& s : ws.sessions)
        if (!s->drawing && !s->path.empty() && SameFile(s->path, file)) {
            sourceKey = std::format("tab:{}:{}:{}", ToUtf8(file), s->instanceId, s->model.Revision());
            return s.get();
        }
    // Else read from the file; again when it is written anew (looked at every two seconds).
    const std::string name = ToUtf8(file);
    std::unique_ptr<Source>& src = mySources[name];
    if (!src) src = std::make_unique<Source>();
    const auto now = std::chrono::steady_clock::now();
    if (!src->session || now - src->checked > std::chrono::seconds(2)) {
        src->checked = now;
        std::error_code ec;
        const auto written = std::filesystem::last_write_time(file, ec);
        if (ec) {
            src->session.reset();
            src->problem = Trf("Нет файла модели «{}»", ToUtf8(file.filename()));
        } else if (!src->session || written != src->written) {
            src->written = written;
            Expected<std::unique_ptr<Session>> loaded = Workspace::LoadSession(file, nullptr);
            if (!loaded) {
                src->session.reset();
                src->problem = Trf("Модель «{}» не открылась: {}", ToUtf8(file.filename()), Tr(loaded.GetError().message));
            } else if ((*loaded)->drawing) {
                src->session.reset();
                src->problem = Tr("Вид чертежа из другого чертежа не строится");
            } else {
                src->session = std::move(*loaded);
                src->session->path = file;   // an assembly finds its parts beside it
                src->session->RebuildNow();
                src->problem.clear();
            }
        } else if (src->session->assembly) {
            src->session->RebuildNow();   // its parts read again if they changed on disk
        }
    }
    if (!src->session) {
        problem = src->problem;
        return nullptr;
    }
    sourceKey = std::format("file:{}:{}:{}:{}", name, src->written.time_since_epoch().count(), src->session->instanceId, src->session->model.Revision());
    return src->session.get();
}

void DrawingViews::Start(const dw::View& view, const std::string& key, const kernel::ViewShapes& shapes) {
    const dw::ViewBasis b = dw::BasisOf(view);
    std::optional<kernel::CutPlane> cut;
    if (view.section) cut = kernel::CutPlane{view.section->point, view.section->eye};
    myJobView = view.id;
    myJobKey = key;
    myJob = std::async(std::launch::async, [shapes, b, cut] { return shapes.Project(b.eye, b.up, cut); });
}

void DrawingViews::Poll() {
    if (!myJob.valid() || myJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    Expected<kernel::ProjectedLines> result = myJob.get();
    Entry& e = myEntries[myJobView];
    e.key = myJobKey;
    if (!result) {
        e.ready = false;
        e.lines = {};
        e.problem = Tr(result.GetError().message);
        return;
    }
    e.sectionShapes = std::move(result->sectionShapes);
    e.ready = true;
    e.problem.clear();
    e.lines.visible = std::move(result->visible);
    e.lines.hidden = std::move(result->hidden);
    e.lines.marks.clear();
    for (const auto& m : result->marks) e.lines.marks.push_back({m.center, m.radius});
    e.lines.axes.clear();
    for (const auto& a : result->axes) e.lines.axes.push_back({a.a, a.b});
    e.lines.sections = std::move(result->sections);
}

const dw::ViewLines* DrawingViews::Lines(Workspace& ws, DrawingState& d, const dw::View& view) {
    Poll();
    Entry& e = myEntries[view.id];
    std::string sourceKey, problem;
    Session* session = SessionOf(ws, d, view.model, sourceKey, problem);
    const kernel::Model* model = session ? &session->model : nullptr;
    if (!model) {
        e.ready = false;
        e.key.clear();
        e.problem = problem;
        return nullptr;
    }
    const std::string key = ViewKey(sourceKey, view);
    if (e.key == key) return e.ready ? &e.lines : nullptr;
    const bool computing = myJob.valid() && myJobView == view.id && myJobKey == key;
    if (!computing && !myJob.valid()) {
        const kernel::ViewShapes shapes = Shapes(ws, d, view.model);
        if (shapes.Empty()) {
            e.ready = false;
            e.key = key;
            e.problem = Tr("В модели нет тел");
            return nullptr;
        }
        e.problem.clear();
        Start(view, key, shapes);
    }
    // Meanwhile the lines it had (a model being edited), if any.
    return e.ready ? &e.lines : nullptr;
}

kernel::ViewShapes DrawingViews::Shapes(Workspace& ws, DrawingState& d, ObjectId model, std::string* key, std::string* problem) {
    std::string sourceKey, why;
    Session* session = SessionOf(ws, d, model, sourceKey, why);
    if (!session) {
        if (problem) *problem = why;
        return {};
    }
    // The bodies copied once per model state, shared by its views and dimensions.
    const std::string file = ToUtf8(ModelFile(d, model));
    auto& [shapesKey, shapes] = myShapes[file];
    if (shapesKey != sourceKey) {
        shapesKey = sourceKey;
        shapes = kernel::ViewShapes::Of(session->model);
    }
    if (key) *key = sourceKey;
    if (shapes.Empty() && problem) *problem = Tr("В модели нет тел");
    return shapes;
}

namespace {

dw::ModelEdge ToDrawing(const kernel::ModelEdge& e) {
    dw::ModelEdge out;
    out.kind = e.kind == kernel::ModelEdge::Kind::Line     ? dw::ModelEdge::Kind::Line
               : e.kind == kernel::ModelEdge::Kind::Circle ? dw::ModelEdge::Kind::Circle
                                                           : dw::ModelEdge::Kind::Other;
    out.a = e.a;
    out.b = e.b;
    out.center = e.center;
    out.axis = e.axis;
    out.radius = e.radius;
    return out;
}

} // namespace

std::vector<std::optional<dw::ModelEdge>> DrawingViews::Edges(Workspace& ws, DrawingState& d, const dw::View& view,
                                                              const std::vector<dw::Json>& refs) {
    std::string key;
    const kernel::ViewShapes shapes = Shapes(ws, d, view.model, &key);
    if (shapes.Empty()) return std::vector<std::optional<dw::ModelEdge>>(refs.size());
    // Legacy references describe the original solid. New section references
    // describe the topology of the cut solid used to draw this particular view.
    const auto isSectionRef = [](const dw::Json& ref) {
        const auto* edge = dw::LinearEdge(ref);
        return edge && edge->contains("sectionEdge");
    };
    const kernel::ViewShapes* cut = nullptr;
    if (std::any_of(refs.begin(), refs.end(), isSectionRef)) {
        if (!view.section || !Lines(ws, d, view)) return std::vector<std::optional<dw::ModelEdge>>(refs.size());
        key = ViewKey(key, view);
        const Entry& entry = myEntries.at(view.id);
        if (entry.key != key || !entry.sectionShapes) return std::vector<std::optional<dw::ModelEdge>>(refs.size());
        cut = entry.sectionShapes.get();
    }
    std::string text = std::to_string(view.id.value);
    for (const dw::Json& r : refs) text += r.dump();
    Found& f = myFound[text];
    if (f.key == key && f.edges.size() == refs.size()) return f.edges;
    f.key = key;
    f.edges.assign(refs.size(), std::nullopt);
    for (bool onSection : {false, true}) {
        std::vector<doc::EdgeReference> parsed;
        std::vector<std::size_t> indices;
        for (std::size_t i = 0; i < refs.size(); ++i) {
            if (isSectionRef(refs[i]) != onSection) continue;
            doc::EdgeReference ref;
            const auto* edge = dw::LinearEdge(refs[i]);
            if (!edge || !doc::json_io::Read(onSection ? edge->at("sectionEdge") : *edge, ref)) continue;
            parsed.push_back(ref);
            indices.push_back(i);
        }
        if (parsed.empty()) continue;
        const auto found = (onSection ? *cut : shapes).Resolve(parsed);
        for (std::size_t i = 0; i < found.size(); ++i)
            if (found[i]) f.edges[indices[i]] = ToDrawing(*found[i]);
    }
    return f.edges;
}

std::optional<dw::ModelEdge> DrawingViews::EdgeAt(Workspace& ws, DrawingState& d, const dw::View& view, Vec2 sheetPoint, double tolerance,
                                                  dw::Json& ref) {
    return EdgeAt(ws, d, view, sheetPoint, tolerance, ref, false);
}

std::optional<dw::ModelEdge> DrawingViews::EdgeAt(Workspace& ws, DrawingState& d, const dw::View& view, Vec2 sheetPoint,
                                                  double tolerance, dw::Json& ref, bool linear) {
    std::string sourceKey;
    const kernel::ViewShapes shapes = Shapes(ws, d, view.model, &sourceKey);
    if (shapes.Empty()) return std::nullopt;
    const kernel::ViewShapes* topology = &shapes;
    std::optional<kernel::SectionEdgeFilter> section;
    if (view.section) {
        const dw::ViewLines* lines = Lines(ws, d, view);
        if (!lines || myEntries.at(view.id).key != ViewKey(sourceKey, view)) return std::nullopt;
        topology = myEntries.at(view.id).sectionShapes.get();
        if (!topology) return std::nullopt;
        section = kernel::SectionEdgeFilter{
            lines->visible,
            view.hidden ? std::span<const std::vector<Vec2>>(lines->hidden) : std::span<const std::vector<Vec2>>{}
        };
    }
    const dw::ViewBasis b = dw::BasisOf(view);
    const double s = view.scale.Value();
    const auto reference = [&](const kernel::PickedEdge& hit) {
        const auto raw = doc::json_io::ToJson(hit.ref);
        return section ? dw::Json{{"sectionEdge", raw}} : raw;
    };
    std::optional<dw::CenterPick> center;
    if (linear && view.axes) {
        const auto* lines = Lines(ws, d, view);
        if (lines && myEntries.at(view.id).key == ViewKey(sourceKey, view))
            center = dw::PickCenterLine(view, *lines, sheetPoint, tolerance);
    }
    // A real contour at the same distance takes priority over an axis.
    const double radius = center ? center->distance : tolerance;
    if (const auto hit = topology->EdgeAt(b.eye, b.up, dw::ViewPointOf(view, sheetPoint), radius / s, section ? &*section : nullptr)) {
        const auto edge = ToDrawing(hit->edge);
        ref = linear ? dw::LinearEnd(view, edge, reference(*hit), sheetPoint, tolerance) : reference(*hit);
        return edge;
    }
    if (!center) return std::nullopt;
    // The witness comes from the current view's projected cylinders, never
    // from a guessed point on the sheet or a body removed by the section.
    const Vec3 axis = center->kind == "axis" ? dw::UnprojectPoint(view, center->direction).Normalized() : b.eye;
    const auto rim = topology->CircleAt(b.eye, b.up, center->point, axis, 1e-4);
    if (!rim) return std::nullopt;
    const auto edge = ToDrawing(rim->edge);
    ref = dw::LinearReference(reference(*rim), std::string(center->kind));
    if (!dw::SupportOf(view, edge, ref)) return std::nullopt;
    return edge;
}

std::string DrawingViews::Problem(ObjectId view) const {
    const auto it = myEntries.find(view);
    if (it == myEntries.end() || (!it->second.ready && it->second.problem.empty())) return Tr("Вид считается…");
    return it->second.problem;
}

void DrawingViews::Finish(Workspace& ws, DrawingState& d) {
    for (const dw::Sheet& sheet : d.drawing.sheets)
        for (const dw::View& v : dw::ViewsOf(sheet))
            for (int guard = 0; guard < 1000; ++guard) {
                Lines(ws, d, v);
                if (!myJob.valid()) break;
                myJob.wait();
                Poll();
            }
}

std::optional<kernel::Bounds> DrawingViews::ModelBounds(Workspace& ws, DrawingState& d, ObjectId model, std::string* problem) {
    std::string key, why;
    Session* session = SessionOf(ws, d, model, key, why);
    const kernel::Model* m = session ? &session->model : nullptr;
    if (!m) {
        if (problem) *problem = why;
        return std::nullopt;
    }
    auto box = m->BoundingBox();
    if (!box && problem) *problem = Tr("В модели нет тел");
    return box;
}

namespace {

/// Mass in kilograms as the title block writes it: «0,125», «1,25», «12,5», «125».
std::string MassText(double kg) {
    if (kg <= 0) return {};
    const int decimals = kg >= 100 ? 0 : kg >= 10 ? 1 : kg >= 1 ? 2 : 3;
    std::string s = std::format("{:.{}f}", kg, decimals);
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    for (char& c : s)
        if (c == '.') c = ',';
    return s;
}

/// kg of `volume` mm³ of `material`; 0 when its density is not known.
double Mass(double volume, const std::string& material) {
    const Material* m = FindMaterial(material);
    return m ? volume * m->density * 1e-6 : 0.0;
}

std::string SizeText(dw::SheetSize size) { return std::format("А{}", std::string(dw::SizeId(size)).substr(1)); }

} // namespace

ObjectId DrawingViews::ModelOfSheet(const DrawingState& d, const dw::Sheet& sheet) {
    if (sheet.kind == dw::SheetKind::Specification) return sheet.model;
    for (const dw::View& v : dw::ViewsOf(sheet)) return v.model;
    return d.drawing.models.empty() ? ObjectId{} : d.drawing.models.front().id;
}

dw::Fields DrawingViews::AutoFields(Workspace& ws, DrawingState& d, const dw::Sheet& sheet) {
    dw::Fields out;
    // The scale of the sheet: of its first (main) view.
    if (sheet.kind == dw::SheetKind::Drawing)
        for (const dw::View& v : dw::ViewsOf(sheet)) {
            out[dw::field::kScale] = dw::ScaleText(v.scale);
            break;
        }
    const ObjectId model = ModelOfSheet(d, sheet);
    if (!model) return out;
    std::string key, problem;
    Session* s = SessionOf(ws, d, model, key, problem);
    if (!s) return out;
    key += std::format("|content:{}",s->ContentRevision());
    Properties& p = myProperties[model];
    if (p.key != key) {
        p = {};
        p.key = key;
        const std::string stem = ToUtf8(ModelFile(d, model).stem());
        if (s->assembly) {
            p.assembly = true;
            const assembly::Assembly& a = s->assembly->assembly;
            p.fields[dw::field::kName] = a.info.name.empty() ? stem : a.info.name;
            p.fields[dw::field::kDesignation] = a.info.designation;
            // The mass of an assembly: of its components, each of its own material.
            const kernel::AssemblyReader reader(a, s->assembly->geometry);
            double kg = 0;
            bool known = true;
            for (const kernel::ComponentRecord& c : reader.Components()) {
                const auto bodies = reader.BodiesOf(c.id);
                if (!bodies) continue;
                const double m = Mass(bodies->Volume(), c.material) * std::max(1, c.quantity);
                if (m <= 0) known = false;
                kg += m;
            }
            if (known) p.fields[dw::field::kMass] = MassText(kg);
        } else {
            const doc::PartInfo& info = s->doc.info;
            p.fields[dw::field::kName] = info.name.empty() ? stem : info.name;
            p.fields[dw::field::kDesignation] = info.designation;
            p.fields[dw::field::kMaterial] = info.material;
            p.fields[dw::field::kMass] = MassText(Mass(s->model.Volume(), info.material));
        }
    }
    for (const auto& [k, v] : p.fields) out[k] = v;
    // ГОСТ 2.102: the assembly drawing is «… СБ»; its specification is the assembly itself.
    if (p.assembly && sheet.kind == dw::SheetKind::Drawing && !out[dw::field::kDesignation].empty())
        out[dw::field::kDesignation] += " СБ";
    return out;
}

std::vector<dw::SpecRow> DrawingViews::SpecRows(Workspace& ws, DrawingState& d, const dw::Sheet& sheet) {
    if (sheet.kind != dw::SheetKind::Specification || !sheet.model) return {};
    std::string key, problem;
    Session* s = SessionOf(ws, d, sheet.model, key, problem);
    if (!s || !s->assembly) return {};
    // The assembly drawing in this file: the format of its first sheet with views of the assembly.
    std::string format;
    for (const dw::Sheet& other : d.drawing.sheets)
        if (other.kind == dw::SheetKind::Drawing)
            for (const dw::View& v : dw::ViewsOf(other))
                if (v.model == sheet.model && format.empty()) format = SizeText(other.size);
    Properties& p = myProperties[sheet.model];
    const std::string rowsKey = key + std::format("|content:{}|",s->ContentRevision()) + format;
    if (p.rowsKey == rowsKey) return p.rows;
    const assembly::Assembly& a = s->assembly->assembly;
    dw::SpecInput in;
    in.designation = a.info.designation;
    in.drawingFormat = format;
    const kernel::AssemblyReader reader(a, s->assembly->geometry);
    for (const kernel::ComponentRecord& r : reader.Components()) {
        dw::SpecComponent c;
        c.path = r.path;
        c.designation = r.designation;
        c.name = r.name;
        c.quantity = r.quantity;
        for (const assembly::Component& comp : a.components)
            if (comp.id == r.id) {
                c.position = comp.properties.position;
                c.note = comp.properties.note;
            }
        in.components.push_back(std::move(c));
    }
    p.rows = dw::SpecRows(in);
    p.rowsKey = rowsKey;
    return p.rows;
}

DrawingViews::Positions& DrawingViews::PositionsOf(Workspace& ws, DrawingState& d, ObjectId model) {
    Positions& p = myPositions[model];
    std::string key, problem;
    Session* s = SessionOf(ws, d, model, key, problem);
    if (!s || !s->assembly) {
        p = {};
        return p;
    }
    if (p.key == key) return p;
    p = {};
    p.key = key;
    const assembly::Assembly& a = s->assembly->assembly;
    const kernel::AssemblyReader reader(a, s->assembly->geometry);
    // The numbers as the specification gives them (DrawingViews::SpecRows builds it the same way).
    dw::SpecInput in;
    std::vector<ObjectId> ids;
    for (const kernel::ComponentRecord& r : reader.Components()) {
        dw::SpecComponent c;
        c.path = r.path;
        c.designation = r.designation;
        c.name = r.name;
        c.quantity = r.quantity;
        for (const assembly::Component& comp : a.components)
            if (comp.id == r.id) {
                c.position = comp.properties.position;
                c.note = comp.properties.note;
            }
        in.components.push_back(std::move(c));
        ids.push_back(r.id);
        if (const auto box = reader.BoundsOf(r.id); box && r.hasGeometry && r.visible) {
            Part part{r.id, r.path, r.placement, {}};
            part.box.Include(box->min);
            part.box.Include(box->max);
            p.parts.push_back(std::move(part));
        }
    }
    const std::vector<std::string> numbers = dw::SpecPositions(in);
    for (std::size_t i = 0; i < ids.size() && i < numbers.size(); ++i) p.numbers[ids[i]] = numbers[i];
    return p;
}

std::vector<DrawingViews::Part> DrawingViews::Parts(Workspace& ws, DrawingState& d, ObjectId model) {
    return PositionsOf(ws, d, model).parts;
}

std::optional<dw::BalloonTarget> DrawingViews::BalloonTarget(Workspace& ws, DrawingState& d, const dw::View& view,
                                                             const dw::Balloon& balloon) {
    const Positions& p = PositionsOf(ws, d, view.model);
    const auto number = p.numbers.find(balloon.component);
    if (number == p.numbers.end()) return std::nullopt;
    for (const Part& part : p.parts)
        if (part.id == balloon.component) return dw::BalloonTarget{number->second, part.placement.Point(balloon.point)};
    return std::nullopt;   // hidden or without geometry: its dot is nowhere
}

dw::SheetContent DrawingViews::Content(Workspace& ws, DrawingState& d) {
    dw::SheetContent c;
    c.lines = [this, &ws, &d](const dw::Sheet&, const dw::View& v) { return Lines(ws, d, v); };
    c.fields = [this, &ws, &d](const dw::Sheet& s) { return AutoFields(ws, d, s); };
    c.spec = [this, &ws, &d](const dw::Sheet& s) { return SpecRows(ws, d, s); };
    c.edges = [this, &ws, &d](const dw::Sheet&, const dw::View& v, const std::vector<dw::Json>& refs) { return Edges(ws, d, v, refs); };
    c.balloon = [this, &ws, &d](const dw::Sheet&, const dw::View& v, const dw::Balloon& b) { return BalloonTarget(ws, d, v, b); };
    return c;
}

} // namespace bz::app
