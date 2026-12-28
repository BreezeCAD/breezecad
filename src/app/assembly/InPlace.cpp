#include "app/assembly/InPlace.h"
#include "document/ExtrudeFeature.h"

#include "app/assembly/AssemblyUi.h"
#include "app/features/OperationEditors.h"
#include "app/sketch/SketchEditor.h"
#include "app/viewport/ViewPrompt.h"
#include "assembly/AssemblyFile.h"
#include "assembly/SaveTransaction.h"
#include "assembly/Handoff.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Monitor.h"
#include "core/PathText.h"
#include "core/AtomicFile.h"
#include "core/Version.h"
#include "document/BzcFile.h"
#include "document/Origin.h"
#include "document/SketchFeature.h"
#include "platform/FileDialogs.h"
#include "platform/Paths.h"
#include "ui/Widgets.h"
#include "kernel/Model.h"

#include <algorithm>
#include <format>
#include <map>
#include <fstream>
#include <set>

namespace bz::app {
namespace {

using assembly::Component;
using assembly::Placement;

/// A camera as seen from coordinates moved by `p` (part → assembly: p is the
/// component's placement; assembly → part: its inverse).
render::CameraState Moved(const render::CameraState& c, const Placement& p) {
    render::CameraState out = c;
    out.eye = p.Point(c.eye);
    out.center = p.Point(c.center);
    out.up = p.Direction(c.up).Normalized();
    return out;
}

/// The part session edited in place in the document in front, with its assembly.
struct InPlace {
    Session*            part = nullptr;
    Session*            assembly = nullptr;
    const Component*    component = nullptr;
};

InPlace Current(AppContext& app) {
    InPlace out;
    Session* s = app.Doc();
    if (!s || !s->host || !s->host->assembly || app.workspace.ShowsHome()) return out;
    out.part = s;
    out.assembly = s->host;
    out.component = s->host->assembly->assembly.FindComponent(s->inPlaceOf);
    return out;
}

/// A file name without characters file systems refuse.
std::string SafeName(std::string name) {
    for (char& ch : name)
        if (std::string_view("/\\:*?\"<>|").find(ch) != std::string_view::npos) ch = '_';
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    return name.empty() ? std::string("Деталь") : name;
}

/// The name a new part gets by default: "Деталь1", "Деталь2"... not used yet
/// by a component of this assembly or a part made in it.
std::string NextPartName(const AssemblyState& st) {
    for (int n = 1;; ++n) {
        const std::string name = Trf("Деталь{}", n);
        const bool taken = std::ranges::any_of(st.assembly.components, [&](const Component& c) {
            return c.name.starts_with(name + ":");
        }) || std::ranges::any_of(st.parts, [&](const AssemblyState::PartEdit& e) {
            return e.session && e.session->doc.info.name == name;
        });
        if (!taken) return name;
    }
}

const std::string kGenerator = std::string("BreezeCAD ") + Version();

} // namespace

// --- editing in place -------------------------------------------------------------

bool EditingInPlace(AppContext& app) { return Current(app).part != nullptr; }

bool EditInPlace(AppContext& app, Session& as, ObjectId id, std::string* why) {
    if (!as.assembly) return false;
    AssemblyState& st = *as.assembly;
    const Component* c = st.assembly.FindComponent(id);
    if (!c) return false;
    if (st.inPlace == id && st.InPlaceSession()) return true;
    if (st.inPlace) ReturnToAssembly(app);   // another part was being edited: back first

    // Whatever was going on in the assembly stops (unconfirmed picks are dropped).
    if (OperationEditor* open = app.ops.Active()) open->Cancel(app, as);
    st.creating = {};
    st.dropping = {};
    st.drag = {};
    st.pickingAxis = {};
    st.offer = {};

    const std::filesystem::path file = assembly::ResolvePartPath(as.path, c->path);
    AssemblyState::PartEdit* edit = st.EditOf(file);
    if (!edit) {
        // The same file in a tab of its own would go on with its own copy:
        // whichever is saved last would replace the other's work.
        for (const auto& tab : app.workspace.sessions)
            if (!tab->path.empty() && SameFile(tab->path, file)) {
                const std::string message = Trf("Деталь «{}» открыта во вкладке — закройте её, чтобы править её в сборке",
                                                ToUtf8(file.filename()));
                app.notes.Info(message);
                if (why) *why = message;
                return false;
            }
        std::vector<std::string> warnings;
        Expected<std::unique_ptr<Session>> loaded = Workspace::LoadSession(file, &warnings);
        if (!loaded) {
            const std::string message = Trf("Деталь «{}» не открылась: {}", ToUtf8(file.filename()), Tr(loaded.GetError().message));
            app.notes.Error(message);
            if (why) *why = message;
            return false;
        }
        for (const std::string& w : warnings) app.notes.Info(Tr(w));
        (*loaded)->path = file;   // its name in the tree and the title; it is written with the assembly
        st.parts.push_back({file, std::move(*loaded), false});
        edit = &st.parts.back();
        st.geometry.UsePartInMemory(file, &edit->session->doc, &edit->session->model);
    }
    Session& part = *edit->session;
    // As it all is now: if the part changes, coming back is one undo step.
    st.inPlaceStart = {file, st.Snapshot(), doc::DocumentToJson(part.doc)};
    part.host = &as;
    part.inPlaceOf = id;
    part.SetMeshQuality(app.settings.graphics);
    part.RebuildNow();   // the assembly shows it from memory from now on
    // The view stays where it was: the assembly's camera seen from the part.
    const render::CameraState camera = as.hasCamera ? as.camera : app.viewport.Camera();
    part.camera = Moved(camera, c->placement.Inverse());
    part.hasCamera = true;
    st.inPlace = id;
    st.selected = {};
    app.shell.ribbonTab = RibbonTab::Model;
    app.shell.leftTab = LeftTab::Tree;
    mon::Action("assembly", "правка на месте: " + c->name);
    log::Info("Editing {} in place in {}", ToUtf8(file.filename()), as.Title());
    return true;
}

void ReturnToAssembly(AppContext& app) {
    const InPlace now = Current(app);
    if (!now.part) return;
    Session& part = *now.part;
    Session& as = *now.assembly;
    // Nothing is thrown away: an open operation is applied, a sketch finished.
    app.ops.Commit(app, part);
    if (part.mode == EditMode::Sketch) app.sketch.Finish(app, part);
    if (part.mode == EditMode::PickPlane) part.mode = EditMode::Model;
    part.RebuildNow();
    if (now.component) {
        as.camera = Moved(part.hasCamera ? part.camera : app.viewport.Camera(), now.component->placement);
        as.hasCamera = true;
        as.assembly->selected = now.component->id;
    }
    part.inPlaceOf = {};
    AssemblyState& st = *as.assembly;
    st.inPlace = {};
    // The edit is one step of the assembly: undo takes the part back and the
    // positions with it (not the part's edit with the old positions).
    if (!st.inPlaceStart.file.empty() && doc::DocumentToJson(part.doc) != st.inPlaceStart.part)
        st.RecordPartEdit("Правка детали на месте", std::move(st.inPlaceStart.assembly), st.inPlaceStart.file,
                          std::move(st.inPlaceStart.part));
    st.inPlaceStart = {};
    // Left on purpose: the sketches «Ручное редактирование» was going to open are not forced on.
    st.manual = {};
    app.shell.ribbonTab = RibbonTab::Model;
    app.shell.leftTab = LeftTab::Tree;
    mon::Action("assembly", "возврат в сборку");
}

void DrawInPlaceBar(AppContext& app, Session& part, float width) {
    if (!part.host) return;
    ui::Ui& ui = app.ui;
    const ui::ThemeColors& c = ui.C();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ui.S(74);
    dl->AddRectFilled(p, {p.x + width, p.y + h}, ui::ToU32(c.accent.WithAlpha(0.08f)));
    dl->AddLine({p.x, p.y + h - 1}, {p.x + width, p.y + h - 1}, ui::ToU32(c.dividerSoft));
    const std::string where = Trf("Правка в сборке «{}»", part.host->Title());
    ui::FittedText(dl, ui.fonts.strong, ui.S(12), {p.x + ui.S(14), p.y + ui.S(9)}, p.x + width - ui.S(10), ui::ToU32(c.accent),
                   where.c_str());
    ImGui::SetCursorScreenPos({p.x + ui.S(14), p.y + ui.S(32)});
    if (ui::PrimaryButton(ui, "##return-to-assembly", Tr("Вернуться в сборку"), nullptr, {width - ui.S(28), ui.S(32)}))
        app.Later([&app] { ReturnToAssembly(app); });
    ui::ItemTooltip(ui, Tr("Закончить правку детали: остальные компоненты снова доступны. "
                           "Изменения детали сохраняются вместе со сборкой"));
    ImGui::SetCursorScreenPos({p.x, p.y + h});
}

// --- a new part in the assembly ---------------------------------------------------

std::filesystem::path NewPartFile(const Session& session, const std::string& name) {
    const std::string safe = SafeName(name);
    if (session.path.empty()) {
        // Not saved yet: a scratch file; the first save copies it beside the
        // assembly as "<name> - <assembly>.bzc".
        return platform::AutosaveDir() / "new-parts" / session.autosaveKey / PathFromUtf8(safe + ".bzc");
    }
    const std::string stem = ToUtf8(session.path.stem());
    const std::string wanted = std::format("{} - {}.bzc", safe, stem);
    std::filesystem::path file = platform::NewFileBeside(session.path, wanted);
    if (file.empty()) file = session.path.parent_path() / PathFromUtf8(wanted);
    // Not on disk yet, but maybe already given to another new part in memory.
    const AssemblyState& st = *session.assembly;
    for (int n = 2; std::ranges::any_of(st.parts, [&](const AssemblyState::PartEdit& e) { return e.file == file; }); ++n)
        file = session.path.parent_path() / PathFromUtf8(std::format("{} - {} ({}).bzc", safe, stem, n));
    return file;
}

void StartCreatePart(AppContext& app) {
    Session* s = app.Doc();
    if (!s || !s->assembly || app.workspace.ShowsHome()) return;
    AssemblyState& st = *s->assembly;
    if (OperationEditor* open = app.ops.Active()) open->Cancel(app, *s);
    st.creating = {};
    st.dropping = {};
    st.pickingAxis = {};
    st.newPart = {true, NextPartName(st)};
    app.shell.leftTab = LeftTab::Tree;
}

bool CreatingPart(AppContext& app) {
    Session* s = app.Doc();
    return s && s->assembly && s->assembly->newPart.active;
}

namespace {

/// The constraints that hold a part just made on `plane` where it is (see
/// CreatePartAt). False when the plane is not square to the axes of the part
/// it is on: nothing is added then.
bool ConstrainNewPart(AssemblyState& st, ObjectId part, const assembly::GeometryRef& plane, const Placement& placed,
                      const Placement& host) {
    namespace o = doc::origin;
    const ObjectId on = plane.component;
    struct Pair {
        assembly::GeometryRef first, second;
        bool                  flush;
    };
    std::vector<Pair> pairs;
    const auto partPlane = [&](ObjectId id) { return *assembly::OriginGeometry(part, id); };
    pairs.push_back({plane, partPlane(o::kPlaneXY), true});
    // The part's YZ and XZ: each with the plane of `on` square to the same axis.
    for (const auto& [mine, axis] : {std::pair{o::kPlaneYZ, Vec3{1, 0, 0}}, std::pair{o::kPlaneXZ, Vec3{0, 1, 0}}}) {
        const Vec3 normal = placed.Direction(axis);
        bool found = false;
        for (const auto& [theirs, theirAxis] :
             {std::pair{o::kPlaneYZ, Vec3{1, 0, 0}}, std::pair{o::kPlaneXZ, Vec3{0, 1, 0}}, std::pair{o::kPlaneXY, Vec3{0, 0, 1}}}) {
            const double along = normal.Dot(host.Direction(theirAxis));
            if (std::abs(std::abs(along) - 1.0) > 1e-9) continue;
            // The planes are one (the part's origin lies on that part's origin line).
            if (std::abs((placed.translation - host.translation).Dot(normal)) > 1e-6) continue;
            pairs.push_back({*assembly::OriginGeometry(on, theirs), partPlane(mine), along > 0});
            found = true;
            break;
        }
        if (!found) return false;
    }
    for (const Pair& p : pairs) {
        assembly::Constraint c;
        c.type = assembly::ConstraintType::Mate;
        c.first = p.first;
        c.second = p.second;
        c.flipped = p.flush;   // Mate: flipped is flush (normals the same way)
        c.value = 0.0;
        st.assembly.AddConstraint(c);
    }
    return true;
}

} // namespace

ObjectId CreatePartAt(AppContext& app, Session& session, const std::string& typed, const assembly::GeometryRef& plane,
                      bool startSketch) {
    if (!session.assembly) return {};
    AssemblyState& st = *session.assembly;
    std::string name = typed;
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.empty()) name = NextPartName(st);
    if (plane.kind != assembly::GeometryKind::Plane) {
        app.notes.Info(Tr("Новая деталь начинается на плоской грани или плоскости"));
        return {};
    }

    // The part's own file, by the rule for parts of assemblies.
    const std::filesystem::path file = NewPartFile(session, name);
    auto part = std::make_unique<Session>();
    part->doc.units.length = static_cast<LengthUnit>(app.settings.newPartLength);
    part->doc.info.name = name;
    part->path = file;
    part->untitledName = name;

    // Its XY plane lies on the picked plane, its Z out of it (the sketch looks
    // at the face, an extrusion grows out of it): what Inventor does. Its
    // origin and X line up with the part it is made on (the foot of that
    // part's origin on the plane, its X laid into the plane): the new
    // sketch's coordinates read as the neighbour's do.
    const Placement at = st.assembly.PlacementOf(plane.component);
    const Vec3 z = at.Direction(plane.direction).Normalized();
    const Vec3 base = at.translation;
    const Vec3 origin = base + z * (at.Point(plane.origin) - base).Dot(z);
    Vec3 x = at.Direction({1, 0, 0});
    x = x - z * x.Dot(z);
    if (x.Length() < 1e-6) x = at.Direction({0, 1, 0}) - z * at.Direction({0, 1, 0}).Dot(z);
    const Placement placed{assembly::Rotation::FromXZ(x.Normalized(), z), origin};

    st.Checkpoint(N_("Создание детали"));
    Component& c = st.assembly.AddComponent(assembly::RelativePartPath(session.path, file), name, placed);
    const ObjectId id = c.id;
    // Placed by constraints, as in Inventor, and fully: its XY flush with the
    // face, its YZ and XZ flush with the planes of the part it is made on (its
    // origin is that part's origin dropped onto the face, its X that part's X:
    // the planes meet there). It goes with that part, and does not slide or
    // turn (one flush alone left it free to — and drift with what it drew from).
    // A face not square to that part's axes has no such planes: fixed then.
    if (!ConstrainNewPart(st, id, plane, placed, at)) st.assembly.FindComponent(id)->grounded = true;
    st.parts.push_back({file, std::move(part), true});
    AssemblyState::PartEdit& edit = st.parts.back();
    edit.session->RebuildNow();
    st.geometry.UsePartInMemory(file, &edit.session->doc, &edit.session->model);
    st.newPart = {};
    mon::Action("assembly", "создание детали: " + name);
    log::Info("Created part {} in {}", ToUtf8(file.filename()), session.Title());

    // Straight into it, with a sketch on its XY plane: draw the first shape.
    if (!EditInPlace(app, session, id) || !startSketch) return id;
    Session* edited = st.InPlaceSession();
    if (!edited) return id;
    const doc::SketchPlacement sketchOn{doc::origin::kPlaneXY, *doc::origin::PlaneFrame(doc::origin::kPlaneXY), false, {}};
    app.Later([&app, edited, sketchOn] {
        if (app.Doc() == edited && edited->mode == EditMode::Model) app.sketch.CreateAndEdit(app, *edited, sketchOn);
    });
    return id;
}

void DrawCreatePartPanel(AppContext& app, Session& session, float width) {
    ui::Ui& ui = app.ui;
    AssemblyState& st = *session.assembly;
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ui.S(40);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddText(ui.fonts.strong, ui.S(13), {p.x + ui.S(14), p.y + (h - ui.S(13)) / 2 - ui.S(1)}, ui::ToU32(ui.C().text),
                    Tr("Создать деталь"));
        dl->AddLine({p.x, p.y + h - 1}, {p.x + width, p.y + h - 1}, ui::ToU32(ui.C().dividerSoft));
        ImGui::Dummy({width, h});
    }
    const float inner = width - ui.S(28);
    ImGui::SetCursorPos({ui.S(14), ImGui::GetCursorPosY() + ui.S(14)});
    ImGui::BeginGroup();
    ui::FieldLabel(ui, Tr("Имя детали"));
    ui::TextField(ui, "##new-part-name", st.newPart.name, inner, Tr("Деталь1"), ImGui::IsWindowAppearing());
    ImGui::Dummy({0, ui.S(8)});
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(ui.C().textSecondary));
    ImGui::TextUnformatted(Tr("Щёлкните по плоской грани компонента — на ней начнётся эскиз новой детали. "
                              "Или выберите плоскость начала координат в дереве."));
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::Dummy({0, ui.S(6)});
    {
        const std::string file = ToUtf8(NewPartFile(session, st.newPart.name.empty() ? NextPartName(st) : st.newPart.name).filename());
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
        ImGui::PushStyleColor(ImGuiCol_Text, ui::ToU32(ui.C().textSecondary));
        const std::string text = session.path.empty() ? std::string(Tr("Файл детали появится рядом со сборкой при её сохранении"))
                                                      : Trf("Файл: {}", file);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
    }
    ImGui::Dummy({0, ui.S(10)});
    if (st.assembly.components.empty()) {
        // An empty assembly: the first part starts on the assembly's XY.
        if (ui::PrimaryButton(ui, "##new-part-xy", Tr("На плоскости XY сборки"), "Enter", {inner, ui.S(32)}) ||
            (ui::EnterPressed(false) && !ImGui::IsAnyItemActive())) {
            const std::string name = st.newPart.name;
            const assembly::GeometryRef xy = *assembly::OriginGeometry(assembly::kAssemblyOrigin, doc::origin::kPlaneXY);
            app.Later([&app, &session, name, xy] { CreatePartAt(app, session, name, xy); });
        }
        ImGui::Dummy({0, ui.S(6)});
    }
    if (ui::SecondaryButton(ui, "##new-part-cancel", Tr("Отмена"), "Esc", {inner, ui.S(32)})) st.newPart = {};
    ImGui::EndGroup();
}

bool CreatePartInViewport(AppContext& app, Session& session, const ViewportFrame& vf) {
    AssemblyState& st = *session.assembly;
    if (!st.newPart.active) return false;
    DrawViewPrompt(app.ui, ImGui::GetWindowDrawList(), vf,
                   Tr("Создать деталь: щёлкните по плоской грани — на ней начнётся эскиз (Esc — отмена)"),
                   app.ui.C().textSecondary);
    if (!vf.hovered || !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return true;
    const auto hit = app.viewport.Pick(vf.ToLocal(ImGui::GetMousePos()));
    if (!hit || !hit->body) return true;
    const std::optional<assembly::GeometryRef> g =
        st.geometry.GeometryAt(st.assembly, hit->body, hit->point, kernel::AssemblyPick::Face);
    if (!g || g->kind != assembly::GeometryKind::Plane) {
        app.notes.Info(Tr("Новая деталь начинается на плоской грани или плоскости"));
        return true;
    }
    const std::string name = st.newPart.name;
    const assembly::GeometryRef plane = *g;
    app.Later([&app, &session, name, plane] { CreatePartAt(app, session, name, plane); });
    return true;
}

bool CreatePartPickElement(AppContext& app, Session& session, ObjectId component, ObjectId element) {
    AssemblyState& st = *session.assembly;
    if (!st.newPart.active) return false;
    const std::optional<assembly::GeometryRef> g = st.geometry.ElementGeometry(component, element);
    if (!g || g->kind != assembly::GeometryKind::Plane) {
        app.notes.Info(Tr("Новая деталь начинается на плоской грани или плоскости"));
        return true;
    }
    const std::string name = st.newPart.name;
    const assembly::GeometryRef plane = *g;
    app.Later([&app, &session, name, plane] { CreatePartAt(app, session, name, plane); });
    return true;
}

// --- saving with the assembly -------------------------------------------------------

bool WriteCreatedParts(Session& as, const std::vector<std::vector<ObjectId>>& users, std::string& error) {
    if (!as.assembly) return true;
    for (std::size_t i = 0; i < as.assembly->parts.size(); ++i) {
        AssemblyState::PartEdit& e = as.assembly->parts[i];
        if (!e.created || !e.session) continue;
        // Its component undone (or deleted): no file for it; it stays in
        // memory in case a redo brings the component back.
        if (i >= users.size() || users[i].empty()) continue;
        std::error_code ec;
        std::filesystem::create_directories(e.file.parent_path(), ec);
        e.session->RebuildNow();
        if (const Status s = doc::SaveBzc(e.session->doc, e.file, kGenerator, kernel::GeometryKernelVersion()); !s) {
            error = std::format("Деталь «{}» не записана: {}", ToUtf8(e.file.filename()), s.GetError().message);
            return false;
        }
        if (!platform::FileWritten(e.file)) {
            error = std::format("Деталь «{}» не попала в папку проектов", ToUtf8(e.file.filename()));
            return false;
        }
    }
    return true;
}

std::vector<std::vector<ObjectId>> PartUsers(const Session& as, const std::filesystem::path& file) {
    std::vector<std::vector<ObjectId>> out;
    if (!as.assembly) return out;
    for (const AssemblyState::PartEdit& e : as.assembly->parts) {
        std::vector<ObjectId> ids;
        for (const Component& c : as.assembly->assembly.components) {
            const std::filesystem::path p = assembly::ResolvePartPath(file, c.path);
            if (p == e.file || SameFile(p, e.file)) ids.push_back(c.id);
        }
        out.push_back(std::move(ids));
    }
    return out;
}

bool WriteEditedParts(Session& as, const std::vector<std::vector<ObjectId>>& users, const std::filesystem::path& target,
                      std::string& error) {
    if (!as.assembly) return true;
    AssemblyState& st = *as.assembly;
    std::vector<std::size_t> unused;
    for (std::size_t i = 0; i < st.parts.size() && i < users.size(); ++i) {
        AssemblyState::PartEdit& e = st.parts[i];
        // Where its components refer to now: beside the assembly.
        std::optional<std::filesystem::path> now;
        for (ObjectId id : users[i])
            if (const Component* c = st.assembly.FindComponent(id)) {
                now = assembly::ResolvePartPath(target, c->path);
                break;
            }
        if (!now) {
            // No component uses it any more (deleted): nothing to write. A
            // part made here stays in memory (a redo may bring it back);
            // one read from its file is let go (the file still has it).
            if (!e.created && e.session.get() != st.InPlaceSession()) unused.push_back(i);
            e.unused = true;
            continue;
        }
        e.unused = false;
        const bool moved = !(*now == e.file);
        if (e.created || moved || e.session->IsModified()) {
            e.session->RebuildNow();
            if (const Status s = doc::SaveBzc(e.session->doc, *now, kGenerator, kernel::GeometryKernelVersion()); !s) {
                error = std::format("Деталь «{}» не записана: {}", ToUtf8(now->filename()), s.GetError().message);
                return false;
            }
            if (!platform::FileWritten(*now)) {
                error = std::format("Деталь «{}» не попала в папку проектов", ToUtf8(now->filename()));
                return false;
            }
            log::Info("Saved part {} with its assembly", ToUtf8(*now));
        }
        if (moved) {
            st.geometry.ForgetPartInMemory(e.file);
            if (e.created) {
                std::error_code ec;
                std::filesystem::remove(e.file, ec);   // the scratch file: its copy lies beside the assembly now
            }
            e.file = *now;
            st.geometry.UsePartInMemory(e.file, &e.session->doc, &e.session->model);
        }
        e.session->path = e.file;
        e.session->MarkSaved();
        e.created = false;
    }
    for (std::size_t k = unused.size(); k-- > 0;) {
        const std::size_t i = unused[k];
        st.geometry.ForgetPartInMemory(st.parts[i].file);
        st.parts.erase(st.parts.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return true;
}

void RenameContext(Session& as, const std::string& from, const std::string& to) {
    if (!as.assembly || from == to) return;
    AssemblyState& st = *as.assembly;
    std::vector<std::filesystem::path> done;
    for (const Component& c : st.assembly.components) {
        const doc::Document* part = st.geometry.PartOf(c.id);
        if (!part) continue;
        if (!UsesPartContext(*part, from)) continue;
        const std::filesystem::path file = assembly::ResolvePartPath(as.path, c.path);
        if (std::find(done.begin(), done.end(), file) != done.end()) continue;
        done.push_back(file);
        AssemblyState::PartEdit* edit = st.EditOf(file);
        if (!edit) {
            Expected<std::unique_ptr<Session>> loaded = Workspace::LoadSession(file, nullptr);
            if (!loaded) continue;
            (*loaded)->path = file;
            st.parts.push_back({file, std::move(*loaded), false});
            edit = &st.parts.back();
            edit->session->RebuildNow();   // shown from memory from now on: built first
            st.geometry.UsePartInMemory(file, &edit->session->doc, &edit->session->model);
        }
        RenamePartContext(edit->session->doc, from, to);
        edit->session->history.MarkUnsaved();   // written with the assembly
    }
    st.ForgetAdaptState();
}

namespace {
namespace fs = std::filesystem;

// Own only new outputs in the destination. Never remove files already there.
class AssemblySaveFiles {
public:
    explicit AssemblySaveFiles(const fs::path& target) : myTarget(target) {}
    ~AssemblySaveFiles() {
#if !defined(BZ_MOBILE)
        for (const auto& file : myFiles) {
            std::error_code ec;
            if (fs::is_regular_file(fs::symlink_status(file, ec))) fs::remove(file, ec);
            if (ec && ec != std::errc::no_such_file_or_directory)
                log::Error("Assembly copy cleanup {}: {}", ToUtf8(file), ec.message());
        }
#endif
    }

    fs::path NewPart(const std::string& name) {
        fs::path file = platform::NewFileBeside(myTarget, name);
        // NewFileBeside follows symlinks. A dangling link is still occupied.
        if (file.empty() || !IsFree(file) || !IsFree(TemporarySavePath(file))) return {};
        return file;
    }

    void Own(const fs::path& file) { if(!Owns(file))myFiles.push_back(file); }
    bool Owns(const fs::path& file) const { return std::ranges::any_of(myFiles,[&](const auto& owned){return file==owned || SameFile(file,owned);}); }
    void Commit() { myFiles.clear(); }

    static bool IsFree(const fs::path& path) {
        std::error_code ec;
        const auto type = fs::symlink_status(path, ec).type();
        return type == fs::file_type::not_found && (!ec || ec == std::errc::no_such_file_or_directory);
    }

    static fs::path TemporarySavePath(fs::path path) {
        path += ".saving";
        return path;
    }

private:
    const fs::path& myTarget;
    std::vector<fs::path> myFiles;
};

assembly::GatherResult GatherBeside(assembly::Assembly& assembly, const fs::path& from, const fs::path& target,
                                     Notifications& notes, AssemblySaveFiles* pending = nullptr) {
    assembly::PartFolder folder;
    folder.newFile = [&](const std::string& name) {
        return pending ? pending->NewPart(name) : platform::NewFileBeside(target, name);
    };
    folder.written = [pending](const fs::path& file){if(pending)pending->Own(file);return platform::FileWritten(file);};
    folder.subfolders = platform::PartsInSubfolders();
    folder.independentCopy = pending != nullptr;
    if(pending)folder.prepared=[pending](const fs::path& file){return pending->Owns(file);};
    auto result = assembly::GatherParts(assembly, from, target, folder);
    for (const std::string& problem : result.problems) notes.Error(Tr(problem));
    if (!result.ok)
        if (const std::string why = platform::BesideProblem(target); !why.empty()) notes.Error(Tr(why));
    return result;
}

void ReportCopiedParts(const assembly::GatherResult& gathered, const fs::path& target, Notifications& notes) {
    if (gathered.copied.empty()) return;
    std::string names;
    for (const std::string& name : gathered.copied) names += (names.empty() ? "" : ", ") + name;
    notes.Info(Trf("Детали скопированы в папку сборки: {}", names));
    log::Info("Assembly {}: parts copied beside it: {}", ToUtf8(target.filename()), names);
}

} // namespace

bool GatherAssemblyParts(assembly::Assembly& assembly, const fs::path& from, const fs::path& target, Notifications& notes) {
    const auto gathered = GatherBeside(assembly, from, target, notes);
    ReportCopiedParts(gathered, target, notes);
    return gathered.ok;
}

#if !defined(BZ_MOBILE)
namespace {

struct AssemblySaveTarget {
    const fs::path& source;
    const fs::path& destination;
    std::string     oldContext;
    std::string     newContext;
    std::string_view generator;
    std::string     kernelVersion;
};

// Rewrite only edited or renamed parts; repeated occurrences share one output.
Status WriteAssemblyParts(AssemblyState& st, assembly::Assembly& prepared, const AssemblySaveTarget& save,
                          AssemblySaveFiles& files) {
    std::map<fs::path, fs::path> preparedParts;

    for (Component& c : prepared.components) {
        const fs::path source = assembly::ResolvePartPath(save.source, c.path);
        AssemblyState::PartEdit* edit = st.EditOf(source);
        const fs::path& key = edit ? edit->file : source;
        const auto [entry, first] = preparedParts.try_emplace(key, source);
        if (first) {
            const doc::Document* part = edit && edit->session ? &edit->session->doc : st.geometry.PartOf(c.id);
            std::optional<doc::Document> loaded;
            if (!part && save.oldContext != save.newContext) {
                auto disk = doc::LoadBzc(source);
                if (disk) {
                    loaded.emplace(std::move(*disk));
                    part = &*loaded;
                }
            }
            const bool rename = part && save.oldContext != save.newContext && UsesPartContext(*part, save.oldContext);
            const bool needsWrite = edit && edit->session;
            if (rename || needsWrite) {
                // Persist evaluated parameter values just as an ordinary in-place save does.
                if (needsWrite) edit->session->RebuildNow();
                entry->second = files.NewPart(assembly::CopyName(source, save.destination, save.source));
                const fs::path& output = entry->second;
                if (output.empty() || WriteExclusiveDurable(output,{})!=LocalWriteResult::Ok)
                    return Error{std::format("Не удалось скопировать деталь «{}» в папку сборки", ToUtf8(source.stem()))};
                files.Own(output);
                std::optional<doc::Document> renamed;
                if (rename) {
                    renamed.emplace(part->Clone());
                    RenamePartContext(*renamed, save.oldContext, save.newContext);
                    part = &*renamed;
                }
                std::vector<std::uint8_t> partPreview;
                if (auto oldPreview = doc::ReadBzcPreview(source)) partPreview = std::move(*oldPreview);
                if (const Status s = doc::SaveBzc(*part, output, save.generator, save.kernelVersion, partPreview); !s)
                    return Error{std::format("Деталь «{}» не записана: {}", ToUtf8(output.filename()), s.GetError().message)};
            }
        }
        c.path = assembly::RelativePartPath(save.source, entry->second);
    }

    return Status::Ok();
}

// Adopt new links and mark parts clean only after the assembly file is written.
void AdoptSavedPartPaths(AssemblyState& st, assembly::Assembly& prepared, const AssemblySaveTarget& save) {
    std::map<fs::path, fs::path> paths;
    for (std::size_t i = 0; i < prepared.components.size(); ++i) {
        Component& current = st.assembly.components[i];
        const auto source = assembly::ResolvePartPath(save.source, current.path);
        const auto output = assembly::ResolvePartPath(save.destination, prepared.components[i].path);
        if (auto* edit = st.EditOf(source)) paths.try_emplace(edit->file, output);
        paths.try_emplace(source, output);
        current.path = std::move(prepared.components[i].path);
    }
    st.RebaseHistory(save.source, save.destination, paths, save.oldContext, save.newContext);
    const Session* activePart = st.InPlaceSession();
    const auto discard = [&](const AssemblyState::PartEdit& edit) {
        return edit.unused && !edit.created && edit.session.get() != activePart;
    };
    for (AssemblyState::PartEdit& edit : st.parts) {
        const auto part = paths.find(edit.file);
        edit.unused = part == paths.end();
        if (edit.unused) {
            if (discard(edit)) st.geometry.ForgetPartInMemory(edit.file);
            continue;
        }
        if (const fs::path& output = part->second; output != edit.file) {
            st.geometry.ForgetPartInMemory(edit.file);
            edit.file = output;
            if (edit.session) st.geometry.UsePartInMemory(edit.file, &edit.session->doc, &edit.session->model);
        }
        if (edit.session) {
            edit.session->path = edit.file;
            if (RenamePartContext(edit.session->doc, save.oldContext, save.newContext)) edit.session->doc.MarkChanged();
            edit.session->MarkSaved();
        }
        edit.created = false;
    }
    std::erase_if(st.parts, discard);
    st.assembly.Touch();
    if (save.oldContext != save.newContext) st.ForgetAdaptState();
}

} // namespace

Status SaveAssemblyCopy(Session& as, const fs::path& target, std::string_view generator,
                        std::span<const std::uint8_t> preview, Notifications& notes) {
    // A symlink may make GatherParts resolve beside a different assembly.
    // A pre-existing writer temporary file is also outside this save's ownership.
    std::error_code ec;
    const auto type = fs::symlink_status(target, ec);
    if ((ec && ec != std::errc::no_such_file_or_directory) || fs::is_symlink(type) ||
        SameFile(as.path, target) || !AssemblySaveFiles::IsFree(AssemblySaveFiles::TemporarySavePath(target)))
        return Error{std::format("Не удалось заменить файл: {}", ToUtf8(target))};

    AssemblyState& st = *as.assembly;
    const AssemblySaveTarget save{as.path, target, as.ContextName(), ToUtf8(target.stem()), generator,
                                  kernel::GeometryKernelVersion()};
    AssemblySaveFiles files(target);
    assembly::Assembly prepared = st.assembly;
    if (const Status written = WriteAssemblyParts(st, prepared, save, files); !written) return written;
    const auto gathered = GatherBeside(prepared, save.source, target, notes, &files);
    if (!gathered.ok) return Error{N_("Сборка НЕ сохранена: не все её детали удалось положить рядом с ней")};
    if (const Status written = assembly::SaveAssembly(prepared, target, generator, save.kernelVersion, preview); !written)
        return written;

    files.Commit();
    AdoptSavedPartPaths(st, prepared, save);
    ReportCopiedParts(gathered, target, notes);
    return Status::Ok();
}
Status SaveAssemblyTransaction(Session& as, const fs::path& target, std::string_view generator,
                               std::span<const std::uint8_t> preview, Notifications& notes,
                               const std::function<bool(const fs::path&)>& protectedPart) {
    using assembly::handoff::Sha256Hex;
    const auto refuse=[] {return Status{Error{N_("Не удалось подготовить безопасное сохранение сборки")}};};
    const auto read=[](const fs::path& p)->std::optional<std::string>{
        std::error_code e;
        if(!fs::is_regular_file(fs::symlink_status(p,e))||e||fs::hard_link_count(p,e)!=1||e)return {};
        std::ifstream in(p,std::ios::binary);if(!in)return {};
        std::string bytes((std::istreambuf_iterator<char>(in)),{});if(in.bad())return {};
        return bytes;
    };
    const auto oldHash=[&](const fs::path& p)->std::optional<std::string>{
        if(AssemblySaveFiles::IsFree(p))return std::string{};
        if(auto bytes=read(p))return Sha256Hex(*bytes);
        return {};
    };
    const auto profile=platform::ConfigDir();
    if(const Status status=assembly::RecoverAssemblySave(profile);!status)return status;
    const AssemblySaveTarget save{as.path,target,as.ContextName(),ToUtf8(target.stem()),generator,kernel::GeometryKernelVersion()};
    AssemblyState& st=*as.assembly;
    assembly::Assembly prepared=st.assembly;
    std::error_code ec;
    // Private temporary stage: no source or target file is touched.
    const auto prep=profile/PathFromUtf8("assembly-prep-"+assembly::handoff::RandomHex(16));
    if(!fs::create_directory(prep,ec)||ec)return refuse();
    struct PrepCleanup{fs::path path;~PrepCleanup(){std::error_code e;fs::remove_all(path,e);}} cleanup{prep};
    std::vector<assembly::SaveImage> files;
    std::map<fs::path,doc::Document> rebuilt;
    std::vector<std::pair<fs::path,std::string>> scratch;
    const auto expectedMain=oldHash(target);
    if(!expectedMain)return refuse();
    std::map<fs::path,fs::path> paths;
    std::set<fs::path> outputs;
    const auto normalized=[](const fs::path& p) {
        std::error_code e;auto a=fs::absolute(p,e);return e?p.lexically_normal():a.lexically_normal();
    };
    try {
        for(Component& c:prepared.components){
            const auto source=assembly::ResolvePartPath(save.source,c.path);
            auto* edit=st.EditOf(source);
            const auto key=normalized(edit?edit->file:source);
            if(auto it=paths.find(key);it!=paths.end()){c.path=assembly::RelativePartPath(target,it->second);continue;}
            const auto scratchRoot=normalized(platform::AutosaveDir()/"new-parts"/as.autosaveKey);
            const auto scratchRel=normalized(source).lexically_relative(scratchRoot);
            const bool ownedScratch=edit&&edit->created&&!scratchRel.empty()&&!scratchRel.is_absolute()&&*scratchRel.begin()!="..";
            // Scratch is never a final component, even if the user saves
            // the assembly in a folder that encloses the profile.
            const bool beside=!ownedScratch&&assembly::LiesWith(target,source,platform::PartsInSubfolders());
            fs::path destination=normalized(source);
            if(!beside){
                auto name=PathFromUtf8(assembly::CopyName(source,target,save.source));
                destination=normalized(target.parent_path()/name);
                for(int n=2;!AssemblySaveFiles::IsFree(destination)||outputs.contains(destination);++n)
                    destination=normalized(target.parent_path()/
                        PathFromUtf8(ToUtf8(name.stem())+" ("+std::to_string(n)+")"+ToUtf8(name.extension())));
            }
            if(destination==normalized(target)||SameFile(destination,target)||!outputs.insert(destination).second)return refuse();
            // The input file, if it exists, is read verbatim. Missing new
            // in-memory parts are fine; missing ordinary linked parts are not.
            auto disk=read(source);
            if(!disk && !(edit&&edit->created&&edit->session))return refuse();
            const auto expected=beside?(disk?std::optional<std::string>{Sha256Hex(*disk)}:
                AssemblySaveFiles::IsFree(source)?std::optional<std::string>{std::string{}}:std::nullopt):oldHash(destination);
            if(!expected)return refuse();
            if(edit&&edit->created&&beside&&!expected->empty())return refuse();
            const doc::Document* part=edit&&edit->session?&edit->session->doc:st.geometry.PartOf(c.id);
            std::optional<doc::Document> loaded;
            if(!part&&save.oldContext!=save.newContext&&disk){
                auto d=doc::LoadBzc(source);if(!d)return d.GetError();loaded.emplace(std::move(*d));part=&*loaded;
            }
            const bool rename=part&&save.oldContext!=save.newContext&&UsesPartContext(*part,save.oldContext);
            const bool rewrite=rename||(edit&&edit->session&&(edit->created||edit->session->IsModified()||!beside));
            if(rewrite||!beside){
                if(protectedPart&&protectedPart(destination))return refuse();
                std::string image;
                if(rewrite){
                    if(!part)return refuse();
                    auto clone=part->Clone();
                    // Rebuild a detached copy, never changes live history.
                    kernel::Model model;model.Rebuild(clone);
                    if(rename)RenamePartContext(clone,save.oldContext,save.newContext);
                    std::vector<std::uint8_t> partPreview;
                    if(auto oldPreview=doc::ReadBzcPreview(source))partPreview=std::move(*oldPreview);
                    const auto stage=prep/PathFromUtf8(std::to_string(files.size())+".bzc");
                    if(const Status written=doc::SaveBzc(clone,stage,generator,save.kernelVersion,partPreview);!written)return written;
                    if(!doc::LoadBzc(stage))return refuse();
                    auto staged=read(stage);if(!staged)return refuse();image=std::move(*staged);
                    if(edit&&edit->session)rebuilt.emplace(edit->file,std::move(clone));
                } else {
                    if(!disk||!doc::LoadBzc(source))return refuse();
                    image=std::move(*disk);
                }
                files.push_back({destination,std::move(image),!expected->empty(),expected});
            } else if(!doc::LoadBzc(source))return refuse();
            if(ownedScratch&&disk&&destination!=normalized(source))
                scratch.emplace_back(source,Sha256Hex(*disk));
            paths.emplace(key,destination);
            c.path=assembly::RelativePartPath(target,destination);
        }
        const auto stage=prep/"assembly.bza";
        if(const Status written=assembly::SaveAssembly(prepared,stage,generator,save.kernelVersion,preview);!written)return written;
        auto reread=assembly::LoadAssembly(stage,nullptr);
        if(!reread||reread->components.size()!=prepared.components.size())return refuse();
        for(std::size_t n=0;n<prepared.components.size();++n)
            if(reread->components[n].path!=prepared.components[n].path)return refuse();
        auto staged=read(stage);if(!staged)return refuse();
        files.push_back({target,std::move(*staged),!expectedMain->empty(),expectedMain});
        if(const Status written=assembly::SaveAssemblyImages(profile,target,files);!written)return written;
    } catch(...) {return refuse();}
    // A disk commit is now durable: don't roll back it if adoption errors.
    try {
        for(auto& edit:st.parts)if(edit.session){
            if(auto it=rebuilt.find(edit.file);it!=rebuilt.end()){
                edit.session->doc.TakeRebuilt(it->second);
                edit.session->doc.MarkChanged(0); // rebuild displayed model at the new committed state
            }
        }
        AdoptSavedPartPaths(st,prepared,save);
        for(const auto& [source,hash]:scratch){
            if(auto disk=read(source);disk&&Sha256Hex(*disk)==hash){
                std::error_code e;fs::remove(source,e);
                if(e)log::Warn("Scratch cleanup failed: {}",ToUtf8(source));
            }
        }
    }
    catch(...){notes.Error(Tr("Сборка сохранена, но требуется повторное открытие"));return Error{N_("Сборка записана; откройте её заново")};}
    return Status::Ok();
}

#endif

std::optional<std::string> BusyPartReason(const Session& owner, const AssemblyState::PartEdit& edit,
                                          const std::filesystem::path& file) {
    const bool busy = edit.created ||
                      (edit.session && (edit.session->IsModified() || edit.session.get() == owner.assembly->InPlaceSession()));
    if (!busy) return std::nullopt;
    return Trf("Деталь «{}» правится в сборке «{}»: сохраните сборку или закончите правку",
               ToUtf8(file.filename()), owner.Title());
}

bool PartFreeToOpen(Workspace& workspace, Notifications& notes, const std::filesystem::path& file) {
    for (const auto& tab : workspace.sessions) {
        if (!tab->assembly) continue;
        AssemblyState& st = *tab->assembly;
        for (std::size_t i = 0; i < st.parts.size(); ++i) {
            AssemblyState::PartEdit& e = st.parts[i];
            if (!(e.file == file || SameFile(e.file, file))) continue;
            if (const auto reason = BusyPartReason(*tab, e, file)) {
                notes.Info(*reason);
                return false;
            }
            // Unchanged: the assembly reads it from its file again.
            st.geometry.ForgetPartInMemory(e.file);
            st.parts.erase(st.parts.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    return true;
}

} // namespace bz::app
