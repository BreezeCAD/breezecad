#include "app/AppContext.h"
#include "app/features/OperationEditors.h"
#include "app/mobile/TouchInput.h"
#include "app/sketch/SketchEditor.h"

#include <imgui_internal.h>

#include <filesystem>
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
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    ImGui::CreateContext();
    int status = 0;
    try {
        TouchFixture f(argv[2]);
        const std::string_view scenario = argv[1];
        if (scenario == "finger-digit") KeyTap(f, PointerTool::Finger);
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
