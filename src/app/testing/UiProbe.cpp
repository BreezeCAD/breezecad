#include "app/testing/UiProbe.h"

#include "app/AppContext.h"
#include "app/Notifications.h"
#include "app/Session.h"
#include "app/Workspace.h"
#include "app/features/OperationEditors.h"
#include "app/drawing/DrawingState.h"
#include "app/drawing/DrawingViews.h"
#include "drawing/Dimension.h"
#include "drawing/DrawingFile.h"
#include "app/scripting/Scripting.h"
#include "app/sketch/SketchEditor.h"
#include "core/Log.h"
#include "core/PathText.h"
#include "document/SketchFeature.h"
#include "render/Viewport.h"
#include "ui/Widgets.h"

#if defined(IMGUI_ENABLE_TEST_ENGINE)
#include "app/testing/ImGuiProbeHooks.h"
#endif

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace bz::app::probe {
namespace {

using Json = nlohmann::json;

struct Item {
    ImGuiID     id = 0;
    ImRect      rect;
    std::string label;
    std::string window;
    bool        disabled = false;
    bool        checked = false;
    bool        opened = false;
    bool        hasLabel = false;
};

struct State {
    std::filesystem::path dir;
    bool                  on = false;
    std::vector<Item>     building;                    ///< the frame being built
    std::unordered_map<ImGuiID, std::size_t> index;    ///< id -> place in `building`
    std::vector<Item>     screen;                      ///< the last finished frame
    std::uint64_t         frames = 0;
    std::uint64_t         clicks = 0;
    ImVec2                lastClick{};
};

State& S() {
    static State s;
    return s;
}

} // namespace
#if defined(IMGUI_ENABLE_TEST_ENGINE)
void InstallHooks();
#endif
namespace {

Json Rect(const ImRect& r) { return Json::array({r.Min.x, r.Min.y, r.Max.x, r.Max.y}); }

Json Items(const Json& request) {
    const std::string contains = request.value("contains", std::string());
    Json out = Json::array();
    for (const Item& it : S().screen) {
        if (!it.hasLabel) continue;   // nameless layout items say nothing to a test
        if (!contains.empty() && it.label.find(contains) == std::string::npos) continue;
        Json j = {{"label", it.label}, {"rect", Rect(it.rect)}, {"window", it.window}};
        if (it.disabled) j["disabled"] = true;
        if (it.checked) j["checked"] = true;
        if (it.opened) j["opened"] = true;
        out.push_back(std::move(j));
    }
    return out;
}

/// The view's rectangle on screen: the "##scene" button of the viewport panel.
ImRect Canvas175(std::string_view name) {
    for (ImGuiWindow* w : GImGui->Windows)
        if ((w->Active || w->WasActive) && std::string_view(w->Name).find(name) != std::string_view::npos)
            return w->Rect();
    return {};
}

bool SceneRect(ImRect& rect) {
    for (const Item& it : S().screen)
        if (it.label == "##scene") {
            rect = it.rect;
            return true;
        }
    rect = Canvas175("##viewport_");
    return rect.GetWidth() > 0;
}

Json Vec(Vec3 v) { return Json::array({v.x, v.y, v.z}); }

Json StateOf(AppContext& app) {
    Json j;
    const ImGuiIO& io = ImGui::GetIO();
    j["frames"] = S().frames;
    j["clicks"] = S().clicks;
    j["last_click"] = {S().lastClick.x, S().lastClick.y};
    j["display"] = Json::array({io.DisplaySize.x, io.DisplaySize.y});
    j["fps"] = app.stats.fps;
    j["memory_mb"] = app.stats.memoryMb;
    j["home"] = app.workspace.ShowsHome();
    j["documents"] = app.workspace.sessions.size();
    j["popup_open"] = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    // A text field holds the keyboard. Not io.WantTextInput: that is one frame
    // late, and the program draws no frame without a reason.
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    j["text_input"] = io.WantTextInput || (g.ActiveId != 0 && g.ActiveId == g.InputTextState.ID);
    Json notes = Json::array();
    for (const Notifications::Shown& n : app.notes.Current())
        notes.push_back({{"text", n.text}, {"kind", n.kind == Notifications::Kind::Error ? "error" : n.kind == Notifications::Kind::Success ? "success" : "info"}});
    j["notes"] = std::move(notes);
    ImRect scene;
    if (SceneRect(scene)) j["scene"] = Rect(scene);
    Session* s = app.Doc();
    if (!s || app.workspace.ShowsHome()) return j;
    j["title"] = s->Title();
    j["type"] = std::string(s->DocumentType());
    j["modified"] = s->IsModified();
    j["can_undo"] = s->CanUndo();
    j["can_redo"] = s->CanRedo();
    j["rebuilding"] = s->Rebuilding() || s->RebuildingInBackground();
    j["mode"] = s->mode == EditMode::Sketch ? "sketch" : s->mode == EditMode::PickPlane ? "pick_plane" : "model";
    j["selected_faces"] = s->selectedFaces.size();
    if (s->mode == EditMode::Sketch) {
        j["sketch_tool"] = InfoOf(app.sketch.Tool()).label;
        if (const auto* sk = s->doc.FindAs<doc::SketchFeature>(s->activeSketch)) {
            const Frame& f = sk->placement.frame;
            j["sketch"] = Json{{"name", sk->name}, {"origin", Vec(f.origin)}, {"x", Vec(f.xDir)}, {"y", Vec(f.YDir())}, {"normal", Vec(f.normal)}};
        }
    }
    if (OperationEditor* open = app.ops.Active()) {
        Json op = {{"open", true}};
        if (const doc::Feature* f = s->doc.Find(open->EditedFeature())) op["feature"] = f->name;
        j["operation"] = std::move(op);
    }
    return j;
}

Json Project(AppContext& app, const Json& request, bool sketch) {
    ImRect scene;
    if (!SceneRect(scene)) throw std::runtime_error("no 3D view on screen");
    const ViewProjection projection = app.viewport.Projection();
    Frame frame;
    if (sketch) {
        Session* s = app.Doc();
        const doc::SketchFeature* sk = s && s->mode == EditMode::Sketch ? s->doc.FindAs<doc::SketchFeature>(s->activeSketch) : nullptr;
        if (!sk) throw std::runtime_error("no sketch is being edited");
        frame = sk->placement.frame;
    }
    Json out = Json::array();
    for (const Json& p : request.at("points")) {
        const Vec3 world = sketch ? frame.ToWorld({p.at(0).get<double>(), p.at(1).get<double>()})
                                  : Vec3{p.at(0).get<double>(), p.at(1).get<double>(), p.at(2).get<double>()};
        const Vec2 local = projection.Project(world);
        out.push_back(Json::array({local.x + scene.Min.x, local.y + scene.Min.y}));
    }
    return {{"pixels", std::move(out)}, {"scene", Rect(scene)}, {"mm_per_pixel", projection.mmPerPixel}};
}

Json Answer(AppContext& app, const Json& request) {
    const std::string op = request.value("op", std::string());
    if (op == "items") return {{"items", Items(request)}};
    if (op == "state") return {{"state", StateOf(app)}};
    // Drive existing commands and read geometry only in this opt-in test probe.
    if (op == "action175") return {{"ran", app.actions.Run(request.at("command").get<std::string>())}};
    if (op == "sketch175") {
        auto* s = app.Doc();
        if (!s) throw std::runtime_error("new part expected");
        for (const auto& feature : s->doc.Features()) {
            if (feature->name != "Axes175") continue;
            const auto* sk = s->doc.FindAs<doc::SketchFeature>(feature->id);
            if (!sk) break;
            if (request.value("edit", false)) app.sketch.Edit(app, *s, sk->id);
            Json points = Json::array();
            for (const auto& p : sk->sketch.points)
                if (!p.isOrigin) points.push_back({p.pos.x, p.pos.y});
            return {{"points", points}, {"constraints", sk->sketch.constraints.size()}};
        }
        throw std::runtime_error("sketch not found");
    }
    if (op == "sheet175") {
        auto* s = app.Doc();
        if (!s || !s->drawing) throw std::runtime_error("drawing expected");
        DrawingState disk;
        const bool saved = request.value("saved", false);
        if (saved) {
            auto reopened = drawing::LoadDrawing(s->path);
            if (!reopened || reopened->sheets.empty()) throw std::runtime_error("cannot reopen drawing");
            disk.drawing = std::move(*reopened);
            disk.savedAt = s->path;
        }
        auto& d = saved ? disk : *s->drawing;
        const auto canvas = Canvas175("##drawing-sheet_");
        const auto mid = canvas.GetCenter();
        Json out = {{"ready", canvas.GetWidth() > 0 && d.zoom > 0}, {"dimensions", Json::array()}};
        auto& views = DrawingViews::Of(d);
        for (const auto& v : drawing::ViewsOf(d.Sheet())) {
            if (v.direction != drawing::ViewDirection::Top) continue;
            const auto* lines = saved ? nullptr : views.Lines(app.workspace, d, v);
            out["marks"] = lines ? lines->marks.size() : 0;
            out["origin"] = {mid.x + (v.at.x - d.center.x) * d.zoom, mid.y - (v.at.y - d.center.y) * d.zoom};
            out["scale"] = v.scale.Value() * d.zoom;
            for (const auto& dim : drawing::DimensionsOf(d.Sheet())) {
                if (dim.view != v.id) continue;
                Json item = {{"refs", dim.edges}};
                const auto edges = views.Edges(app.workspace, d, v, dim.edges);
                if (const auto m = drawing::MeasureOf(v, dim, edges)) item["value"] = m->value;
                out["dimensions"].push_back(item);
            }
        }
        return out;
    }
    if (op == "project") return Project(app, request, false);
    if (op == "sketch_project") return Project(app, request, true);
    if (op == "run") return {{"reply", Json::parse(scripting::Run(app, request.at("request").dump()))}};
    throw std::runtime_error("unknown op: " + op);
}

} // namespace

void Enable(std::filesystem::path dir) {
    State& s = S();
    s.dir = std::move(dir);
    std::error_code ec;
    std::filesystem::create_directories(s.dir, ec);
    std::filesystem::remove(s.dir / "request.json", ec);
    std::filesystem::remove(s.dir / "reply.json", ec);
    s.on = true;
    ui::probeName = &Name;
#if defined(IMGUI_ENABLE_TEST_ENGINE)
    InstallHooks();
    if (ImGuiContext* g = ImGui::GetCurrentContext()) g->TestEngineHookItems = true;
    log::Info("Test probe: on, folder {}", ToUtf8(s.dir));
#else
    log::Info("Test probe: on without the item hooks (build with -DBZ_UI_PROBE=ON), folder {}", ToUtf8(s.dir));
#endif
}

bool Enabled() { return S().on; }

void Name(std::string_view kind, std::string_view text) {
    State& s = S();
    if (!s.on || s.building.empty()) return;
    Item& item = s.building.back();
    item.label = std::string(kind) + ":" + std::string(text);
    item.hasLabel = true;
}

void BeginFrame() {
    State& s = S();
    if (!s.on) return;
#if defined(IMGUI_ENABLE_TEST_ENGINE)
    ImGui::GetCurrentContext()->TestEngineHookItems = true;
#endif
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        ++s.clicks;
        s.lastClick = ImGui::GetIO().MouseClickedPos[0];
    }
    s.building.clear();
    s.index.clear();
}

void EndFrame() {
    State& s = S();
    if (!s.on) return;
    s.screen = s.building;
    ++s.frames;
}

bool Poll(AppContext& app) {
    State& s = S();
    if (!s.on) return false;
    const std::filesystem::path file = s.dir / "request.json";
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return false;
    std::stringstream text;
    text << std::ifstream(file).rdbuf();
    std::filesystem::remove(file, ec);
    Json reply;
    Json id;
    bool changed = false;   // only a command changes what is on screen; looking must not redraw
    try {
        const Json request = Json::parse(text.str());
        if (request.contains("id")) id = request["id"];
        const auto op = request.value("op", std::string());
        changed = op == "run" || op == "action175" || (op == "sketch175" && request.value("edit", false));
        reply = Answer(app, request);
        reply["ok"] = true;
    } catch (const std::exception& e) {
        reply = {{"ok", false}, {"error", e.what()}};
    }
    reply["id"] = id;
    const std::filesystem::path tmp = s.dir / "reply.tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        out << reply.dump(-1, ' ', false, Json::error_handler_t::replace);
    }
    std::filesystem::rename(tmp, s.dir / "reply.json", ec);
    return changed;
}

} // namespace bz::app::probe

// ---------------------------------------------------------------------------
// Dear ImGui tells about every item when it is built with -DBZ_UI_PROBE=ON
// (testing/ImGuiProbeHooks.cpp) and TestEngineHookItems is set (only by Enable).
#if defined(IMGUI_ENABLE_TEST_ENGINE)
namespace bz::app::probe {
namespace {

void OnItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* data) {
    State& s = S();
    if (!s.on || id == 0) return;
    Item item;
    item.id = id;
    item.rect = bb;
    if (ctx->CurrentWindow) {
        item.window = ctx->CurrentWindow->Name;
        // What the window clips away cannot be clicked: say where it really is.
        item.rect.ClipWith(ctx->CurrentWindow->ClipRect);
    }
    if (data) item.disabled = (data->ItemFlags & ImGuiItemFlags_Disabled) != 0;
    else item.disabled = (ctx->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
    s.index[id] = s.building.size();
    s.building.push_back(std::move(item));
}

void OnItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags flags) {
    State& s = S();
    if (!s.on) return;
    const auto found = s.index.find(id);
    if (found == s.index.end()) return;
    Item& item = s.building[found->second];
    item.label = label ? label : "";
    item.hasLabel = true;
    item.checked = (flags & ImGuiItemStatusFlags_Checked) != 0;
    item.opened = (flags & ImGuiItemStatusFlags_Opened) != 0;
}

} // namespace

void InstallHooks() {
    probe_hooks::itemAdd = &OnItemAdd;
    probe_hooks::itemInfo = &OnItemInfo;
}

} // namespace bz::app::probe
#endif
