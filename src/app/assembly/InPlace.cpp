#include "app/assembly/InPlace.h"
#include "document/ExtrudeFeature.h"

#include "app/assembly/AssemblyUi.h"
#include "app/features/OperationEditors.h"
#include "app/sketch/SketchEditor.h"
#include "app/viewport/ViewPrompt.h"
#include "assembly/AssemblyFile.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Monitor.h"
#include "core/PathText.h"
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

namespace {
namespace fs = std::filesystem;

// Desktop: preserve the old bytes of part files the ordinary Save replaces.
// An unsuccessful restore leaves its backup and reports its location.
class PartWriteRollback {
public:
    Status BeforeWrite(const fs::path& output) {
#if !defined(BZ_MOBILE)
        std::error_code ec;
        const auto type = fs::symlink_status(output, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return Error{ec.message()};
        if (!fs::exists(type)) {
            myParts.push_back({output, {}, false});
            return Status::Ok();
        }
        auto dir = output;
        dir += ".save-backup";
        if (!fs::create_directory(dir, ec)) {
            const auto reason = ec ? ec : std::make_error_code(std::errc::file_exists);
            return Error{Trf("Не удалось создать резервную копию «{}»: {}", ToUtf8(output.filename()), reason.message())};
        }
        const auto copy = dir / output.filename();
        if (fs::is_symlink(type)) fs::copy_symlink(output, copy, ec);
        else fs::copy_file(output, copy, ec);
        if (ec) {
            const auto reason = ec.message();
            RemoveBackup(copy);
            return Error{reason};
        }
        myParts.push_back({output, copy, false});
#else
        (void)output;
#endif
        return Status::Ok();
    }

    void PartWritten() {
        if (!myParts.empty()) myParts.back().written = true;
    }

    std::string Restore() {
        std::string failures;
        for (auto part = myParts.rbegin(); part != myParts.rend(); ++part) {
            std::error_code ec;
            if (part->written) {
                if (part->backup.empty()) fs::remove(part->output, ec);
                else fs::rename(part->backup, part->output, ec);
            }
            if (ec) {
                const auto message = part->backup.empty()
                    ? Trf("Не удалось удалить несохранённую деталь «{}»: {}", ToUtf8(part->output), ec.message())
                    : Trf("Не удалось восстановить деталь «{}». Резервная копия: {}", ToUtf8(part->output), ToUtf8(part->backup));
                if (!failures.empty()) failures += '\n';
                failures += message;
                log::Error("Assembly rollback: {}", message);
            } else {
                RemoveBackup(part->backup);
            }
        }
        myParts.clear();
        return failures;
    }

    void Commit() {
        for (const auto& part : myParts) RemoveBackup(part.backup);
        myParts.clear();
    }

private:
    struct Part {
        fs::path output;
        fs::path backup;
        bool written = false;
    };

    static void RemoveBackup(const fs::path& backup) {
        if (backup.empty()) return;
        std::error_code ec;
        fs::remove(backup, ec);
        fs::remove(backup.parent_path(), ec);
    }

    std::vector<Part> myParts;
};

// New copies are distinct from updated originals; a failed write may discard them.
class AssemblySaveFiles {
public:
    explicit AssemblySaveFiles(const fs::path& target) : myTarget(target) {}
    ~AssemblySaveFiles() {
#if !defined(BZ_MOBILE)
        for (const auto& file : myFiles) {
            std::error_code ec;
            if (fs::is_regular_file(file, ec)) fs::remove(file, ec);
        }
#endif
    }

    fs::path NewPart(const std::string& name) {
        fs::path file = platform::NewFileBeside(myTarget, name);
        if (!file.empty()) myFiles.push_back(file);
        return file;
    }

    void Commit() { myFiles.clear(); }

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
    folder.written = platform::FileWritten;
    folder.subfolders = platform::PartsInSubfolders();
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

namespace {

struct AssemblySaveTarget {
    const fs::path& source;
    const fs::path& destination;
    std::string     oldContext;
    std::string     newContext;
    std::string_view generator;
    std::string     kernelVersion;

    bool IsCopy() const { return !source.empty() && source != destination; }
};

// Rewrite only edited or renamed parts; repeated occurrences share one output.
Status WriteAssemblyParts(AssemblyState& st, assembly::Assembly& prepared, const AssemblySaveTarget& save,
                          AssemblySaveFiles& files, PartWriteRollback& rollback) {
    std::map<fs::path, fs::path> preparedParts;

    for (Component& c : prepared.components) {
        const fs::path source = assembly::ResolvePartPath(save.source, c.path);
        AssemblyState::PartEdit* edit = st.EditOf(source);
        const fs::path& key = edit ? edit->file : source;
        const auto [entry, first] = preparedParts.try_emplace(key, source);
        if (first) {
            const doc::Document* part = edit ? &edit->session->doc : st.geometry.PartOf(c.id);
            std::optional<doc::Document> loaded;
            if (!part && save.oldContext != save.newContext) {
                auto disk = doc::LoadBzc(source);
                if (disk) {
                    loaded.emplace(std::move(*disk));
                    part = &*loaded;
                }
            }
            const bool rename = part && save.oldContext != save.newContext && UsesPartContext(*part, save.oldContext);
            const bool needsWrite = edit && (save.IsCopy() || edit->created || edit->session->IsModified());
            if (rename || needsWrite) {
                // Persist evaluated parameter values just as an ordinary in-place save does.
                if (edit) edit->session->RebuildNow();
                const bool copy = save.IsCopy() || !assembly::LiesWith(save.destination, source, platform::PartsInSubfolders());
                if (copy) entry->second = files.NewPart(assembly::CopyName(source, save.destination, save.source));
                const fs::path& output = entry->second;
                if (output.empty())
                    return Error{std::format("Не удалось скопировать деталь «{}» в папку сборки", ToUtf8(source.stem()))};
                std::optional<doc::Document> renamed;
                if (rename) {
                    renamed.emplace(part->Clone());
                    RenamePartContext(*renamed, save.oldContext, save.newContext);
                    part = &*renamed;
                }
                std::vector<std::uint8_t> partPreview;
                if (copy)
                    if (auto oldPreview = doc::ReadBzcPreview(source)) partPreview = std::move(*oldPreview);
                if (!copy) {
                    if (const Status kept = rollback.BeforeWrite(output); !kept) return kept;
                }
                if (const Status s = doc::SaveBzc(*part, output, save.generator, save.kernelVersion, partPreview); !s)
                    return Error{std::format("Деталь «{}» не записана: {}", ToUtf8(output.filename()), s.GetError().message)};
                if (!copy) rollback.PartWritten();
                if (!platform::FileWritten(output))
                    return Error{std::format("Деталь «{}» не попала в папку проектов", ToUtf8(output.filename()))};
            }
        }
        c.path = assembly::RelativePartPath(save.source, entry->second);
    }

    return Status::Ok();
}

Expected<assembly::GatherResult> WriteAssemblyFiles(AssemblyState& state, assembly::Assembly& prepared,
                                                   const AssemblySaveTarget& save, std::span<const std::uint8_t> preview,
                                                   Notifications& notes, AssemblySaveFiles& files, PartWriteRollback& rollback) {
    if (const Status written = WriteAssemblyParts(state, prepared, save, files, rollback); !written)
        return written.GetError();

    auto gathered = GatherBeside(prepared, save.source, save.destination, notes, &files);
    if (!gathered.ok)
        return Error{N_("Сборка НЕ сохранена: не все её детали удалось положить рядом с ней")};
    const auto& target = save.destination;
    if (const Status status = assembly::SaveAssembly(prepared, target, save.generator, save.kernelVersion, preview); !status)
        return status.GetError();
    if (!platform::FileWritten(target))
        return Error{Trf("Не удалось записать «{}» в папку проектов: документ НЕ сохранён. "
                         "Изменения не потеряны — документ открыт, сохраните его ещё раз", ToUtf8(target.filename()))};
    return gathered;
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
            if (edit.created && save.source.empty()) {
                std::error_code ec;
                fs::remove(edit.file, ec);
            }
            edit.file = output;
            st.geometry.UsePartInMemory(edit.file, &edit.session->doc, &edit.session->model);
        }
        edit.session->path = edit.file;
        RenamePartContext(edit.session->doc, save.oldContext, save.newContext);
        edit.session->MarkSaved();
        edit.created = false;
    }
    std::erase_if(st.parts, discard);
    st.assembly.Touch();
    if (save.oldContext != save.newContext) st.ForgetAdaptState();
}

} // namespace

Status SaveAssemblyWithParts(Session& as, const fs::path& target, std::string_view generator,
                             std::span<const std::uint8_t> preview, Notifications& notes) {
    AssemblyState& st = *as.assembly;
    const AssemblySaveTarget save{as.path, target, as.ContextName(), ToUtf8(target.stem()), generator,
                                  kernel::GeometryKernelVersion()};
    AssemblySaveFiles files(target);
    assembly::Assembly prepared = st.assembly;
    PartWriteRollback rollback;
    const auto written = WriteAssemblyFiles(st, prepared, save, preview, notes, files, rollback);
    if (!written) {
        const std::string failures = rollback.Restore();
        if (!failures.empty()) return Error{std::string(Tr(written.GetError().message)) + '\n' + failures};
        return written.GetError();
    }
    rollback.Commit();
    files.Commit();

    AdoptSavedPartPaths(st, prepared, save);
    ReportCopiedParts(*written, target, notes);
    return Status::Ok();
}

std::optional<PartCopies> CheckPartAccess(Workspace& workspace, Notifications& notes, const std::filesystem::path& file) {
    PartCopies copies;
    for (const auto& tab : workspace.sessions) {
        if (!tab->assembly) continue;
        AssemblyState& st = *tab->assembly;
        for (const AssemblyState::PartEdit& e : st.parts) {
            if (!(e.file == file || SameFile(e.file, file))) continue;
            const bool busy = e.created || (e.session && (e.session->IsModified() || e.session.get() == st.InPlaceSession()));
            if (busy) {
                notes.Info(Trf("Деталь «{}» правится в сборке «{}»: сохраните сборку или закончите правку",
                                   ToUtf8(file.filename()), tab->Title()));
                return std::nullopt;
            }
            // Resolve aliases before replacement. Saving an assembly can move its part entries.
            copies.emplace_back(&st, e.file);
        }
    }
    return copies;
}

void ReleasePartCopies(const PartCopies& copies) {
    for (const auto& [st, file] : copies) {
        const auto it = std::ranges::find(st->parts, file, &AssemblyState::PartEdit::file);
        if (it == st->parts.end()) continue;
        st->geometry.ForgetPartInMemory(file);
        st->parts.erase(it);
    }
}

} // namespace bz::app
