#include "../Fixtures.h"
#include "app/AppContext.h"
#include "app/features/OperationEditors.h"
#include "app/mobile/TouchInput.h"
#include "app/sketch/SketchEditor.h"
#include "app/viewport/TouchGestures.h"
#include "platform/Window.h"

#include <imgui_internal.h>

#include <filesystem>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace bz;
using namespace bz::app;
using namespace bz::app::mobile;

struct TouchFixture {
    ui::Theme theme = ui::Theme::Light();
    ui::Fonts fonts;
    ui::Icons icons;
    ui::Ui ui{theme, fonts, icons};
    Settings settings;
    Workspace workspace;
    ActionRegistry actions;
    Notifications notes;
    Autosave autosave;
    render::Viewport viewport;
    SketchEditor sketch;
    OperationEditors ops;
    ShellState shell;
    std::vector<std::function<void()>> deferred;
    AppContext app{ui, settings, workspace, actions, notes, autosave, viewport, sketch, ops, shell, deferred,
                   0.0, {}, {}, {}, nullptr, nullptr, {}};
    TouchInput input;
    double now = 1.0;

    explicit TouchFixture(const std::filesystem::path& root) : autosave(root / "autosave") {
        auto& m = shell.mobile;
        m.phone = true;
        m.numpad = true;
        m.numpadMin = {0, 0};
        m.numpadMax = {100, 100};
        m.numpadLineMin = {5, 5};
        m.numpadLineMax = {95, 25};
        m.numpadKeys = {{{10, 30}, {45, 70}, '7'}, {{50, 30}, {85, 70}, '8'}};
    }

    void Event(PointerTool tool, PointerAction action, float x, float y, int buttons = 0, int id = 1) {
        now += 0.05;
        input.Push({id, tool, action, x, y, buttons, 0, 0, now});
        input.BeginFrame(app, now);
    }
};

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::string Characters() {
    std::string result;
    for (const ImGuiInputEvent& e : ImGui::GetCurrentContext()->InputEventsQueue)
        if (e.Type == ImGuiInputEventType_Text) result.push_back(static_cast<char>(e.Text.Char));
    return result;
}

bool MousePressed(int button) {
    for (const ImGuiInputEvent& e : ImGui::GetCurrentContext()->InputEventsQueue)
        if (e.Type == ImGuiInputEventType_MouseButton && e.MouseButton.Button == button && e.MouseButton.Down) return true;
    return false;
}

void KeyTap(TouchFixture& f, PointerTool tool) {
    f.Event(tool, PointerAction::Down, 25, 50);
    Check(Characters().empty(), "key fired before release");
    f.Event(tool, PointerAction::Up, 25, 50);
    std::cout << "typed: " << Characters() << ", mouse left: " << MousePressed(0) << '\n';
    Check(Characters() == "7", "a tap must type the selected digit exactly once");
    Check(!MousePressed(0), "the key click leaked to the sketch");
}

void Caret(TouchFixture& f) {
    f.Event(PointerTool::Stylus, PointerAction::Down, 25, 12);
    Check(f.shell.mobile.caretTapX == 25, "pen did not position the caret");
    f.Event(PointerTool::Stylus, PointerAction::Move, 65, 13);
    f.Event(PointerTool::Stylus, PointerAction::Up, 70, 13);
    Check(f.shell.mobile.caretTapX == 70, "caret did not follow the pen");
    Check(Characters().empty() && !MousePressed(0), "caret leaked into the underlying sketch");
}

void CancelAndGaps(TouchFixture& f) {
    f.Event(PointerTool::Stylus, PointerAction::Down, 25, 50);
    f.Event(PointerTool::Finger, PointerAction::Down, 60, 50, 0, 2);
    f.Event(PointerTool::Finger, PointerAction::Up, 60, 50, 0, 2);
    f.Event(PointerTool::Stylus, PointerAction::Cancel, 25, 50);
    f.Event(PointerTool::Stylus, PointerAction::Down, 47, 50);
    f.Event(PointerTool::Stylus, PointerAction::Up, 25, 50);
    f.Event(PointerTool::Stylus, PointerAction::Down, 25, 50);
    f.Event(PointerTool::Stylus, PointerAction::Up, 80, 50);
    Check(Characters().empty() && !MousePressed(0), "cancel, moving outside the key or a gap leaked input");
    KeyTap(f, PointerTool::Stylus);
}

void PopupTakesInput(TouchFixture& f) {
    auto& gui = *ImGui::GetCurrentContext();
    f.Event(PointerTool::Stylus, PointerAction::Down, 25, 50);
    // The fx menu overlies the calculator; represent ImGui's open popup state.
    gui.OpenPopupStack.push_back(ImGuiPopupData{});
    f.Event(PointerTool::Stylus, PointerAction::Up, 25, 50);
    Check(Characters().empty() && !MousePressed(0), "opening a popup accepted the pending calculator key");
    f.Event(PointerTool::Stylus, PointerAction::Down, 25, 50);
    f.Event(PointerTool::Stylus, PointerAction::Up, 25, 50);
    Check(Characters().empty() && MousePressed(0), "calculator intercepted a tap meant for the popup");
    gui.OpenPopupStack.clear();
    gui.InputEventsQueue.clear();
    KeyTap(f, PointerTool::Stylus);
}

void NormalPen(TouchFixture& f) {
    f.Event(PointerTool::Stylus, PointerAction::Down, 150, 50);
    f.Event(PointerTool::Stylus, PointerAction::Move, 25, 50);
    f.Event(PointerTool::Stylus, PointerAction::Up, 25, 50);
    Check(Characters().empty() && MousePressed(0), "a pen drag that started outside the calculator was captured");
    ImGui::GetCurrentContext()->InputEventsQueue.clear();
    f.Event(PointerTool::Stylus, PointerAction::Down, 25, 50, 2);
    f.Event(PointerTool::Stylus, PointerAction::Up, 25, 50, 2);
    Check(Characters().empty() && MousePressed(1), "the stylus shortcut was treated as a digit");
    ImGui::GetCurrentContext()->InputEventsQueue.clear();
    f.Event(PointerTool::Eraser, PointerAction::Down, 25, 50);
    f.Event(PointerTool::Eraser, PointerAction::Up, 25, 50);
    Check(Characters().empty() && MousePressed(0), "eraser was treated as a digit");
}
void OperationHandle(TouchFixture& f, std::string_view scenario) {
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {600, 400};
    auto& fonts = f.fonts;
    fonts.body = fonts.bodySmall = fonts.caption = fonts.medium = fonts.strong =
        fonts.title = fonts.display = fonts.mono = fonts.monoLarge = io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

    auto& m = f.shell.mobile;
    m.numpad = false;
    m.viewMin = {0, 0};
    m.viewMax = io.DisplaySize;
    Session& session = f.workspace.NewPart();
    const bool cut = scenario == "handle-cut";
    if (cut) {
        auto& base = test::AddSketch(session.doc);
        test::AddRect(session.doc, base, {0, 0}, {30, 30});
        test::AddExtrude(session.doc, base.id, "40");
    }
    auto& profile = test::AddSketch(session.doc);
    test::AddRect(session.doc, profile, {5, 5}, {15, 15});
    session.RebuildNow();
    f.ops.extrude.StartNew(f.app, session, profile.id);
    auto* extrude = session.doc.FindAs<doc::ExtrudeFeature>(f.ops.extrude.EditedFeature());
    Check(extrude != nullptr, "extrude editor did not create an operation");
    if (cut) {
        extrude->operation = doc::BooleanOp::Cut;
        session.doc.MarkChanged(session.doc.FeatureCount() - 1);
    }
    ViewportFrame vf{{0, 0}, io.DisplaySize, {}, true};
    auto& projection = vf.projection;
    projection.width = 600;
    projection.height = 400;
    projection.mmPerPixel = 0.1;
    projection.matrix = {0, 0, .025, 0, 0, .025, 0, 0, .025, 0, 0, 0, 0, 0, 0, 1};
    const auto frame = [&] {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("##viewport", nullptr, ImGuiWindowFlags_NoDecoration);
        m.handleEditor = f.ops.Active();
        m.handleDocument = f.app.Doc();
        m.handleFeature = m.handleEditor ? m.handleEditor->EditedFeature() : ObjectId{};
        m.handleTips.clear();
        if (!f.workspace.ShowsHome() && m.handleEditor && m.handleDocument == &session)
            m.handleEditor->DrawInViewport(f.app, session, vf);
        ImGui::End();
        ImGui::Render();
    };
    frame();
    frame();
    Check(!m.handleTips.empty(), "operation handle did not draw");
    const auto tip = m.handleTips.front();
    const auto before = extrude->distance.expression;
    const auto finger = [&](PointerAction action, float x, int id = 1) {
        f.Event(PointerTool::Finger, action, x, tip.y, 0, id);
        // ImGui processes queued position/button changes in order.
        for (int i = 0; i < 3; ++i) frame();
    };
    if (scenario == "handle-outside") {
        static platform::Window window;
        Check(window.Create({}), "could not create window for real OCCT camera");
        Check(f.viewport.Init(window.NativeSurface()), "could not initialize viewport");
        f.viewport.SetSize(600, 400, 1);
        const Vec3 eye = f.viewport.Camera().eye;
        finger(PointerAction::Down, tip.x - 80);
        finger(PointerAction::Move, tip.x);
        finger(PointerAction::Move, tip.x + 32);
        Check(NavigateFingers(f.app, vf), "gesture did not reach camera");
        Check((eye - f.viewport.Camera().eye).Length() > 0.01, "camera stayed still");
        Check(extrude->distance.expression == before, "orbit picked up the arrow");
        finger(PointerAction::Up, tip.x + 32);
        return;
    }
    finger(PointerAction::Down, tip.x);
    Check(io.MouseDown[0], "finger on the tip was not captured");
    if (scenario == "handle-second") {
        finger(PointerAction::Down, tip.x + 20, 2);
        finger(PointerAction::Up, tip.x + 20, 2);
        Check(io.MouseDown[0] && extrude->distance.expression == before, "second finger affected the arrow");
    }
    if (scenario == "handle-close") f.ops.Close(f.app, session);
    if (scenario == "handle-document") f.workspace.Close(0);
    if (scenario == "handle-close" || scenario == "handle-document") {
        finger(PointerAction::Move, tip.x + 35);
        Check(!io.MouseDown[0], "closed operation or document still held the pointer");
        return;
    }
    finger(PointerAction::Move, tip.x + 40);
    Check(std::abs(std::stod(extrude->distance.expression) - std::stod(before) - 5.5) < 1e-6,
          "arrow did not change model depth by the expected amount");
    std::cout << "depth " << before << " -> " << extrude->distance.expression << '\n';
    finger(scenario == "handle-cancel" ? PointerAction::Cancel : PointerAction::Up, tip.x + 40);
    Check(!io.MouseDown[0], "pointer stayed captured after release");
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    ImGui::CreateContext();
    int status = 0;
    try {
        TouchFixture f(argv[2]);
        const std::string_view scenario = argv[1];
        if (scenario.starts_with("handle-")) OperationHandle(f, scenario);
        else if (scenario == "finger-digit") KeyTap(f, PointerTool::Finger);
        else if (scenario == "pen-digit") KeyTap(f, PointerTool::Stylus);
        else if (scenario == "pen-caret") Caret(f);
        else if (scenario == "pen-cancel-gaps") CancelAndGaps(f);
        else if (scenario == "pen-outside-shortcuts") NormalPen(f);
        else if (scenario == "popup-priority") PopupTakesInput(f);
        else status = 2;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        status = 1;
    }
    ImGui::DestroyContext();
    return status;
}
