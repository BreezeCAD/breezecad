// Bottom bars: open documents as tabs and the information line.

#include "app/testing/UiProbe.h"
#include "app/Import.h"
#include "app/Format.h"
#include "app/Operations.h"
#include "app/drawing/DrawingEditor.h"
#include "app/features/OperationEditors.h"
#include "app/shell/Shell.h"
#include "app/shell/TabWindow.h"
#include "app/sketch/SketchEditor.h"
#include "app/sketch/SketchRepair.h"
#include "app/mobile/TouchText.h"
#include "core/I18n.h"
#include "core/Monitor.h"
#include "kernel/Model.h"
#include "document/SketchFeature.h"
#include "ui/Menus.h"
#include "ui/Widgets.h"

#include <cmath>
#include <cstdio>
#include <format>
#include <vector>

namespace bz::app {

std::string FormatPolarStep(double step) {
    char text[16];
    std::snprintf(text, sizeof text, "%g", step);
    return text;
}

void DrawPolarStepMenu(ui::Ui& ui, Settings& settings) {
    // Polar tracking, as in AutoCAD (the same steps): a line keeps to
    // multiples of the angle. "Орто" goes first when both are on.
    if (!ui::BeginSubmenu(ui, Tr("Полярное отслеживание"), {})) return;
    if (ui::MenuItem(ui, Tr("Выключено"), nullptr, {}, settings.polarStep <= 0)) settings.polarStep = 0;
    for (const double step : kPolarSteps) {
        const std::string label = FormatPolarStep(step) + "\xC2\xB0";
        if (ui::MenuItem(ui, label.c_str(), nullptr, {}, std::abs(settings.polarStep - step) < 1e-6)) {
            settings.polarStep = step;
            settings.orthoMode = false;   // the two do not work together
        }
    }
    ImGui::EndMenu();
}


void DrawProjectTabs(AppContext& app, ImVec2 pos, float width) {
    ui::Ui& ui = app.ui;
    const ui::ThemeColors& c = ui.C();
    const float h = ui.S(ui.theme.metrics.tabBarHeight);
    ImDrawList* dl = BeginArea("##tabs", pos, {width, h}, c.appBackground);
    dl->AddLine(pos, {pos.x + width, pos.y}, ui::ToU32(c.divider));

    float x = pos.x + ui.S(8);
    ImGui::SetCursorScreenPos({x, pos.y + (h - ui.S(30)) / 2});
    if (ui::IconButton(ui, "##tab-home", "ui-home", 32, 16, Tr("Главная страница"), true, app.workspace.ShowsHome()))
        app.workspace.ShowHome(true);
    x += ui.S(40);
    dl->AddLine({x, pos.y + ui.S(8)}, {x, pos.y + h - ui.S(8)}, ui::ToU32(c.fieldBorder));
    x += ui.S(4);

    // Reserve fixed controls at the right edge; a long name or the 24th
    // document must never push away the list or the new-document button.
    const float menuX=pos.x+width-ui.S(72), plusX=pos.x+width-ui.S(34);
    const float available=std::max(0.0f,menuX-ui.S(4)-x);
    std::vector<float> widths;
    for (std::size_t i=0;i<app.workspace.sessions.size();++i) {
        const bool active=static_cast<int>(i)==app.workspace.ActiveIndex() && !app.workspace.ShowsHome();
        const auto title=app.workspace.sessions[i]->Title();
        ImFont* font=active?ui.fonts.medium:ui.fonts.body;
        widths.push_back(font->CalcTextSizeA(ui.S(12),FLT_MAX,0,title.c_str()).x+ui.S(48));
    }
    const auto visible=VisibleTabs(widths,available>=ui.S(48)?available:0,ui.S(2),app.workspace.ActiveIndex());
    for (std::size_t i = visible.first; i < visible.end; ++i) {
        Session& s = *app.workspace.sessions[i];
        const bool active = static_cast<int>(i) == app.workspace.ActiveIndex() && !app.workspace.ShowsHome();
        const std::string title = s.Title();
        ImFont* font = active ? ui.fonts.medium : ui.fonts.body;
        const float w=std::min(widths[i],available);
        ImGui::SetCursorScreenPos({x, pos.y});
        ImGui::PushID(static_cast<int>(i));
        // The close cross is drawn over the tab, and only while the tab is
        // hovered. Pressing the cross made it the active item, the tab stopped
        // counting as hovered, the cross vanished before the release and the
        // click was lost (Ctrl+W worked). Keep the tab hovered under its cross
        // and while the cross is held.
        ImGui::SetNextItemAllowOverlap();
        const bool clicked = ImGui::InvisibleButton("##doc-tab", {w, h}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        probe::Name("doc", title);
        const bool hovered =
            ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        if (clicked && ImGui::IsMouseReleased(ImGuiMouseButton_Middle)) {
            const int index = static_cast<int>(i);
            app.Later([&app, index] { RequestClose(app, index); });
        } else if (clicked) {
            const int index = static_cast<int>(i);
            app.Later([&app, index] { app.workspace.Activate(index); });
        }
        if (active) {
            dl->AddRectFilled({x, pos.y}, {x + w, pos.y + h}, ui::ToU32(c.panel));
            dl->AddRectFilled({x, pos.y}, {x + w, pos.y + ui.S(2)}, ui::ToU32(c.accent));
        } else if (hovered) {
            dl->AddRectFilled({x, pos.y}, {x + w, pos.y + h}, ui::ToU32(c.hover));
        }
        const ImVec4 clip{x+ui.S(12),pos.y,x+w-ui.S(30),pos.y+h};
        dl->AddText(font, ui.S(12), {x + ui.S(12), pos.y + (h - ui.S(12)) / 2 - ui.S(1)},
                    ui::ToU32(active ? c.text : c.textSecondary), title.c_str(),nullptr,0,&clip);
        if (hovered && widths[i]>w) ImGui::SetTooltip("%s",title.c_str());
        // Unsaved dot, or a close cross on hover.
        const ImVec2 mark{x+w-ui.S(22), pos.y + h / 2};
        if (hovered) {
            ImGui::SetCursorScreenPos({mark.x - ui.S(9), mark.y - ui.S(9)});
            if (ui::IconButton(ui, "##close-tab", "ui-close", 18, 10, Tr("Закрыть (Ctrl+W)"))) {
                const int index = static_cast<int>(i);
                app.Later([&app, index] { RequestClose(app, index); });
            }
        } else if (s.IsModified()) {
            dl->AddCircleFilled(mark, ui.S(3), ui::ToU32(c.accent));
        }
        ImGui::PopID();
        x += w + ui.S(2);
    }
    ImGui::SetCursorScreenPos({menuX,pos.y+(h-ui.S(28))/2});
    if (ui::IconButton(ui,"##tab-list","ui-list",32,16,Tr("Все документы"))) ImGui::OpenPopup("##all-doc-tabs");
    ImGui::SetNextWindowSizeConstraints({ui.S(270),0},{ui.S(310),std::min(ui.S(380),ImGui::GetIO().DisplaySize.y*0.75f)});
    if (ImGui::BeginPopup("##all-doc-tabs")) {
        for (std::size_t i=0;i<app.workspace.sessions.size();++i) {
            const auto& s=*app.workspace.sessions[i];
            ImGui::PushID(static_cast<int>(i));
            const std::string title = s.Title()+(s.IsModified()?" *":"");
            const bool active=static_cast<int>(i)==app.workspace.ActiveIndex()&&!app.workspace.ShowsHome();
            const auto start=ImGui::GetCursorScreenPos();
            ImGui::PushClipRect(start,{start.x+ui.S(240),start.y+ImGui::GetTextLineHeightWithSpacing()},true);
            const bool select=ImGui::Selectable(title.c_str(),active,ImGuiSelectableFlags_NoAutoClosePopups,{ui.S(240),0});
            ImGui::PopClipRect();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",title.c_str());
            if (select) {
                const int index=static_cast<int>(i);
                app.Later([&app,index]{app.workspace.Activate(index);});
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ui::IconButton(ui,"##close-listed","ui-close",18,10,Tr("Закрыть (Ctrl+W)"))) {
                const int index=static_cast<int>(i);
                app.Later([&app,index]{RequestClose(app,index);});
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    ImGui::SetCursorScreenPos({plusX, pos.y + (h - ui.S(28)) / 2});
    if (ui::IconButton(ui, "##tab-new", "ui-plus", 28, 12, Tr("Создать (Ctrl+N)"))) app.Later([&app] { OpenNewDocumentDialog(app); });
    EndArea();
}

void DrawStatusBar(AppContext& app, ImVec2 pos, float width) {
    ui::Ui& ui = app.ui;
    const ui::ThemeColors& c = ui.C();
    const float h = ui.S(ui.theme.metrics.statusHeight);
    ImDrawList* dl = BeginArea("##status", pos, {width, h}, c.statusBar);
    dl->AddLine(pos, {pos.x + width, pos.y}, ui::ToU32(c.divider));
    ImFont* font = ui.fonts.caption;
    const float fs = ui.S(11);
    const float ty = pos.y + (h - fs) / 2 - ui.S(1);
    float x = pos.x + ui.S(14);
    const auto text = [&](const std::string& s, const Color& color, ImFont* f = nullptr) {
        ImFont* used = f ? f : font;
        dl->AddText(used, fs, {x, ty}, ui::ToU32(color), s.c_str());
        x += used->CalcTextSizeA(fs, FLT_MAX, 0, s.c_str()).x + ui.S(18);
    };

    Session* s = app.Doc();
    if (!s || app.workspace.ShowsHome()) {
        text(Tr("Главная страница"), c.text, ui.fonts.medium);
        const bool fingers = app.shell.mobile.touchScreen && !app.shell.mobile.hardKeyboard;
        const std::string home = Tr("Создайте документ (Ctrl+N) или откройте его (Ctrl+O)");
        text(fingers ? mobile::TouchHint(home) : home, c.textSecondary);
        EndArea();
        return;
    }

    // Mode and what to do next.
    std::string mode = Tr(app.Doc() && app.Doc()->assembly ? "Сборка" : "Деталь"), hint;
    if (s->drawing) {
        mode = Tr("Чертёж");
        hint = Trf("{} · колесо — масштаб, перетаскивание — сдвиг листа, двойной щелчок по основной надписи — заполнить",
                   DrawingSheetCaption(*s->drawing));
    } else if (const OperationEditor* operation = app.ops.Active()) {
        mode = operation->Title();
        hint = operation->Hint();
    } else if (s->mode == EditMode::Sketch) {
        mode = Trf("Эскиз: {}", Tr(InfoOf(app.sketch.Tool()).label));
        hint = app.sketch.Hint(*s);
    } else if (s->mode == EditMode::PickPlane) {
        mode = Tr("Новый эскиз");
        hint = Tr("Выберите плоскость начала координат или плоскую грань модели. Esc — отмена");
    } else {
        const MouseNavigation& m = app.settings.mouse;
        hint = Trf("{} — вращение, {} — сдвиг, прокрутка — масштаб, двойной щелчок в дереве — редактировать",
                   GestureText(m.orbit), GestureText(m.pan));
        if (app.shell.mobile.touchScreen)
            hint = Tr("Один палец — вращение, два — сдвиг, разведите пальцы — масштаб, двойное касание в дереве — редактировать");
    }
    // Fingers and no keyboard: no keys in the hints, taps instead of clicks.
    if (app.shell.mobile.touchScreen && !app.shell.mobile.hardKeyboard) hint = mobile::TouchHint(std::move(hint));
    text(mode, c.text, ui.fonts.medium);

    // Right side first (it must stay visible), then the hint takes the rest.
    float right = pos.x + width - ui.S(14);
    const auto rightText = [&](const std::string& s2, const Color& color) {
        const float w = font->CalcTextSizeA(fs, FLT_MAX, 0, s2.c_str()).x;
        right -= w;
        dl->AddText(font, fs, {right, ty}, ui::ToU32(color), s2.c_str());
        right -= ui.S(18);
    };
    // The open operation's own error is shown in its panel, not counted here.
    const OperationEditor* operation = app.ops.Active();
    const ObjectId editing = operation ? operation->EditedFeature() : ObjectId{};
    int errors = 0;
    for (const auto& f : s->doc.Features()) errors += f->status.state == doc::FeatureState::Error && f->id != editing ? 1 : 0;
    if (app.ops.photo.Rendering()) {
        // «Кадр» made over a few frames: how far, and how to stop it.
        rightText(Tr("Отмена — Esc"), c.textSecondary);
        rightText(Trf("Кадр — {}%", static_cast<int>(app.ops.photo.Progress(app) * 100)), c.accent);
    } else if (const std::optional<double> importing = ImportProgressOf(*s)) {
        // «Импорт» on another thread: how far, and how to stop it.
        rightText(Tr("Отмена — Esc"), c.textSecondary);
        rightText(Trf("Импорт — {}%", static_cast<int>(*importing * 100)), c.accent);
    } else if (s->Rebuilding()) {
        // A rebuild under way in slices: a bar with how far it is.
        const kernel::Model::Progress p = s->RebuildProgress();
        const float barW = ui.S(90), barH = ui.S(6);
        const std::string label = Tr("Перестроение");
        const float lw = font->CalcTextSizeA(fs, FLT_MAX, 0, label.c_str()).x;
        right -= barW;
        const float by = pos.y + (h - barH) / 2;
        dl->AddRectFilled({right, by}, {right + barW, by + barH}, ui::ToU32(c.dividerSoft), barH / 2);
        if (p.total > 1) {
            const float share = static_cast<float>(p.done) / static_cast<float>(p.total);
            dl->AddRectFilled({right, by}, {right + std::max(barH, barW * share), by + barH}, ui::ToU32(c.accent), barH / 2);
        } else {
            // One long operation: how far it is is unknown, a part runs back and forth.
            const float part = barW * 0.3f;
            const float t = static_cast<float>(std::fmod(ImGui::GetTime() * 0.8, 2.0));
            const float x0 = right + (barW - part) * (t < 1.0f ? t : 2.0f - t);
            dl->AddRectFilled({x0, by}, {x0 + part, by + barH}, ui::ToU32(c.accent), barH / 2);
        }
        right -= ui.S(8) + lw;
        dl->AddText(font, fs, {right, ty}, ui::ToU32(c.textSecondary), label.c_str());
        right -= ui.S(18);
        // Which operation it is at, and how many there are: a long rebuild
        // is seen to move (and which operation is the slow one).
        if (const mon::WorkState work = mon::CurrentWork(); work.active && !work.step.empty()) {
            std::string at = Trf("«{}»", work.step);
            if (p.total > 1) at += " · " + Trf("{} из {}", std::min(p.done + 1, p.total), p.total);
            rightText(at, c.textSecondary);
        }
        // A module's command waits for it: the window is locked, this stops it.
        if (app.shell.waiting.locked) {
            const std::string cancel = Tr("Отменить (Esc)");
            const float cw = font->CalcTextSizeA(fs, FLT_MAX, 0, cancel.c_str()).x;
            right -= cw;
            dl->AddText(font, fs, {right, ty}, ui::ToU32(c.accent), cancel.c_str());
            app.shell.waiting.cancelMin = {right - ui.S(6), pos.y};
            app.shell.waiting.cancelMax = {right + cw + ui.S(6), pos.y + h};
            right -= ui.S(18);
        }
    } else {
        rightText(errors ? Trf("Ошибок: {}", errors) : Tr("Готово"), errors ? c.danger : c.success);
    }
    rightText(UnitLabel(Quantity::Length, s->doc.units), c.textSecondary);
    if (s->mode == EditMode::Sketch) {
        if (const auto* sk = s->doc.FindAs<doc::SketchFeature>(s->activeSketch)) {
            const int dof = sk->analysis.degreesOfFreedom;
            if (dof == 0) rightText(Tr("Эскиз полностью определён"), c.success);
            else if (dof > 0) rightText(Trf("Степеней свободы: {}", dof), c.textSecondary);
            else rightText(Tr("Ограничения противоречат"), c.danger);
            // Its projections broke: a red "!" that offers to restore it.
            if (sk->HasBrokenProjections()) {
                const std::string label = std::string("! ") + Tr("Проекция сломана");
                const float w = font->CalcTextSizeA(fs, FLT_MAX, 0, label.c_str()).x;
                right -= w;
                ImGui::SetCursorScreenPos({right, pos.y});
                if (ImGui::InvisibleButton("##broken-projection", {w, h})) ImGui::OpenPopup(kSketchRepairPopup);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ui::ItemTooltip(ui, Tr("Проекция потеряла своё ребро или не сходится с эскизом после изменений выше по дереву"));
                }
                dl->AddText(font, fs, {right, ty}, ui::ToU32(c.danger), label.c_str());
                right -= ui.S(18);
                SketchRepairMenu(app, *s, sk->id);
            }
        }
        if (const auto cursor = app.sketch.Cursor()) {
            const std::string coords = "X " + FormatValue(cursor->x, Quantity::Length, s->doc.units, 2) + "   Y " +
                                       FormatValue(cursor->y, Quantity::Length, s->doc.units, 2);
            const float w = ui.fonts.mono->CalcTextSizeA(fs, FLT_MAX, 0, coords.c_str()).x;
            right -= w;
            dl->AddText(ui.fonts.mono, fs, {right, ty}, ui::ToU32(c.textSecondary), coords.c_str());
            right -= ui.S(18);
        }
        const std::string polar = !app.settings.orthoMode && app.settings.polarStep > 0
                                      ? Trf("Полярное {}°", FormatPolarStep(app.settings.polarStep)) + "  \xC2\xB7  "
                                      : std::string();
        const std::string snaps = polar + (app.settings.orthoMode ? std::string(Tr("Орто")) + "  \xC2\xB7  " : std::string()) + Trf("Привязки: {}", app.settings.pointSnap && app.settings.gridSnap ? Tr("точки, сетка")
                                                       : app.settings.pointSnap                       ? Tr("точки")
                                                       : app.settings.gridSnap                        ? Tr("сетка")
                                                                                                      : Tr("выкл"));
        const float w = font->CalcTextSizeA(fs, FLT_MAX, 0, snaps.c_str()).x;
        right -= w;
        ImGui::SetCursorScreenPos({right, pos.y});
        if (ImGui::InvisibleButton("##snaps", {w, h})) ImGui::OpenPopup("##snap-menu");
        dl->AddText(font, fs, {right, ty}, ui::ToU32(ImGui::IsItemHovered() ? c.accent : c.textSecondary), snaps.c_str());
        right -= ui.S(18);
        ui::MenuStyle style(ui);   // before Begin: must outlive the End call
        if (ImGui::BeginPopup("##snap-menu")) {
            if (ui::MenuItem(ui, Tr("Привязка к точкам и кривым"), nullptr, {}, app.settings.pointSnap))
                app.settings.pointSnap = !app.settings.pointSnap;
            if (ui::MenuItem(ui, Tr("Привязка к сетке"), nullptr, {}, app.settings.gridSnap)) app.settings.gridSnap = !app.settings.gridSnap;
            if (ui::MenuItem(ui, Tr("Ортогональный режим"), "F8", {}, app.settings.orthoMode)) app.settings.orthoMode = !app.settings.orthoMode;
            DrawPolarStepMenu(ui, app.settings);
            ImGui::EndPopup();
        }
    }
    const ImVec4 clip{x, pos.y, right, pos.y + h};
    dl->AddText(font, fs, {x, ty}, ui::ToU32(c.textSecondary), hint.c_str(), nullptr, 0, &clip);
    EndArea();
}

} // namespace bz::app
