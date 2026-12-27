// "Дерево построения": the part, its origin, the features (sketches nested
// under the operations that use them, as in Inventor) and the end-of-part
// marker, which can be dragged to roll the part back.

#include "platform/Launch.h"
#include "core/PathText.h"
#include "platform/FileDialogs.h"
#include "platform/Paths.h"
#include "app/testing/UiProbe.h"
#include "app/assembly/AssemblyIssues.h"
#include "app/Format.h"
#include "app/Operations.h"
#include "app/shell/Shell.h"
#include "core/I18n.h"
#include "document/CoilFeature.h"
#include "document/Commands.h"
#include "document/EdgeFeature.h"
#include "document/ExtrudeFeature.h"
#include "document/HoleFeature.h"
#include "document/LoftFeature.h"
#include "document/SurfaceFeature.h"
#include "document/Origin.h"
#include "document/PatternFeature.h"
#include "document/RevolveFeature.h"
#include "document/SectionFeature.h"
#include "document/SheetMetalFeature.h"
#include "document/ShellFeature.h"
#include "document/WorkPointFeature.h"
#include "document/SketchFeature.h"
#include "document/SweepFeature.h"
#include "document/ThreadFeature.h"
#include "document/WorkAxisFeature.h"
#include "document/WorkPlaneFeature.h"
#include "app/assembly/AssemblyUi.h"
#include "app/assembly/InPlace.h"
#include "app/sketch/SketchRepair.h"
#include "assembly/AssemblyFile.h"
#include "app/Import.h"
#include "document/ImportFeature.h"
#include "ui/Menus.h"
#include "ui/Widgets.h"

#if defined(__ANDROID__)
#include "app/mobile/MobileLayout.h"
#include "core/Log.h"
#include "platform/Mobile.h"
#include <cstring>
#endif

#include <optional>
#include <unordered_map>

namespace bz::app {
namespace {

constexpr const char* kMarkerPayload = "BZ_END_MARKER";

struct RowStyle {
    int         depth = 0;
    bool        caret = false;
    bool        open = false;
    bool        selected = false;
    bool        muted = false;
    const char* icon = "";
    /// A small mark on the icon: what the operation does to the body.
    enum class Badge : unsigned char { None, Cut, Intersect, NewBody } badge = Badge::None;
    std::string meta;
    const char* statusIcon = nullptr;
    std::optional<Color> statusColor;   ///< for a one-colour icon (a lock); none: as drawn
    std::string statusText;
    bool        hideable = false;   ///< has an eye at the right: hide or show it
    bool        hidden = false;
};

/// The operation's mark at the corner of a tree icon: a token-coloured dot
/// with a white sign, ringed in the row's colour so it reads over the icon.
void DrawBadge(ui::Ui& ui, ImDrawList* dl, ImVec2 centre, RowStyle::Badge badge, bool muted, const Color& ring) {
    const ui::ThemeColors& c = ui.C();
    Color fill = badge == RowStyle::Badge::Cut ? c.danger : badge == RowStyle::Badge::Intersect ? c.opIntersect : c.success;
    Color ink = c.textOnAccent;
    if (muted) fill.a = ink.a = 0.45f;
    const float r = ui.S(4.6f);
    dl->AddCircleFilled(centre, r + ui.S(1.2f), ui::ToU32(ring));
    dl->AddCircleFilled(centre, r, ui::ToU32(fill));
    const float a = r * 0.55f, t = ui.S(1.3f);
    const ImU32 ic = ui::ToU32(ink);
    switch (badge) {
        case RowStyle::Badge::Cut: dl->AddLine({centre.x - a, centre.y}, {centre.x + a, centre.y}, ic, t); break;
        case RowStyle::Badge::NewBody:
            dl->AddLine({centre.x - a, centre.y}, {centre.x + a, centre.y}, ic, t);
            dl->AddLine({centre.x, centre.y - a}, {centre.x, centre.y + a}, ic, t);
            break;
        case RowStyle::Badge::Intersect:   // ∩
            dl->PathArcTo({centre.x, centre.y}, a * 0.9f, 3.14159265f, 6.2831853f, 8);
            dl->PathStroke(ic, 0, t);
            dl->AddLine({centre.x - a * 0.9f, centre.y}, {centre.x - a * 0.9f, centre.y + a}, ic, t);
            dl->AddLine({centre.x + a * 0.9f, centre.y}, {centre.x + a * 0.9f, centre.y + a}, ic, t);
            break;
        case RowStyle::Badge::None: break;
    }
}

/// The mark of an operation that turns a sketch into a solid. Joining is the
/// usual case and gets none; the first solid is the body, so not "new".
RowStyle::Badge OperationBadge(const doc::Feature& f, ObjectId firstSolid) {
    doc::BooleanOp operation;
    if (const auto* op = dynamic_cast<const doc::SketchSolidFeature*>(&f); op && !dynamic_cast<const doc::SheetMetalFeature*>(&f))
        operation = op->operation;
    else if (const auto* loft = dynamic_cast<const doc::LoftFeature*>(&f))
        operation = loft->operation;
    else
        return RowStyle::Badge::None;
    switch (operation) {
        case doc::BooleanOp::Cut:       return RowStyle::Badge::Cut;
        case doc::BooleanOp::Intersect: return RowStyle::Badge::Intersect;
        case doc::BooleanOp::NewBody:   return f.id == firstSolid ? RowStyle::Badge::None : RowStyle::Badge::NewBody;
        case doc::BooleanOp::Join:      break;
    }
    return RowStyle::Badge::None;
}

/// Does a feature belong to the kind the tree is filtered to?
bool OfKind(const doc::Feature& f, ShellState::TreeKind kind) {
    using K = ShellState::TreeKind;
    const auto* sketch = dynamic_cast<const doc::SketchFeature*>(&f);
    const bool work = dynamic_cast<const doc::WorkPlaneFeature*>(&f) || dynamic_cast<const doc::WorkAxisFeature*>(&f) ||
                      dynamic_cast<const doc::WorkPointFeature*>(&f);
    switch (kind) {
        case K::All:          return true;
        case K::Operations:   return !sketch && !work;
        case K::Sketches:     return sketch != nullptr;
        case K::WorkGeometry: return work;
        case K::Problems:
            // Not "not computed" (below the end marker) nor "suppressed": those are the user's choice.
            return f.status.state == doc::FeatureState::Error || f.status.state == doc::FeatureState::Warning ||
                   (sketch && sketch->HasBrokenProjections());
    }
    return true;
}

/// Draws a tree row; returns its interaction.
struct RowResult {
    bool clicked = false;
    bool doubleClicked = false;
    bool caretClicked = false;
    bool eyeClicked = false;
    bool statusClicked = false;   ///< on the status icon (a problem to fix)
    bool hovered = false;
};

RowResult Row(AppContext& app, const char* id, const std::string& name, const RowStyle& style, float width) {
    ui::Ui& ui = app.ui;
    const ui::ThemeColors& c = ui.C();
    RowResult r;
    // Compact rows on a desktop; a finger needs the taller ones.
    const float h = app.shell.mobile.phone ? ui.S(28) : ui.S(22);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    r.clicked = ImGui::InvisibleButton("##row", {width, h}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    probe::Name("tree", name);
    r.hovered = ImGui::IsItemHovered();
    r.doubleClicked = r.hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    ImGui::PopID();
    // Scrolled out of sight: the row is there (for scrolling and menus) but
    // not drawn — a tree of hundreds of components costs only what shows.
    if (!ImGui::IsItemVisible()) return r;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (style.selected) {
        dl->AddRectFilled(p, {p.x + width, p.y + h}, ui::ToU32(c.selectedRow), ui.S(5));
        dl->AddRectFilled(p, {p.x + ui.S(2), p.y + h}, ui::ToU32(c.accent));
    } else if (r.hovered) {
        dl->AddRectFilled(p, {p.x + width, p.y + h}, ui::ToU32(c.hoverRow), ui.S(5));
    }

    const ImVec2 mouse = ImGui::GetMousePos();
    // The eye in its own column at the very left, the same for every depth:
    // open or crossed out, always shown, so what is hidden is seen at a glance.
    const float eyeX = p.x + ui.S(4);
    if (style.hideable) {
        const float es = ui.S(14);
        const bool overEye = r.hovered && mouse.x >= eyeX - ui.S(3) && mouse.x <= eyeX + es + ui.S(3);
        ui.icons.Draw(dl, style.hidden ? "ui-eye-off" : "ui-eye", {eyeX, p.y + (h - es) / 2}, es,
                      overEye ? c.text : style.hidden ? c.textDisabled : c.textMuted);
        if (overEye) ui::ItemTooltip(ui, style.hidden ? Tr("Показать") : Tr("Скрыть"));
        if (r.clicked && overEye) {
            r.eyeClicked = true;
            r.clicked = false;
        }
    }

    float x = p.x + ui.S(22) + ui.S(14) * static_cast<float>(std::max(0, style.depth - 1));
    if (style.caret) {
        ui.icons.Draw(dl, style.open ? "ui-chevron-down" : "ui-chevron-right", {x, p.y + (h - ui.S(11)) / 2}, ui.S(11), c.textMuted);
        if (r.clicked && mouse.x >= x - ui.S(3) && mouse.x <= x + ui.S(13)) {
            r.caretClicked = true;
            r.clicked = false;
        }
    }
    x += ui.S(14);
    if (*style.icon) {
        const float iy = p.y + (h - ui.S(16)) / 2;
        ui.icons.Draw(dl, style.icon, {x, iy}, ui.S(16), {1, 1, 1, style.muted ? 0.45f : 1.0f});
        if (style.badge != RowStyle::Badge::None)
            DrawBadge(ui, dl, {x + ui.S(13), iy + ui.S(13)}, style.badge, style.muted, style.selected ? c.selectedRow : r.hovered ? c.hoverRow : c.panel);
        x += ui.S(22);
    }

    // Right side: the status icon and meta text.
    float right = p.x + width - ui.S(8);
    if (style.statusIcon) {
        right -= ui.S(16);
        ui.icons.Draw(dl, style.statusIcon, {right, p.y + (h - ui.S(15)) / 2}, ui.S(15), style.statusColor.value_or(Color{1, 1, 1, 1}));
        if (r.clicked && mouse.x >= right - ui.S(4) && mouse.x <= right + ui.S(20)) {
            r.statusClicked = true;
            r.clicked = false;
        }
        if (r.hovered && mouse.x >= right - ui.S(4) && mouse.x <= right + ui.S(20)) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        right -= ui.S(6);
    }
    if (!style.meta.empty()) {
        const float mw = ui.fonts.mono->CalcTextSizeA(ui.S(11), FLT_MAX, 0, style.meta.c_str()).x;
        right -= mw;
        dl->AddText(ui.fonts.mono, ui.S(11), {right, p.y + (h - ui.S(11)) / 2}, ui::ToU32(c.textMuted), style.meta.c_str());
        right -= ui.S(8);
    }
    ImFont* font = style.selected ? ui.fonts.medium : ui.fonts.body;
    const Color tc = style.muted ? c.textDisabled : c.text;
    const ImVec4 clip{x, p.y, right, p.y + h};
    dl->AddText(font, ui.S(13), {x, p.y + (h - ui.S(13)) / 2 - ui.S(1)}, ui::ToU32(tc), name.c_str(), nullptr, 0, &clip);

    if (r.hovered && !style.statusText.empty()) ui::ItemTooltip(ui, style.statusText.c_str());
    return r;
}

std::string FeatureMeta(const doc::Feature& f, const doc::Document& d) {
    if (const auto* ex = dynamic_cast<const doc::ExtrudeFeature*>(&f)) {
        if (ex->extent == doc::ExtentType::ThroughAll) return Tr("насквозь");
        if (ex->extent == doc::ExtentType::ToPlane)   // the distance is not used: up to what
            return ex->toPlane || !ex->toFace.IsSet() || !ex->toFace.curved ? Tr("до плоскости") : Tr("до грани");
        if (ex->extent == doc::ExtentType::Asymmetric)   // 10 / 5 мм
            return FormatValue(ex->distance.value, Quantity::Length, d.units) + " / " +
                   FormatValue(ex->distance2.value, Quantity::Length, d.units) + " " + UnitLabel(Quantity::Length, d.units);
        return FormatValue(ex->distance.value, Quantity::Length, d.units) + " " + UnitLabel(Quantity::Length, d.units);
    }
    if (const auto* surface = dynamic_cast<const doc::SurfaceExtrudeFeature*>(&f))
        return FormatValue(surface->distance.value, Quantity::Length, d.units) + " " + UnitLabel(Quantity::Length, d.units);
    if (const auto* thicken = dynamic_cast<const doc::SurfaceThickenFeature*>(&f))
        return FormatValue(thicken->thickness.value, Quantity::Length, d.units) + " " + UnitLabel(Quantity::Length, d.units);
    if (const auto* fillet = dynamic_cast<const doc::FilletFeature*>(&f))
        return "R" + FormatValue(fillet->radius.value, Quantity::Length, d.units);
    if (const auto* chamfer = dynamic_cast<const doc::ChamferFeature*>(&f)) {
        const std::string first = FormatValue(chamfer->distance.value, Quantity::Length, d.units);
        switch (chamfer->mode) {
            case doc::ChamferMode::EqualDistance: return first + "\xC3\x97" + "45\xC2\xB0";   // 2×45°
            case doc::ChamferMode::DistanceAngle:
                return first + "\xC3\x97" + FormatValue(chamfer->angle.value, Quantity::Angle, d.units) + "\xC2\xB0";
            case doc::ChamferMode::TwoDistances:
                return first + "\xC3\x97" + FormatValue(chamfer->distance2.value, Quantity::Length, d.units);   // 2×5
        }
    }
    if (const auto* shell = dynamic_cast<const doc::ShellFeature*>(&f))
        return FormatValue(shell->thickness.value, Quantity::Length, d.units) + " " + UnitLabel(Quantity::Length, d.units);
    if (const auto* hole = dynamic_cast<const doc::HoleFeature*>(&f)) {
        std::string meta = "\xC3\x98" + FormatValue(hole->diameter.value, Quantity::Length, d.units);   // Ø6.6
        if (hole->centres.size() > 1) meta += " \xC3\x97" + std::to_string(hole->centres.size());
        return meta;
    }
    if (const auto* thread = dynamic_cast<const doc::ThreadFeature*>(&f); thread && thread->site)
        return "M" + FormatValue(thread->site->nominal, Quantity::Length, d.units) + "\xC3\x97" +
               FormatValue(thread->pitch.value, Quantity::Length, d.units);   // M8×1.25
    if (const auto* wp = dynamic_cast<const doc::WorkPlaneFeature*>(&f))
        return (wp->reversed ? "\xE2\x88\x92" : "") + FormatValue(wp->offset.value, Quantity::Length, d.units) + " " +
               UnitLabel(Quantity::Length, d.units);
    if (const auto* p = dynamic_cast<const doc::PatternFeature*>(&f)) {
        const auto copies = p->Copies();
        return copies ? "\xC3\x97" + std::to_string(copies->size() + 1) : std::string();   // ×N
    }
    if (const auto* rev = dynamic_cast<const doc::RevolveFeature*>(&f)) {
        if (rev->extent == doc::RevolveExtent::Full) return "360\xC2\xB0";
        return FormatValue(rev->angle.value, Quantity::Angle, d.units) + UnitLabel(Quantity::Angle, d.units);
    }
    if (const auto* sk = dynamic_cast<const doc::SketchFeature*>(&f); sk && sk->analysis.degreesOfFreedom > 0)
        return "\xE2\x89\x88" + std::to_string(sk->analysis.degreesOfFreedom);   // ≈N: not fully defined
    if (const auto* imp = dynamic_cast<const doc::ImportFeature*>(&f))   // STEP · 3, STL
        return imp->kind == doc::ImportKind::Mesh || imp->bodyCount <= 1 ? imp->sourceFormat
                                                                         : imp->sourceFormat + " \xC2\xB7 " + std::to_string(imp->bodyCount);
    return {};
}

/// What the eye can hide: a body (of the operation that made it), a sketch,
/// a work plane, axis or point. Other operations change a body, not own one.
bool Hideable(const Session& session, const doc::Feature& f) {
    if (dynamic_cast<const doc::SketchFeature*>(&f) || dynamic_cast<const doc::WorkPlaneFeature*>(&f) ||
        dynamic_cast<const doc::WorkAxisFeature*>(&f) || dynamic_cast<const doc::WorkPointFeature*>(&f))
        return true;
    for (const kernel::BodyInfo& b : session.model.Bodies())
        if (b.id == f.id) return true;
    return f.hidden;   // hidden while it made a body: it can always be shown again
}

void ToggleHidden(Session& session, ObjectId id) {
    const doc::Feature* f = session.doc.Find(id);
    if (!f) return;
    session.Execute(doc::SetHidden(id, !f->hidden, f->hidden ? Trf("Показать {}", f->name) : Trf("Скрыть {}", f->name)));
}

#if defined(__ANDROID__)
void ObserveImeItem(const AppContext& app, const doc::Feature& feature, const char* item) {
    static const bool enabled = platform::mobile::TestCommands().find(",ime-check") != std::string::npos;
    if (!enabled || feature.Type() != doc::ExtrudeFeature::kType) return;
    const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
    if (std::strcmp(item, "field") == 0) {
        log::Info("IME smoke: field {} {} {:.1f} {:.1f} {:.1f} {}",
                  feature.id.value, ImGui::IsItemActive(), lo.y, hi.y,
                  app.shell.mobile.keyboardHeight, app.shell.renameText);
    } else if (ImGui::IsItemVisible()) {
        log::Info("IME smoke: {} {} {:.0f} {:.0f}", item, feature.id.value, (lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
    }
}
#endif

void ContextMenu(AppContext& app, Session& session, const doc::Feature& f, std::size_t index) {
    ui::Ui& ui = app.ui;
    ui::MenuStyle style(ui);   // before Begin: must outlive the End call
    if (!ImGui::BeginPopupContextItem("##feature-menu")) return;
    const ObjectId id = f.id;
    if (ui::MenuItem(ui, Tr("Редактировать"), nullptr, "ui-edit")) app.Later([&app, &session, id] { EditFeature(app, session, id); });
    if (const auto* op = dynamic_cast<const doc::SketchSolidFeature*>(&f)) {
        const ObjectId sk = op->sketch;
        if (ui::MenuItem(ui, Tr("Редактировать эскиз"), nullptr, "tree-sketch"))
            app.Later([&app, &session, sk] { EditFeature(app, session, sk); });
    }
    const bool renameClicked = ui::MenuItem(ui, Tr("Переименовать"), "F2", "ui-rename");
#if defined(__ANDROID__)
    ObserveImeItem(app, f, "rename");
#endif
    if (renameClicked) {
        app.shell.renaming = id;
        app.shell.renameText = f.name;
        app.shell.renameFocus = true;
    }
    if (Hideable(session, f) &&
        ui::MenuItem(ui, f.hidden ? Tr("Показать") : Tr("Скрыть"), nullptr, f.hidden ? "ui-eye" : "ui-eye-off"))
        app.Later([&session, id] { ToggleHidden(session, id); });
    if (ui::MenuItem(ui, f.suppressed ? Tr("Включить") : Tr("Подавить"), nullptr, "ui-suppress")) {
        app.Later([&session, id] {
            const doc::Feature* current = session.doc.Find(id);
            if (!current) return;
            auto edited = current->Clone();
            edited->suppressed = !current->suppressed;
            const std::string label = current->suppressed ? Trf("Включить {}", current->name) : Trf("Подавить {}", current->name);
            session.Execute(doc::ReplaceFeature(std::move(edited), label));
        });
    }
    if (ui::MenuItem(ui, Tr("Переместить маркер конца сюда"), nullptr, "ui-marker"))
        app.Later([&session, index] { session.Execute(doc::SetEndMarker(session.doc, index + 1)); });
    ImGui::Separator();
    if (ui::MenuItem(ui, Tr("Удалить"), "Del", "ui-trash")) app.Later([&app, &session, id] { DeleteFeature(app, session, id); });
    ImGui::EndPopup();
}

} // namespace

void DrawTreePanel(AppContext& app, Session& session, float width) {
    if (session.assembly) {
        DrawAssemblyTree(app, session, width);
        return;
    }
    // A part edited in place: whose it is and the way back, over its tree.
    if (session.host) DrawInPlaceBar(app, session, width);
    ui::Ui& ui = app.ui;
    const ui::ThemeColors& c = ui.C();
    doc::Document& d = session.doc;

    using Kind = ShellState::TreeKind;
    Kind& kind = app.shell.treeKind;
    // Problems at a glance: the «Проблемы N» chip lists only them.
    int problems = 0;
    for (const auto& f : d.Features()) problems += OfKind(*f, Kind::Problems) ? 1 : 0;
    if (problems == 0 && kind == Kind::Problems) kind = Kind::All;

    // Header; the name filter's magnifier is at the right.
    const float headerH = ui.S(40);
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddText(ui.fonts.strong, ui.S(13), {p.x + ui.S(14), p.y + (headerH - ui.S(13)) / 2 - ui.S(1)}, ui::ToU32(c.text),
                    Tr("Дерево построения"));
        ImGui::SetCursorScreenPos({p.x + width - ui.S(38), p.y + ui.S(7)});
        if (ui::IconButton(ui, "##tree-search", "ui-search", 26, 15, Tr("Поиск по дереву"), true, app.shell.treeSearch)) {
            app.shell.treeSearch = !app.shell.treeSearch;
            app.shell.treeFilter.clear();
        }
        ImGui::SetCursorScreenPos({p.x, p.y + headerH});
    }
    if (app.shell.treeSearch) {
        ui::TextField(ui, "##filter", app.shell.treeFilter, width - ui.S(16), Tr("Имя операции"), ImGui::IsWindowAppearing());
        ImGui::Dummy({0, ui.S(4)});
    }
    // Kind chips, always at hand (макет design/tree-header): «Всё · Тела · Эскизы · Раб. · Проблемы N».
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float chipH = app.shell.mobile.phone ? ui.S(28) : ui.S(24);
        const float gap = ui.S(4), padX = ui.S(10);
        const Kind  kinds[] = {Kind::All, Kind::Operations, Kind::Sketches, Kind::WorkGeometry, Kind::Problems};
        const std::string labels[] = {Tr("Всё"), Tr("Тела"), Tr("Эскизы"), Tr("Раб."),
                                      problems > 0 ? Trf("Проблемы {}", problems) : std::string()};
        // One row: on a narrow panel the text shrinks a little (as the segmented did).
        float fs = ui.S(12);
        const float avail = width - ui.S(16);
        const auto rowWidth = [&] {
            float w = 0;
            for (const auto& l : labels)
                if (!l.empty()) w += ui.fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0, l.c_str()).x + 2 * padX + gap;
            return w > gap ? w - gap : 0;
        };
        if (rowWidth() > avail) fs = std::max(ui.S(9), fs * avail / rowWidth());
        const ImVec2 start = ImGui::GetCursorScreenPos();
        float cx = start.x + ui.S(8);
        for (int i = 0; i < 5; ++i) {
            if (labels[i].empty()) continue;
            const bool on = kind == kinds[i];
            const float cw = ui.fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0, labels[i].c_str()).x + 2 * padX;
            ImGui::SetCursorScreenPos({cx, start.y});
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("chip", {cw, chipH})) kind = on ? Kind::All : kinds[i];
            ImGui::PopID();
            const bool hover = ImGui::IsItemHovered();
            if (on)
                dl->AddRectFilled({cx, start.y}, {cx + cw, start.y + chipH}, ui::ToU32(c.accentSoft), chipH / 2);
            else if (hover)
                dl->AddRectFilled({cx, start.y}, {cx + cw, start.y + chipH}, ui::ToU32(c.hover), chipH / 2);
            dl->AddText(ui.fonts.medium, fs, {cx + padX, start.y + (chipH - fs) / 2},
                        ui::ToU32(on ? c.accentHover : hover ? c.text : c.textSecondary), labels[i].c_str());
            cx += cw + gap;
        }
        // The divider under the chips (was under the header alone).
        const float rowsY = start.y + chipH + ui.S(6);
        dl->AddLine({start.x, rowsY - 1}, {start.x + width, rowsY - 1}, ui::ToU32(c.dividerSoft));
        ImGui::SetCursorScreenPos({start.x, rowsY});
    }

    const float rowW = width - ui.S(12);
    ImGui::SetCursorPosX(ui.S(6));
    ImGui::BeginGroup();
    // Rows packed close: the tree of a long part fits without scrolling.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, ui.S(1)});
    ImGui::Dummy({0, ui.S(4)});
    app.shell.hoveredTreeItem = {};

    // Part.
    {
        RowStyle style;
        style.icon = "tree-part";
        Row(app, "##part", session.Title(), style, rowW);
    }

    // Origin folder.
    {
        RowStyle style;
        style.depth = 1;
        style.caret = true;
        style.open = app.shell.originExpanded;
        style.icon = "tree-origin";
        const RowResult r = Row(app, "##origin", Tr("Начало координат"), style, rowW);
        if (r.clicked || r.caretClicked) app.shell.originExpanded = !app.shell.originExpanded;
        if (app.shell.originExpanded) {
            const struct {
                ObjectId    id;
                const char* name;
                const char* icon;
            } items[] = {{doc::origin::kPlaneXY, Tr("Плоскость XY"), "tree-plane"}, {doc::origin::kPlaneXZ, Tr("Плоскость XZ"), "tree-plane"},
                         {doc::origin::kPlaneYZ, Tr("Плоскость YZ"), "tree-plane"}, {doc::origin::kAxisX, Tr("Ось X"), "tree-axis"},
                         {doc::origin::kAxisY, Tr("Ось Y"), "tree-axis"},           {doc::origin::kAxisZ, Tr("Ось Z"), "tree-axis"},
                         {doc::origin::kPoint, Tr("Центральная точка"), "tree-point"}};
            for (const auto& item : items) {
                RowStyle s;
                s.depth = 2;
                s.icon = item.icon;
                s.selected = session.selectedFeature == item.id;
                const RowResult rr = Row(app, item.name, item.name, s, rowW);
                if (rr.hovered) app.shell.hoveredTreeItem = item.id;
                if (rr.clicked) session.selectedFeature = item.id;
                if (rr.doubleClicked && doc::origin::PlaneFrame(item.id))
                    app.Later([&app] { StartSketch(app); });
            }
        }
    }

    // Which sketch each operation uses: those sketches nest under it.
    std::unordered_map<ObjectId, ObjectId> consumedBy;
    for (const auto& f : d.Features()) {
        ObjectId sketch;
        if (const auto* op = dynamic_cast<const doc::SketchSolidFeature*>(f.get())) sketch = op->sketch;
        if (const auto* surf = dynamic_cast<const doc::SurfaceExtrudeFeature*>(f.get())) sketch = surf->sketch;
        if (const auto* fill = dynamic_cast<const doc::SurfaceFillFeature*>(f.get())) sketch = fill->sketch;
        if (sketch && !consumedBy.count(sketch)) consumedBy[sketch] = f->id;
    }

    // The first solid makes the part's body: "new body" is marked only after it.
    ObjectId firstSolid{};
    for (const auto& f : d.Features())
        if ((dynamic_cast<const doc::SketchSolidFeature*>(f.get()) && !dynamic_cast<const doc::SheetMetalFeature*>(f.get())) ||
            dynamic_cast<const doc::LoftFeature*>(f.get()) || dynamic_cast<const doc::SurfaceThickenFeature*>(f.get()) || dynamic_cast<const doc::SurfaceSewFeature*>(f.get())) {
            firstSolid = f->id;
            break;
        }

    const std::string& filter = app.shell.treeFilter;
    const auto draw = [&](const doc::Feature& f, std::size_t index, int depth, bool hasChildren) {
        if (!filter.empty() && f.name.find(filter) == std::string::npos) return false;
        RowStyle style;
        style.depth = depth;
        style.caret = hasChildren;
        style.open = app.shell.expanded.count(f.id) > 0;
        style.icon = FeatureIcon(f);
        style.badge = OperationBadge(f, firstSolid);
        style.selected = session.selectedFeature == f.id || (session.mode == EditMode::Sketch && session.activeSketch == f.id);
        style.muted = !d.IsActive(index) || f.suppressed;
        style.meta = FeatureMeta(f, d);
        if (f.status.state == doc::FeatureState::Error) style.statusIcon = "status-error";
        if (f.status.state == doc::FeatureState::Warning) style.statusIcon = "status-warning";
        style.statusText = Tr(f.status.message);
        // A sketch whose projections broke (in the assembly too, where the
        // part itself may have rebuilt fine): the "!" offers to restore it.
        const auto* sketchFeature = dynamic_cast<const doc::SketchFeature*>(&f);
        const bool repairable = sketchFeature && (!sketchFeature->projections.empty() || !sketchFeature->contextProjections.empty());
        if (sketchFeature && f.status.state == doc::FeatureState::Ok && sketchFeature->HasBrokenProjections()) {
            style.statusIcon = "status-warning";
            style.statusText = Tr("Проекция потеряла своё ребро или не сходится с эскизом после изменений выше по дереву");
        }
        style.hideable = Hideable(session, f);
        style.hidden = f.hidden;

        ImGui::PushID(static_cast<int>(f.id.value));
        if (app.shell.renaming == f.id) {
            // Inline rename: Enter or clicking away applies, Esc cancels.
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ui.S(36) + ui.S(14) * static_cast<float>(std::max(0, depth - 1)));
            ui::TextField(ui, "##rename", app.shell.renameText, rowW - ui.S(48), nullptr, app.shell.renameFocus);
#if defined(__ANDROID__)
            if (ImGui::IsItemActive()) {
                mobile::RevealImeField(app, ImGui::GetItemRectMin().y, ImGui::GetItemRectMax().y);
            }
            ObserveImeItem(app, f, "field");
#endif
            app.shell.renameFocus = false;
            const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape);
            if (escape) {
                app.shell.renaming = {};
            } else if (ImGui::IsItemDeactivated() || ui::EnterPressed()) {
                const ObjectId id = f.id;
                const std::string name = app.shell.renameText;
                app.shell.renaming = {};
                app.Later([&session, id, name] {
                    const doc::Feature* current = session.doc.Find(id);
                    if (!current || name.empty() || name == current->name) return;
                    auto edited = current->Clone();
                    edited->name = name;
                    session.Execute(doc::ReplaceFeature(std::move(edited), Tr("Переименование")));
                });
            }
            ImGui::Dummy({0, ui.S(2)});
            ImGui::PopID();
            return true;
        }
        const RowResult r = Row(app, "##feature", f.name, style, rowW);
#if defined(__ANDROID__)
        ObserveImeItem(app, f, "tree");
#endif
        ContextMenu(app, session, f, index);
        // Rows accept the dragged end-of-part marker.
        if (ImGui::BeginDragDropTarget()) {
            if (ImGui::AcceptDragDropPayload(kMarkerPayload)) app.Later([&session, index] { session.Execute(doc::SetEndMarker(session.doc, index + 1)); });
            ImGui::EndDragDropTarget();
        }
        if (r.caretClicked) {
            if (style.open) app.shell.expanded.erase(f.id);
            else app.shell.expanded.insert(f.id);
        }
        if (r.clicked) session.selectedFeature = f.id;
        if (r.statusClicked && repairable) {
            session.selectedFeature = f.id;
            ImGui::OpenPopup(kSketchRepairPopup);
        }
        if (repairable) SketchRepairMenu(app, session, f.id);
        if (r.eyeClicked) {
            const ObjectId id = f.id;
            app.Later([&session, id] { ToggleHidden(session, id); });
        }
        if (r.doubleClicked && !r.eyeClicked) {
            const ObjectId id = f.id;
            app.Later([&app, &session, id] { EditFeature(app, session, id); });
        }
        if (r.hovered && ImGui::IsKeyPressed(ImGuiKey_F2)) {
            app.shell.renaming = f.id;
            app.shell.renameText = f.name;
            app.shell.renameFocus = true;
        }
        ImGui::PopID();
        return style.open;
    };

    const auto marker = [&] {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ui.S(22);
        ImGui::InvisibleButton("##end-marker", {rowW, h});
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool hovered = ImGui::IsItemHovered();
        const float x0 = p.x + ui.S(28);
        const char* label = Tr("Конец детали");
        const float lw = ui.fonts.medium->CalcTextSizeA(ui.S(11), FLT_MAX, 0, label).x;
        const float lineEnd = p.x + rowW - lw - ui.S(16);
        dl->AddRectFilled({x0, p.y + h / 2 - ui.S(1)}, {lineEnd, p.y + h / 2 + ui.S(1)}, ui::ToU32(c.accent), ui.S(1));
        dl->AddText(ui.fonts.medium, ui.S(11), {lineEnd + ui.S(8), p.y + (h - ui.S(11)) / 2 - ui.S(1)}, ui::ToU32(c.accent), label);
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
            ui::ItemTooltip(ui, Tr("Перетащите, чтобы временно откатить деталь до нужной операции"));
        }
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
            ImGui::SetDragDropPayload(kMarkerPayload, nullptr, 0);
            ImGui::EndDragDropSource();
        }
        // Dropping on the marker itself or above the first feature: the very start.
        if (ImGui::BeginDragDropTarget()) {
            ImGui::AcceptDragDropPayload(kMarkerPayload);
            ImGui::EndDragDropTarget();
        }
    };

    if (app.shell.treeKind != ShellState::TreeKind::All) {
        // One kind: a flat list, nested sketches included, no end marker.
        for (std::size_t i = 0; i < d.FeatureCount(); ++i)
            if (const doc::Feature& f = *d.Features()[i]; OfKind(f, app.shell.treeKind)) draw(f, i, 1, false);
    } else {
        if (d.EndMarker() == 0) marker();
        for (std::size_t i = 0; i < d.FeatureCount(); ++i) {
            const doc::Feature& f = *d.Features()[i];
            const auto consumer = consumedBy.find(f.id);
            const bool nested = consumer != consumedBy.end() && d.IndexOf(consumer->second) > static_cast<int>(i);
            if (!nested) {
                // Children: sketches this operation consumes.
                std::vector<std::size_t> children;
                for (std::size_t j = 0; j < d.FeatureCount(); ++j) {
                    const auto it = consumedBy.find(d.Features()[j]->id);
                    if (it != consumedBy.end() && it->second == f.id && j < i) children.push_back(j);
                }
                const bool open = draw(f, i, 1, !children.empty());
                if (open)
                    for (std::size_t j : children) draw(*d.Features()[j], j, 2, false);
            }
            if (i + 1 == d.EndMarker()) marker();
        }
    }

    if (d.FeatureCount() == 0) {
        ImGui::Dummy({0, ui.S(10)});
        ui::FontScope font(ui.fonts.bodySmall);
        ImGui::SetCursorPosX(ui.S(20));
        ImGui::PushTextWrapPos(width - ui.S(20));
        ImGui::TextColored(ui::ToVec4(c.textMuted), "%s",
                           app.shell.mobile.phone
                               ? Tr("Деталь пустая. Нажмите «Начать эскиз» в блоке инструментов и выберите плоскость — с этого начинается любая деталь.")
                               : Tr("Деталь пустая. Нажмите «Начать эскиз» на ленте (S) и выберите плоскость — с этого начинается любая деталь."));
        ImGui::PopTextWrapPos();
    }
    ImGui::PopStyleVar();
    ImGui::EndGroup();
    // An imported body chosen in the tree: where it came from, «Обновить из файла».
    if (session.selectedFeature) DrawImportProperties(app, session, session.selectedFeature, width);
}

// --- assembly -------------------------------------------------------------------

const char* ConstraintIcon(assembly::ConstraintType type) {
    switch (type) {
        case assembly::ConstraintType::Mate:     return "a-mate";
        case assembly::ConstraintType::Insert:   return "a-insert";
        case assembly::ConstraintType::Angle:    return "a-angle";
        case assembly::ConstraintType::Tangent:  return "a-tangent";
        case assembly::ConstraintType::AxisMate: return "a-axis";
        case assembly::ConstraintType::Rotational:  return "j-rotational";
        case assembly::ConstraintType::Slider:      return "j-slider";
        case assembly::ConstraintType::Cylindrical: return "j-cylindrical";
        case assembly::ConstraintType::Planar:      return "j-planar";
        case assembly::ConstraintType::Ball:        return "j-ball";
        case assembly::ConstraintType::Rigid:       return "j-rigid";
        case assembly::ConstraintType::Symmetry:    return "a-symmetry";
        case assembly::ConstraintType::Gear:        return "a-gear";
        case assembly::ConstraintType::Screw:       return "a-screw";
    }
    return "a-mate";
}

void DrawAssemblyTree(AppContext& app, Session& session, float width) {
    ui::Ui& ui = app.ui;
    const ui::ThemeColors& c = ui.C();
    AssemblyState& st = *session.assembly;
    assembly::Assembly& a = st.assembly;
    // A constraint or a new part being made: its panel on top, the tree under
    // it to pick origin planes and work geometry from (as Inventor's browser).
    const bool picking = st.creating.active || st.newPart.active;
    // A constraint has its own tab (LeftTab::Mate); the tree stays to pick planes from.
    if (st.newPart.active) DrawCreatePartPanel(app, session, width);
    app.shell.hoveredElement = {};
    // Origin planes, axes and centre, then work planes, axes and points of a
    // component (or of the assembly itself), as rows under it.
    const auto elementRows = [&](ObjectId owner, int depth, float rowWidth) {
        const std::vector<kernel::AssemblyModel::NamedElement> elements = st.geometry.ElementsOf(owner);
        for (const kernel::AssemblyModel::NamedElement& e : elements) {
            RowStyle es;
            es.depth = depth;
            es.icon = e.kind == assembly::GeometryKind::Plane ? "tree-plane"
                      : e.kind == assembly::GeometryKind::Axis ? "tree-axis"
                                                               : "tree-point";
            const std::string name = doc::origin::IsOriginElement(e.id) ? std::string(Tr(e.name)) : e.name;
            ImGui::PushID(static_cast<int>(e.id.value));
            const RowResult er = Row(app, "##element", name, es, rowWidth);
            if (er.hovered) app.shell.hoveredElement = {owner, e.id};
            if (er.clicked) {
                const ObjectId element = e.id;
                if (picking) app.Later([&app, &session, owner, element] { TakeElementPick(app, session, owner, element); });
            }
            ImGui::PopID();
        }
    };
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ui.S(40);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddText(ui.fonts.strong, ui.S(13), {p.x + ui.S(14), p.y + (h - ui.S(13)) / 2 - ui.S(1)}, ui::ToU32(c.text),
                    Tr("Дерево сборки"));
        dl->AddLine({p.x, p.y + h - 1}, {p.x + width, p.y + h - 1}, ui::ToU32(c.dividerSoft));
        ImGui::Dummy({width, h});
    }
    const float rowW = width - ui.S(12);
    ImGui::SetCursorPosX(ui.S(6));
    ImGui::BeginGroup();
    // Rows packed close: the tree of a long part fits without scrolling.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, ui.S(1)});
    ImGui::Dummy({0, ui.S(4)});
    app.shell.hoveredTreeItem = {};
    {
        RowStyle style;
        style.icon = "tree-assembly";
        if (Row(app, "##assembly", session.Title(), style, rowW).clicked) st.selected = {};
    }
    // The assembly's own origin: planes to tie the first parts to.
    {
        RowStyle style;
        style.depth = 1;
        style.caret = true;
        style.open = app.shell.elementsOpen.contains(assembly::kAssemblyOrigin);
        style.icon = "tree-origin";
        const RowResult r = Row(app, "##asm-origin", Tr("Начало координат"), style, rowW);
        if (r.clicked || r.caretClicked) {
            if (style.open) app.shell.elementsOpen.erase(assembly::kAssemblyOrigin);
            else app.shell.elementsOpen.insert(assembly::kAssemblyOrigin);
        }
        if (style.open) elementRows(assembly::kAssemblyOrigin, 2, rowW);
    }

    // Components, each with the constraints that tie it.
    for (const assembly::Component& comp : a.components) {
        const ObjectId id = comp.id;
        if (a.PatternOfInstance(id)) continue;   // listed under its pattern
        RowStyle style;
        style.depth = 1;
        style.icon = "tree-component";
        style.selected = st.selected == id;
        style.muted = !comp.visible;
        style.hideable = true;
        style.hidden = !comp.visible;
        style.caret = true;   // its origin and work geometry, its constraints
        style.open = app.shell.expanded.contains(id);
        if (const std::string problem = st.geometry.ProblemOf(id); !problem.empty()) {
            style.statusIcon = "status-error";
            style.statusText = Tr(problem);
        } else if (comp.follower) {
            // Inventor's adaptivity mark: seen at a glance, a click offers to untick it.
            style.meta = Tr("по соседям");
            style.statusIcon = "ui-adaptive";
            style.statusColor = ui.C().accent;
            style.statusText = Tr("Адаптивна: нарисована по другим деталям этой сборки и следует за ними, зависимости её не двигают. "
                                  "Щелчок — снять адаптивность");
        } else if (comp.grounded) {
            // A lock at the right, as Inventor's pin: seen at a glance, a click frees it.
            style.statusIcon = "ui-lock";
            style.statusColor = ui.C().accent;
            style.statusText = Tr("Закреплён: зависимости и перетаскивание его не двигают. Щелчок по замку — освободить");
        } else if (const auto f = st.freedom.find(id); f != st.freedom.end()) {
            // Remaining degrees of freedom, as Inventor shows them.
            style.meta = f->second.Total() == 0 ? std::string(Tr("определён")) : Trf("{} ст.св.", f->second.Total());
            style.statusText = Trf("Свободы: перемещений {}, вращений {}", f->second.translations, f->second.rotations);
        }
        ImGui::PushID(static_cast<int>(id.value));
        const RowResult r = Row(app, "##comp", comp.name, style, rowW);
        if (r.hovered) app.shell.hoveredTreeItem = id;
        if (r.caretClicked) {
            if (style.open) app.shell.expanded.erase(id);
            else app.shell.expanded.insert(id);
        }
        if (r.clicked) st.selected = id;
        if (r.eyeClicked)
            app.Later([&st, id] {
                if (assembly::Component* cc = st.assembly.FindComponent(id)) {
                    st.Checkpoint(cc->visible ? N_("Скрыть") : N_("Показать"));
                    cc->visible = !cc->visible;
                    st.assembly.Touch();
                }
            });
        if (r.doubleClicked && !picking && !r.eyeClicked) app.Later([&app, &session, id] { EditInPlace(app, session, id); });
        // The adaptivity mark: asks before it is unticked.
        const auto dropAdaptivity = [&app, &session, id] {
            app.Later([&app, &session, id] {
                std::string why;
                if (session.assembly->DropAdaptivity(session.path, id, session.ContextName(), &why))
                    app.notes.Success(Tr("Адаптивность снята: деталь больше не следует за другими"));
                else if (!why.empty())
                    app.notes.Info(Tr(why));
            });
        };
        if (r.statusClicked && comp.follower && st.geometry.ProblemOf(id).empty()) {
            st.selected = id;
            ImGui::OpenPopup("##drop-adaptive");
        } else if (r.statusClicked && comp.grounded && st.geometry.ProblemOf(id).empty()) {   // the lock of a grounded part: frees it
            st.selected = id;
            app.Later([&app] { ToggleGrounded(app); });
        } else if (r.statusClicked) {   // the red mark of a part whose file is gone or broken: how to fix it
            st.selected = id;
            ImGui::OpenPopup("##fix-part");
        }
        {
            ui::MenuStyle menu(ui);
            if (ImGui::BeginPopup("##drop-adaptive")) {
                ui::MenuItem(ui, Tr("Снять адаптивность?"), nullptr, "ui-adaptive", false, false);
                // What it costs, said before it is chosen.
                ImGui::PushStyleColor(ImGuiCol_Text, ui::ToVec4(ui.C().textMuted));
                ImGui::TextUnformatted(Tr("Деталь перестанет следовать за другими: её эскизы останутся как сейчас"));
                ImGui::PopStyleColor();
                ImGui::Separator();
                if (ui::MenuItem(ui, Tr("Снять"), nullptr, "ui-check")) dropAdaptivity();
                if (ui::MenuItem(ui, Tr("Отмена"), nullptr, "ui-close")) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
        {
            ui::MenuStyle menu(ui);
            if (ImGui::BeginPopup("##fix-part")) {
                const std::string problem = st.geometry.ProblemOf(id);
                if (!problem.empty()) {
                    // The file's name, not its whole path: the menu stays narrow.
                    const std::filesystem::path file = assembly::ResolvePartPath(session.path, comp.path);
                    const std::string line = problem.rfind("Файл не найден", 0) == 0 ? Trf("Не найден файл {}", ToUtf8(file.filename()))
                                                                                     : Tr(problem);
                    ui::MenuItem(ui, line.c_str(), nullptr, "status-error", false, false);
                }
                if (ui::MenuItem(ui, Tr("Указать файл детали…"), nullptr, "ui-open")) {
                    const auto file = platform::ShowOpenDialog(Tr("Файл детали"), {{Tr("Деталь BreezeCAD"), "*.bzc"}},
                                                               session.path.empty() ? platform::DocumentsDir() : session.path.parent_path());
                    if (file) app.Later([&app, &session, id, f = *file] { ReplacePart(app, session, id, f); });
                }
                if (ui::MenuItem(ui, Tr("Найти все в папке…"), nullptr, "ui-folder")) {
                    const auto folder = platform::ShowFolderDialog(Tr("Папка с деталями"), session.path.empty() ? platform::DocumentsDir()
                                                                                                                 : session.path.parent_path());
                    if (folder)
                        app.Later([&app, &session, f = *folder] {
                            const int found = FindMissingParts(app, session, f);
                            if (found > 0) app.notes.Success(Trf("Найдено деталей: {}", found));
                            else app.notes.Error(Tr("В этой папке нет деталей с такими именами"));
                        });
                }
                ImGui::Separator();
                if (ui::MenuItem(ui, Tr("Удалить из сборки"), "Del", "ui-trash")) app.Later([&app, &session] { AssemblyDelete(app, session); });
                ImGui::EndPopup();
            }
        }
        {
            ui::MenuStyle menu(ui);
            if (ImGui::BeginPopupContextItem("##comp-menu")) {
                st.selected = id;
                if (ui::MenuItem(ui, Tr("Править на месте"), nullptr, "edit-in-place"))
                    app.Later([&app, &session, id] { EditInPlace(app, session, id); });
                if (ui::MenuItem(ui, Tr("Свойства детали"), nullptr, "ui-sliders")) app.shell.leftTab = LeftTab::Properties;
                if (ui::MenuItem(ui, Tr("Открыть в отдельной вкладке"), nullptr, "ui-open")) {
                    const std::filesystem::path file = assembly::ResolvePartPath(session.path, comp.path);
                    app.Later([&app, file] { OpenDocument(app, file); });
                }
                if (ui::MenuItem(ui, Tr("Открыть в папке"), nullptr, "ui-folder")) {
                    const std::filesystem::path file = assembly::ResolvePartPath(session.path, comp.path);
                    if (!platform::ShowInFolder(file)) app.notes.Error(Tr("Не удалось открыть папку"));
                }
                if (ui::MenuItem(ui, comp.grounded ? Tr("Освободить") : Tr("Закрепить"), nullptr, "ui-lock"))
                    app.Later([&app] { ToggleGrounded(app); });
                if (comp.follower && ui::MenuItem(ui, Tr("Снять адаптивность"), nullptr, "ui-adaptive")) dropAdaptivity();
                if (ui::MenuItem(ui, comp.visible ? Tr("Скрыть") : Tr("Показать"), nullptr, comp.visible ? "ui-eye-off" : "ui-eye"))
                    app.Later([&st, id] {
                        if (assembly::Component* cc = st.assembly.FindComponent(id)) {
                            st.Checkpoint(cc->visible ? N_("Скрыть") : N_("Показать"));
                            cc->visible = !cc->visible;
                            st.assembly.Touch();
                        }
                    });
                ImGui::Separator();
                if (ui::MenuItem(ui, Tr("Удалить"), "Del", "ui-trash")) app.Later([&app, &session] { AssemblyDelete(app, session); });
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
        if (!style.open) continue;
        const auto constraints = a.ConstraintsOf(id);   // only when shown: a scan of all constraints
        {
            RowStyle os;
            os.depth = 2;
            os.caret = true;
            os.open = app.shell.elementsOpen.contains(id);
            os.icon = "tree-origin";
            ImGui::PushID(static_cast<int>(id.value));
            const RowResult orow = Row(app, "##comp-origin", Tr("Начало координат и рабочая геометрия"), os, rowW);
            if (orow.clicked || orow.caretClicked) {
                if (os.open) app.shell.elementsOpen.erase(id);
                else app.shell.elementsOpen.insert(id);
            }
            if (os.open) elementRows(id, 3, rowW);
            ImGui::PopID();
        }
        for (const assembly::Constraint* con : constraints) {
            RowStyle cs;
            cs.depth = 2;
            cs.icon = ConstraintIcon(con->type);
            cs.selected = st.selected == con->id;
            cs.muted = con->suppressed;
            const ObjectId other = con->first.component == id ? con->second.component : con->first.component;
            if (const assembly::Component* o = a.FindComponent(other)) cs.meta = o->name;
            ImGui::PushID(static_cast<int>(con->id.value));
            const RowResult rc = Row(app, "##in-comp", con->name, cs, rowW);
            if (rc.clicked) {
                const ObjectId cid = con->id;
                if (st.creating.active && assembly::IsTransmission(st.creating.constraint.type))
                    app.Later([&app, &session, cid] { TakeJointPick(app, session, cid); });
                else st.selected = cid;
            }
            // As in Inventor: a double click opens the constraint to edit (its value, offset, flip).
            if (rc.doubleClicked && !st.creating.active) {
                st.selected = con->id;
                app.shell.leftTab = LeftTab::Properties;
            }
            ImGui::PopID();
        }
    }

    // Component patterns: one row each, the instances under it.
    for (const assembly::ComponentPattern& pat : a.patterns) {
        const ObjectId id = pat.id;
        RowStyle style;
        style.depth = 1;
        style.icon = pat.kind == assembly::PatternKind::Circular ? "tree-pattern-circular" : "tree-pattern-rect";
        style.selected = st.selected == id;
        style.meta = Trf("{} шт.", pat.instances.size() + 1);
        style.caret = !pat.instances.empty();
        style.open = app.shell.expanded.contains(id);
        ImGui::PushID(static_cast<int>(id.value));
        const RowResult r = Row(app, "##pattern", pat.name, style, rowW);
        if (r.caretClicked) {
            if (style.open) app.shell.expanded.erase(id);
            else app.shell.expanded.insert(id);
        }
        if (r.clicked) st.selected = id;
        {
            ui::MenuStyle menu(ui);
            if (ImGui::BeginPopupContextItem("##pattern-menu")) {
                st.selected = id;
                if (ui::MenuItem(ui, Tr("Удалить массив"), "Del", "ui-trash"))
                    app.Later([&app, &session] { AssemblyDelete(app, session); });
                ImGui::EndPopup();
            }
        }
        if (style.open)
            for (std::size_t i = 0; i < pat.instances.size(); ++i)
                for (ObjectId cid : pat.instances[i]) {
                    const assembly::Component* comp = a.FindComponent(cid);
                    if (!comp) continue;
                    RowStyle cs;
                    cs.depth = 2;
                    cs.icon = "tree-component";
                    cs.selected = st.selected == cid;
                    cs.muted = !comp->visible;
                    cs.meta = Trf("№ {}", i + 2);
                    ImGui::PushID(static_cast<int>(cid.value));
                    const RowResult rr = Row(app, "##instance", comp->name, cs, rowW);
                    if (rr.hovered) app.shell.hoveredTreeItem = cid;
                    if (rr.clicked) st.selected = cid;
                    ImGui::PopID();
                }
        ImGui::PopID();
    }

    // All constraints.
    if (!a.constraints.empty()) {
        ImGui::Dummy({0, ui.S(6)});
        ui::FieldLabel(ui, Tr("Зависимости"));
        for (assembly::Constraint& con : a.constraints) {
            RowStyle style;
            style.depth = 1;
            style.icon = ConstraintIcon(con.type);
            style.selected = st.selected == con.id;
            style.muted = con.suppressed;
            switch (con.state) {
                case assembly::ConstraintState::Failed:
                    style.statusIcon = "status-error";
                    style.statusText = Tr("Не выполняется: противоречит другим зависимостям или геометрии");
                    break;
                case assembly::ConstraintState::Redundant:
                    style.statusIcon = "status-warning";
                    style.statusText = Tr("Лишняя: то же уже задано другими зависимостями");
                    break;
                default: break;
            }
            ImGui::PushID(static_cast<int>(con.id.value));
            const RowResult r = Row(app, "##con", con.name, style, rowW);
            if (r.clicked) {
                const ObjectId cid = con.id;
                if (st.creating.active && assembly::IsTransmission(st.creating.constraint.type))
                    app.Later([&app, &session, cid] { TakeJointPick(app, session, cid); });
                else st.selected = cid;
            }
            if (r.doubleClicked && !st.creating.active) {   // as in Inventor: open it to edit
                st.selected = con.id;
                app.shell.leftTab = LeftTab::Properties;
            }
            {
                ui::MenuStyle menu(ui);
                if (ImGui::BeginPopupContextItem("##con-menu")) {
                    st.selected = con.id;
                    const ObjectId cid = con.id;
                    if (ui::MenuItem(ui, con.suppressed ? Tr("Включить") : Tr("Подавить"), nullptr,
                                     con.suppressed ? "ui-eye" : "ui-eye-off"))
                        app.Later([&st, cid] {
                            if (assembly::Constraint* cc = st.assembly.FindConstraint(cid)) {
                                st.Checkpoint(cc->suppressed ? N_("Включить") : N_("Подавить"));
                                cc->suppressed = !cc->suppressed;
                                st.assembly.Touch();
                            }
                        });
                    // Inventor's "Переопределить": its geometry picked again.
                    if (!assembly::IsTransmission(con.type) && ui::MenuItem(ui, Tr("Переопределить"), nullptr, "ui-edit"))
                        app.Later([&app, cid] { StartRedefine(app, cid); });
                    ImGui::Separator();
                    if (ui::MenuItem(ui, Tr("Удалить"), "Del", "ui-trash")) app.Later([&app, &session] { AssemblyDelete(app, session); });
                    ImGui::EndPopup();
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::PopStyleVar();
    ImGui::EndGroup();
}

// Tree icon of a feature, also used by panels that list features.
const char* FeatureIcon(const doc::Feature& f) {
    if (dynamic_cast<const doc::SketchFeature*>(&f)) return "tree-sketch";
    if (dynamic_cast<const doc::ExtrudeFeature*>(&f)) return "tree-extrude";
    if (dynamic_cast<const doc::RevolveFeature*>(&f)) return "tree-revolve";
    if (dynamic_cast<const doc::FilletFeature*>(&f)) return "tree-fillet";
    if (dynamic_cast<const doc::ChamferFeature*>(&f)) return "tree-chamfer";
    if (dynamic_cast<const doc::HoleFeature*>(&f)) return "tree-hole";
    if (dynamic_cast<const doc::WorkPlaneFeature*>(&f)) return "tree-plane";
    if (dynamic_cast<const doc::WorkAxisFeature*>(&f)) return "tree-axis";
    if (dynamic_cast<const doc::WorkPointFeature*>(&f)) return "tree-point";
    if (const auto* p = dynamic_cast<const doc::PatternFeature*>(&f))
        return p->kind == doc::PatternKind::Circular ? "tree-pattern-circular" : "tree-pattern-rect";
    if (dynamic_cast<const doc::MirrorFeature*>(&f)) return "tree-mirror";
    if (dynamic_cast<const doc::LoftFeature*>(&f)) return "tree-loft";
    if (dynamic_cast<const doc::SurfaceExtrudeFeature*>(&f)) return "surface-extrude";
    if (dynamic_cast<const doc::SurfaceThickenFeature*>(&f)) return "surface-thicken";
    if (dynamic_cast<const doc::SurfaceLoftFeature*>(&f)) return "surface-loft";
    if (dynamic_cast<const doc::SurfaceFillFeature*>(&f)) return "surface-fill";
    if (dynamic_cast<const doc::SurfaceSewFeature*>(&f)) return "surface-sew";
    if (dynamic_cast<const doc::SurfaceTrimFeature*>(&f)) return "surface-trim";
    if (dynamic_cast<const doc::SweepFeature*>(&f)) return "tree-sweep";
    if (dynamic_cast<const doc::CoilFeature*>(&f)) return "tree-coil";
    if (dynamic_cast<const doc::ThreadFeature*>(&f)) return "tree-thread";
    if (dynamic_cast<const doc::SectionFeature*>(&f)) return "tree-cut-section";
    if (dynamic_cast<const doc::ShellFeature*>(&f)) return "tree-shell";
    if (dynamic_cast<const doc::SheetMetalFeature*>(&f)) return "tree-sheet";
    if (dynamic_cast<const doc::FlangeFeature*>(&f)) return "tree-flange";
    if (dynamic_cast<const doc::SheetCutFeature*>(&f)) return "tree-sheet-cut";
    if (const auto* imp = dynamic_cast<const doc::ImportFeature*>(&f)) return imp->kind == doc::ImportKind::Mesh ? "tree-mesh" : "tree-import";
    return "tree-unknown";
}

} // namespace bz::app
