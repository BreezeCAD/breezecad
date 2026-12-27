#include "app/features/ModelProjectionEditor.h"

#include "app/viewport/ViewPrompt.h"
#include "app/sketch/SketchOverlay.h"
#include "core/I18n.h"
#include "document/Commands.h"
#include "ui/Widgets.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace bz::app {
namespace {

ModelProjectionTarget OnPlane(ObjectId id, const Frame& frame) {
    return {{}, {id, frame, false, {}}};
}

bool SameTarget(const ModelProjectionTarget& a, const ModelProjectionTarget& b) {
    if (a.sketch || b.sketch) return a.sketch == b.sketch;
    return a.placement.support == b.placement.support && a.placement.onFace == b.placement.onFace &&
           (!a.placement.onFace || a.placement.face == b.placement.face);
}

struct TargetChoice {
    ModelProjectionTarget target;
    std::string label;
};

std::vector<TargetChoice> Targets(const Session& session, const std::optional<doc::SketchPlacement>& face) {
    std::vector<TargetChoice> out;
    for (const auto& [id, label] : std::array<std::pair<ObjectId, const char*>, 3>{{
             {doc::origin::kPlaneXY, "XY"}, {doc::origin::kPlaneXZ, "XZ"}, {doc::origin::kPlaneYZ, "YZ"}}})
        out.push_back({OnPlane(id, *doc::origin::PlaneFrame(id)), Trf("Новый эскиз: {}", label)});
    for (std::size_t i = 0; i < session.doc.EndMarker(); ++i) {
        const auto& f = *session.doc.Features()[i];
        if (f.suppressed) continue;
        if (const auto* wp = dynamic_cast<const doc::WorkPlaneFeature*>(&f); wp && wp->frame)
            out.push_back({OnPlane(f.id, *wp->frame), Trf("Новый эскиз: {}", f.name)});
        if (const auto* sk = dynamic_cast<const doc::SketchFeature*>(&f); sk && i > 0)
            out.push_back({{f.id, sk->placement}, Trf("В эскиз: {}", f.name)});
    }
    if (face) out.push_back({{{}, *face}, Tr("Новый эскиз: выбранная плоская грань")});
    return out;
}

void Caption(ui::Ui& ui, const std::string& text, Color color, float width) {
    ui::FontScope font(ui.fonts.caption);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::ToVec4(color));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

void DrawCurve(AppContext& app, ImDrawList* dl, const SketchView& view, const kernel::ProjectedCurve& curve, Color tone,
               float width, bool dashed) {
    using Kind = kernel::ProjectedCurve::Kind;
    const auto line = [&](Vec2 a, Vec2 b) {
        DrawSketchSegment(app.ui, dl, view, a, b, tone, width, dashed);
    };
    switch (curve.kind) {
        case Kind::Line: line(curve.start, curve.end); break;
        case Kind::Circle:
            DrawSketchArc(app.ui, dl, view, curve.centre, curve.radius, 0, 2 * kPi, tone, width, dashed);
            break;
        case Kind::Arc: {
            const Vec2 p = curve.start - curve.centre, q = curve.end - curve.centre;
            const double a = std::atan2(p.y, p.x);
            double b = std::atan2(q.y, q.x);
            while (b <= a) b += 2 * kPi;
            DrawSketchArc(app.ui, dl, view, curve.centre, curve.radius, a, b, tone, width, dashed);
            break;
        }
        case Kind::Ellipse: {
            const Vec2 a = curve.start - curve.centre, b = curve.end - curve.centre;
            Vec2 prev = curve.start;
            for (int i = 1; i <= 96; ++i) {
                const double t = 2 * kPi * i / 96;
                const Vec2 next = curve.centre + a * std::cos(t) + b * std::sin(t);
                line(prev, next);
                prev = next;
            }
            break;
        }
        case Kind::Spline:
            for (std::size_t i = 1; i < curve.points.size(); ++i) line(curve.points[i - 1], curve.points[i]);
            break;
    }
}

} // namespace

void ModelProjectionEditor::Start(AppContext& app, Session& session) {
    if (session.mode != EditMode::Model || session.assembly || session.drawing) return;
    ClearPicks();
    myOpen = true;
    myOwner = &session;
    myDocumentRevision = session.doc.Revision();
    myLinked = true;
    myHoles = false;
    myFaceTarget.reset();
    myTarget = OnPlane(doc::origin::kPlaneXY, *doc::origin::PlaneFrame(doc::origin::kPlaneXY));
    bool explicitTarget = true;
    if (const auto frame = doc::origin::PlaneFrame(session.selectedFeature)) myTarget = OnPlane(session.selectedFeature, *frame);
    else if (const auto* wp = session.doc.FindAs<doc::WorkPlaneFeature>(session.selectedFeature); wp && wp->frame && !wp->suppressed)
        myTarget = OnPlane(wp->id, *wp->frame);
    else if (const auto* sk = session.doc.FindAs<doc::SketchFeature>(session.selectedFeature); sk && !sk->suppressed && session.doc.IndexOf(sk->id) > 0)
        myTarget = {sk->id, sk->placement};
    else explicitTarget = false;
    if (session.selectedFaces.size() == 1) {
        const render::SelectedFace& face = session.selectedFaces.front();
        if (auto frame = app.viewport.PlaneOfFace(face)) {
            myFaceTarget = doc::SketchPlacement{face.body, *frame, true, {frame->normal, face.face.point}};
            if (!explicitTarget) myTarget = {{}, *myFaceTarget};
        }
    }
    app.shell.measuring = false;
    myTargetChanged = true;
}

bool ModelProjectionEditor::Ready(Session& session) const {
    return myOpen && !mySelected.empty() && !session.Rebuilding() && myDocumentRevision == session.doc.Revision();
}

std::string ModelProjectionEditor::Hint() const {
    return Tr("Выберите ребро или плоскую грань: наведение показывает проекцию, щелчок добавляет её. Enter — готово, Esc — отмена");
}

void ModelProjectionEditor::ClearHover() {
    myLastPixel.reset();
    myHot.clear();
    myHotCurves.clear();
    myProblem.clear();
}

void ModelProjectionEditor::ClearPicks() {
    mySelected.clear();
    mySelectedCurves.clear();
    myBatches.clear();
    ClearHover();
}

void ModelProjectionEditor::Drop(AppContext& app) {
    myOpen = false;
    myOwner = nullptr;
    ClearPicks();
    myFaceTarget.reset();
    app.viewport.EndPickingOriginal();
}

bool ModelProjectionEditor::StepBack(AppContext&, Session&) {
    if (myBatches.empty()) return false;
    const std::size_t n = mySelected.size() - myBatches.back();
    mySelected.resize(n);
    mySelectedCurves.resize(n);
    myBatches.pop_back();
    return true;
}

void ModelProjectionEditor::Done(AppContext& app, Session& session) {
    if (!Ready(session)) {
        app.notes.Info(Tr("Выберите рёбра или дождитесь перестроения модели"));
        return;
    }
    auto draft = BuildModelProjection(session.doc, session.model, myTarget, mySelected, myLinked);
    if (!draft) {
        app.notes.Error(Tr(draft.GetError().message));
        return;
    }
    const ObjectId id = (*draft)->id;
    (*draft)->ReserveIds(session.doc.Ids());
    if (myTarget.sketch) session.Execute(doc::ReplaceFeature(std::move(*draft), Tr("Проецирование")));
    else session.Execute(doc::AddFeature(std::move(*draft), session.doc.EndMarker()));
    session.selectedFeature = id;
    Drop(app);
    app.notes.Success(Tr("Проекция записана в эскиз"));
}

void ModelProjectionEditor::DrawPanel(AppContext& app, Session& session) {
    ui::Ui& ui = app.ui;
    const auto& c = ui.C();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool phone = app.shell.mobile.phone;
    if (!phone) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ui.S(48);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ui.icons.Draw(dl, Icon(), {p.x + ui.S(14), p.y + (h - ui.S(24)) / 2}, ui.S(24), {1, 1, 1, 1});
        ui::FittedText(dl, ui.fonts.title, ui.S(14), {p.x + ui.S(48), p.y + (h - ui.S(14)) / 2 - ui.S(1)},
                       p.x + width - ui.S(40), ui::ToU32(c.text), Title());
        ImGui::SetCursorScreenPos({p.x + width - ui.S(38), p.y + ui.S(9)});
        if (ui::IconButton(ui, "##close-model-projection", "ui-close", 30, 14, Tr("Отмена (Esc)")))
            app.Later([&app, &session, this] { Cancel(app, session); });
        ImGui::SetCursorScreenPos({p.x, p.y + h});
        ui::Divider(ui, c.dividerSoft);
    }
    const float footer = phone ? 0.0f : ui.S(62);
    ImGui::BeginChild("##model-projection-body", {width, std::max(ui.S(24), ImGui::GetContentRegionAvail().y - footer)});
    ImGui::SetCursorPos({ui.S(14), ui.S(14)});
    ImGui::BeginGroup();
    const float inner = std::max(ui.S(24), width - ui.S(28));
    ui::FieldLabel(ui, Tr("Куда проецировать"));
    const auto choices = Targets(session, myFaceTarget);
    const auto current = std::ranges::find_if(choices, [&](const TargetChoice& ch) { return SameTarget(ch.target, myTarget); });
    ImGui::BeginDisabled(!mySelected.empty());
    ImGui::SetNextItemWidth(inner);
    if (ImGui::BeginCombo("##qproj-target", current != choices.end() ? current->label.c_str() : Tr("Выберите назначение"))) {
        for (std::size_t i = 0; i < choices.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(choices[i].label.c_str(), SameTarget(choices[i].target, myTarget))) {
                myTarget = choices[i].target;
                myTargetChanged = true;
                ClearHover();
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    const char* modeLabels[]{Tr("Зависимая"), Tr("Независимая")};
    ui::FieldLabel(ui, Tr("Связь с моделью"));
    myLinked = ui::Segmented(ui, "##qproj-mode", modeLabels, myLinked ? 0 : 1, 2, inner) == 0;
    ImGui::EndDisabled();
    Caption(ui, myLinked ? Tr("Следует за исходными рёбрами при перестроении.") : Tr("Обычные редактируемые линии без связи с моделью."),
            c.textMuted, inner);
    ui::FieldLabel(ui, Tr("При выборе грани"));
    const char* contourLabels[]{Tr("Внешний контур"), Tr("С отверстиями")};
    const bool holes = ui::Segmented(ui, "##qproj-holes", contourLabels, myHoles ? 1 : 0, 1, inner) != 0;
    if (holes != myHoles) {
        myHoles = holes;
        ClearHover();
    }
    ImGui::Dummy({0, ui.S(6)});
    Caption(ui, Trf("Выбрано рёбер: {}", mySelected.size()), c.text, inner);
    if (ui::SecondaryButton(ui, "##qproj-clear", Tr("Очистить выбор"), nullptr, {inner, ui.S(34)}, !mySelected.empty())) ClearPicks();
    ImGui::Dummy({0, ui.S(6)});
    Caption(ui, Tr("Наведитесь на ребро или грань, затем щёлкните. Проекция появится в эскизе только после «Готово»."), c.textMuted, inner);
    if (!myProblem.empty()) Caption(ui, Tr(myProblem), c.warning, inner);
    ImGui::EndGroup();
    ImGui::EndChild();
    if (phone) return;
    ui::Divider(ui, c.dividerSoft);
    const float w = std::max(ui.S(30), (width - ui.S(36)) / 2);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos({p.x + ui.S(14), p.y + ui.S(12)});
    if (ui::SecondaryButton(ui, "##qproj-cancel", Tr("Отмена"), nullptr, {w, ui.S(36)}))
        app.Later([&app, &session, this] { Cancel(app, session); });
    ImGui::SameLine(0, ui.S(8));
    if (ui::PrimaryButton(ui, "##qproj-done", Tr("Готово"), "Enter", {w, ui.S(36)}, Ready(session)))
        app.Later([&app, &session, this] { Done(app, session); });
}

void ModelProjectionEditor::DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) {
    if (myDocumentRevision != session.doc.Revision()) {
        // The source changed while the panel was open: never reuse stale picks.
        ClearPicks();
        myDocumentRevision = session.doc.Revision();
        myFaceTarget.reset();
        if (!myTarget.sketch && myTarget.placement.onFace) {
            myTarget = OnPlane(doc::origin::kPlaneXY, *doc::origin::PlaneFrame(doc::origin::kPlaneXY));
            myTargetChanged = true;
            app.notes.Info(Tr("Грань назначения изменилась или потеряна — выберите назначение заново"));
        } else app.notes.Info(Tr("Модель изменилась — выберите рёбра заново"));
    }
    if (myTargetChanged) {
        // UpdateDocument will show the correct historical prefix next frame.
        myTargetChanged = false;
        app.shell.animateUi = true;
        return;
    }
    auto target = ResolveModelProjectionTarget(session.doc, myTarget);
    if (!target || session.Rebuilding()) {
        if (!target) myProblem = target.GetError().message;
        app.viewport.EndPickingOriginal();
        return;
    }
    app.viewport.BeginPickingOriginal(session.model, target->before, render::PickTarget::EdgesAndFaces);
    if (vf.hovered) {
        const Vec2 pixel = vf.ToLocal(ImGui::GetMousePos());
        // Avoid resolving a face's potentially expensive contour more than
        // once for a stationary cursor and an unchanged camera/model.
        const bool changed = !myLastPixel || *myLastPixel != pixel || myLastView.matrix != vf.projection.matrix ||
                             myLastView.width != vf.projection.width || myLastView.height != vf.projection.height ||
                             myLastModelRevision != session.model.Revision();
        if (changed) {
            ClearHover();
            myLastPixel = pixel;
            myLastView = vf.projection;
            myLastModelRevision = session.model.Revision();
            if (const auto edge = app.viewport.PickEdge(pixel)) myHot.push_back(*edge);
            else if (auto face = app.viewport.PickFaceOutline(pixel, myHoles)) {
                if (!face->problem.empty()) myProblem = std::move(face->problem);
                else if (std::abs(face->normal.Dot(target->placement.frame.normal)) < 1e-6)
                    myProblem = "Грань видна с торца на плоскости проекции — выберите ребро или другую плоскость";
                else myHot = std::move(face->edges);
            }
            if (!myHot.empty()) {
                auto projected = session.model.ProjectEdges(myHot, target->placement.frame, target->before);
                if (projected) myHotCurves = std::move(*projected);
                else myProblem = projected.GetError().message;
            }
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !myHot.empty() && myProblem.empty()) {
            auto proposed = mySelected;
            for (const auto& edge : myHot)
                if (std::ranges::find(proposed, edge) == proposed.end()) proposed.push_back(edge);
            if (proposed.size() == mySelected.size()) app.notes.Info(Tr("Это уже выбрано"));
            else {
                // Validate the full selection before adding it. A rejected
                // contour cannot leave some of its edges in the selection.
                const auto draft = BuildModelProjection(session.doc, session.model, myTarget, proposed, myLinked);
                if (!draft) app.notes.Info(Tr(draft.GetError().message));
                else {
                    myBatches.push_back(proposed.size() - mySelected.size());
                    for (std::size_t i = 0; i < myHot.size(); ++i)
                        if (std::ranges::find(mySelected, myHot[i]) == mySelected.end()) {
                            mySelected.push_back(myHot[i]);
                            mySelectedCurves.push_back(myHotCurves[i]);
                        }
                }
            }
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !myProblem.empty()) {
            app.notes.Info(Tr(myProblem));
        }
    } else ClearHover();
    auto marked = mySelected;
    for (const auto& edge : myHot)
        if (std::ranges::find(marked, edge) == marked.end()) marked.push_back(edge);
    app.viewport.SetMarkedEdges(marked);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const SketchView view{target->placement.frame, vf};
    dl->PushClipRect(vf.min, vf.max, true);
    for (const auto& c : mySelectedCurves) DrawCurve(app, dl, view, c, app.ui.C().sketchProjected, app.ui.S(2), false);
    if (myProblem.empty())
        for (const auto& c : myHotCurves) DrawCurve(app, dl, view, c, app.ui.C().accent, app.ui.S(2.4f), true);
    dl->PopClipRect();
    DrawViewPrompt(app.ui, dl, vf, Tr("Проекция: щёлкните ребро или контур грани"), app.ui.C().text);
}

} // namespace bz::app
