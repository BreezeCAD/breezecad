#include "app/features/SurfaceEditors.h"

#include "app/features/ToolChoice.h"
#include "app/sketch/SketchOverlay.h"
#include "document/ImportFeature.h"
#include "document/Origin.h"
#include "document/SketchFeature.h"
#include "document/SurfaceFeature.h"

#include <algorithm>
#include <array>

namespace bz::app {
namespace {

bool IsSketch(const doc::Feature& f) { return dynamic_cast<const doc::SketchFeature*>(&f) != nullptr; }
bool IsSurfaceSource(const doc::Feature& f) {
    return dynamic_cast<const doc::SurfaceExtrudeFeature*>(&f) ||
           dynamic_cast<const doc::SurfaceLoftFeature*>(&f) ||
           dynamic_cast<const doc::SurfaceFillFeature*>(&f) ||
           dynamic_cast<const doc::SurfaceTrimFeature*>(&f) ||
           dynamic_cast<const doc::ImportFeature*>(&f);
}

/// A checklist used as a single pick (a new tick replaces the old one).
ObjectId ChosenOne(const std::vector<ObjectId>& picked, ObjectId was) {
    const auto added = std::ranges::find_if(picked, [&](ObjectId id) { return id != was; });
    return added == picked.end() ? ObjectId{} : *added;
}

} // namespace

bool SurfaceExtrudeEditor::CanEdit(const doc::Feature& f) const {
    return dynamic_cast<const doc::SurfaceExtrudeFeature*>(&f) != nullptr;
}

std::string SurfaceExtrudeEditor::Hint() const {
    return Tr("Выберите эскиз поверхности, задайте длину и направление. Enter — готово, Esc — отмена");
}

void SurfaceExtrudeEditor::StartNew(AppContext& app, Session& session) {
    ObjectId source = session.mode == EditMode::Sketch ? session.activeSketch : session.selectedFeature;
    if (!session.doc.FindAs<doc::SketchFeature>(source)) {
        source = {};
        for (std::size_t i = session.doc.EndMarker(); i-- > 0;) {
            const auto& candidate = *session.doc.Features()[i];
            if (IsSketch(candidate) && !candidate.suppressed) {
                source = candidate.id;
                break;
            }
        }
    }
    if (!source) {
        app.notes.Info(Tr("Сначала нарисуйте эскиз с одной непрерывной цепочкой линий"));
        return;
    }
    auto f = std::make_unique<doc::SurfaceExtrudeFeature>();
    f->sketch = source;
    f->distance.name = session.doc.NextParameterName();
    OpenNew(app, session, std::move(f));
}

void SurfaceExtrudeEditor::LoadTexts(const doc::Feature& f) {
    myDistance = static_cast<const doc::SurfaceExtrudeFeature&>(f).distance.expression;
}

void SurfaceExtrudeEditor::DrawBody(AppContext& app, Session& session, doc::Feature& feature, float width) {
    auto& f = static_cast<doc::SurfaceExtrudeFeature&>(feature);
    Section(app, Tr("Профиль поверхности"));
    std::vector<ObjectId> picked;
    if (f.sketch) picked.push_back(f.sketch);
    if (FeatureChecklist(app, session, picked, IsSketch, width, Tr("Нарисуйте эскиз с открытой или замкнутой цепочкой."))) {
        f.sketch = ChosenOne(picked, f.sketch);
        Changed(session);
    }
    Gap(app);
    Section(app, Tr("Длина"));
    ParameterField(app, session, "surface-distance", myDistance, f.distance, width, myFocusFirstField);
    Gap(app);
    static constexpr std::array<ChoiceItem, 2> sides{{{nullptr, N_("По нормали")}, {nullptr, N_("Обратно")}}};
    const int current = f.reversed ? 1 : 0;
    const int pick = ToolChoice(app, "surface-dir", N_("Направление"), sides, current, width);
    if (pick >= 0 && pick != current) {
        f.reversed = pick == 1;
        Changed(session);
    }
    Caption(app, Tr("Выдавливание только контура: точная поверхность без толщины и без крышек."), width);
}

void SurfaceExtrudeEditor::DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) {
    const auto* f = dynamic_cast<const doc::SurfaceExtrudeFeature*>(Edited(session));
    if (!f) return;
    if (const auto* sk = session.doc.FindAs<doc::SketchFeature>(f->sketch)) {
        SketchDrawStyle style;
        style.passive = true;
        DrawSketch(app.ui, ImGui::GetWindowDrawList(), *sk, {sk->placement.frame, vf}, session.doc.units, style);
    }
}

bool SurfaceThickenEditor::CanEdit(const doc::Feature& f) const {
    return dynamic_cast<const doc::SurfaceThickenFeature*>(&f) != nullptr;
}

std::string SurfaceThickenEditor::Hint() const {
    return Tr("Укажите поверхность и толщину будущего тела. Enter — готово, Esc — отмена");
}

void SurfaceThickenEditor::StartNew(AppContext& app, Session& session) {
    ObjectId chosen;
    for (const auto& b : session.model.Bodies()) {
        if (!b.surface) continue;
        chosen = b.id;
        if (b.id == session.selectedFeature) break;
    }
    if (!chosen) {
        app.notes.Info(Tr("Сначала создайте незамкнутую поверхность"));
        return;
    }
    auto f = std::make_unique<doc::SurfaceThickenFeature>();
    f->surface = chosen;
    f->thickness.name = session.doc.NextParameterName();
    OpenNew(app, session, std::move(f));
}

void SurfaceThickenEditor::LoadTexts(const doc::Feature& f) {
    myThickness = static_cast<const doc::SurfaceThickenFeature&>(f).thickness.expression;
}

void SurfaceThickenEditor::DrawBody(AppContext& app, Session& session, doc::Feature& feature, float width) {
    auto& f = static_cast<doc::SurfaceThickenFeature&>(feature);
    Section(app, Tr("Исходная поверхность"));
    std::vector<ObjectId> picked;
    if (f.surface) picked.push_back(f.surface);
    if (FeatureChecklist(app, session, picked, IsSurfaceSource, width, Tr("Нет поверхностей до этой операции."))) {
        f.surface = ChosenOne(picked, f.surface);
        Changed(session);
    }
    Gap(app);
    Section(app, Tr("Толщина стенки"));
    ParameterField(app, session, "surface-thickness", myThickness, f.thickness, width, myFocusFirstField);
    Gap(app);
    static constexpr std::array<ChoiceItem, 2> sides{{{nullptr, N_("По нормали")}, {nullptr, N_("Обратно")}}};
    const int current = f.reversed ? 1 : 0;
    const int pick = ToolChoice(app, "thicken-dir", N_("Направление"), sides, current, width);
    if (pick >= 0 && pick != current) {
        f.reversed = pick == 1;
        Changed(session);
    }
    Caption(app, Tr("Успешное утолщение заменяет поверхность твёрдым телом. При отказе ядра исходная поверхность остаётся."), width);
}

bool SurfaceLoftEditor::CanEdit(const doc::Feature& f) const {
    return dynamic_cast<const doc::SurfaceLoftFeature*>(&f) != nullptr;
}
std::string SurfaceLoftEditor::Hint() const {
    return Tr("Выберите два или более эскиза-сечения. Все открытые или все замкнутые.");
}
void SurfaceLoftEditor::StartNew(AppContext& app, Session& session) {
    auto f = std::make_unique<doc::SurfaceLoftFeature>();
    for (std::size_t i = 0; i < session.doc.EndMarker(); ++i) {
        const auto& candidate = *session.doc.Features()[i];
        if (IsSketch(candidate) && !candidate.suppressed) f->sections.push_back(candidate.id);
    }
    if (f->sections.size() < 2) {
        app.notes.Info(Tr("Для лофта поверхности нужны минимум два сечения"));
        return;
    }
    f->sections.erase(f->sections.begin(), f->sections.end() - 2);
    OpenNew(app, session, std::move(f));
}
void SurfaceLoftEditor::DrawBody(AppContext& app, Session& session, doc::Feature& feature, float width) {
    auto& f = static_cast<doc::SurfaceLoftFeature&>(feature);
    Section(app, Tr("Сечения (по порядку дерева)"));
    FeatureChecklist(app, session, f.sections, IsSketch, width, Tr("Нет эскизов. Нарисуйте сечения на разных плоскостях."));
    Gap(app);
    static constexpr std::array<ChoiceItem, 2> kinds{{{"loft-smooth", N_("Плавные")}, {"loft-straight", N_("Прямые")}}};
    const int ruled = f.ruled ? 1 : 0;
    const int pick = ToolChoice(app, "surface-ruled", N_("Переходы"), kinds, ruled, width);
    if (pick != ruled) {
        f.ruled = pick == 1;
        Changed(session);
    }
    Caption(app, Tr("Поверхность через сечения, без крышек и толщины."), width);
}
void SurfaceLoftEditor::DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) {
    const auto* f = dynamic_cast<const doc::SurfaceLoftFeature*>(Edited(session));
    if (!f) return;
    SketchDrawStyle style;
    style.passive = true;
    for (ObjectId id : f->sections)
        if (const auto* sk = session.doc.FindAs<doc::SketchFeature>(id))
            DrawSketch(app.ui, ImGui::GetWindowDrawList(), *sk, {sk->placement.frame, vf}, session.doc.units, style);
}

bool SurfaceFillEditor::CanEdit(const doc::Feature& f) const {
    return dynamic_cast<const doc::SurfaceFillFeature*>(&f) != nullptr;
}
std::string SurfaceFillEditor::Hint() const {
    return Tr("Для заполнения нужен один замкнутый плоский контур");
}
void SurfaceFillEditor::StartNew(AppContext& app, Session& session) {
    ObjectId chosen = session.mode == EditMode::Sketch ? session.activeSketch : session.selectedFeature;
    if (!session.doc.FindAs<doc::SketchFeature>(chosen)) {
        chosen = {};
        for (std::size_t i = session.doc.EndMarker(); i-- > 0;) {
            const auto& candidate = *session.doc.Features()[i];
            if (IsSketch(candidate) && !candidate.suppressed) { chosen = candidate.id; break; }
        }
    }
    if (!chosen) { app.notes.Info(Tr("Для заполнения нужен один замкнутый плоский контур")); return; }
    auto f = std::make_unique<doc::SurfaceFillFeature>();
    f->sketch = chosen;
    OpenNew(app, session, std::move(f));
}
void SurfaceFillEditor::DrawBody(AppContext& app, Session& session, doc::Feature& feature, float width) {
    auto& f = static_cast<doc::SurfaceFillFeature&>(feature);
    Section(app, Tr("Профиль поверхности"));
    std::vector<ObjectId> picked;
    if (f.sketch) picked.push_back(f.sketch);
    if (FeatureChecklist(app, session, picked, IsSketch, width, Tr("Для заполнения нужен один замкнутый плоский контур"))) {
        f.sketch = ChosenOne(picked, f.sketch);
        Changed(session);
    }
    Gap(app);
    Caption(app, Tr("Создаёт плоскую грань; без автоматического закрытия разрывов."), width);
}
void SurfaceFillEditor::DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) {
    const auto* f = dynamic_cast<const doc::SurfaceFillFeature*>(Edited(session));
    if (!f) return;
    if (const auto* sk = session.doc.FindAs<doc::SketchFeature>(f->sketch)) {
        SketchDrawStyle style;
        style.passive = true;
        DrawSketch(app.ui, ImGui::GetWindowDrawList(), *sk, {sk->placement.frame, vf}, session.doc.units, style);
    }
}

bool SurfaceSewEditor::CanEdit(const doc::Feature& f) const {
    return dynamic_cast<const doc::SurfaceSewFeature*>(&f) != nullptr;
}
std::string SurfaceSewEditor::Hint() const {
    return Tr("Выберите поверхности, которые образуют одну замкнутую оболочку.");
}
void SurfaceSewEditor::StartNew(AppContext& app, Session& session) {
    auto f = std::make_unique<doc::SurfaceSewFeature>();
    for (const auto& b : session.model.Bodies())
        if (b.surface) f->surfaces.push_back(b.id);
    if (f->surfaces.size() < 2) {
        app.notes.Info(Tr("Для сшивки нужны минимум две поверхности"));
        return;
    }
    std::ranges::sort(f->surfaces, {}, [&](ObjectId id) { return session.doc.IndexOf(id); });
    OpenNew(app, session, std::move(f));
}
void SurfaceSewEditor::DrawBody(AppContext& app, Session& session, doc::Feature& feature, float width) {
    auto& f = static_cast<doc::SurfaceSewFeature&>(feature);
    Section(app, Tr("Исходные поверхности"));
    FeatureChecklist(app, session, f.surfaces, IsSurfaceSource, width, Tr("Нет поверхностей до этой операции."));
    Gap(app);
    Caption(app, Tr("Только замкнутая оболочка без разрывов и кратных рёбер становится телом. При отказе исходники сохраняются."), width);
}

bool SurfaceTrimEditor::CanEdit(const doc::Feature& f) const {
    return dynamic_cast<const doc::SurfaceTrimFeature*>(&f) != nullptr;
}
std::string SurfaceTrimEditor::Hint() const {
    return Tr("Выберите поверхность, секущую плоскость и сторону, которая останется.");
}
void SurfaceTrimEditor::StartNew(AppContext& app, Session& session) {
    ObjectId chosen;
    for (const auto& b : session.model.Bodies()) {
        if (!b.surface) continue;
        chosen = b.id;
        if (b.id == session.selectedFeature) break;
    }
    if (!chosen) { app.notes.Info(Tr("Сначала создайте незамкнутую поверхность")); return; }
    auto f = std::make_unique<doc::SurfaceTrimFeature>();
    f->surface = chosen;
    f->plane = doc::origin::kPlaneXY;
    OpenNew(app, session, std::move(f));
}
void SurfaceTrimEditor::DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) {
    auto* f = dynamic_cast<doc::SurfaceTrimFeature*>(Edited(session));
    if (f) PickPlane(app, session, f->plane, vf);
}
void SurfaceTrimEditor::DrawBody(AppContext& app, Session& session, doc::Feature& feature, float width) {
    auto& f = static_cast<doc::SurfaceTrimFeature&>(feature);
    Section(app, Tr("Исходная поверхность"));
    std::vector<ObjectId> picked;
    if (f.surface) picked.push_back(f.surface);
    if (FeatureChecklist(app, session, picked, IsSurfaceSource, width, Tr("Нет поверхностей до этой операции."))) {
        f.surface = ChosenOne(picked, f.surface);
        Changed(session);
    }
    Gap(app);
    Section(app, Tr("Плоскость"));
    PlaneChoice(app, session, f.plane, width);
    Gap(app);
    static constexpr std::array<ChoiceItem, 2> sides{{{"section-behind", N_("За плоскостью")}, {"section-front", N_("Перед плоскостью")}}};
    const int current = f.flipped ? 1 : 0;
    const int chosen = ToolChoice(app, "surface-side", N_("Остаётся"), sides, current, width);
    if (chosen != current) { f.flipped = chosen == 1; Changed(session); }
    Caption(app, Tr("Обрезка плоскостью оставляет один связный участок поверхности. Без пересечения операция отказывается."), width);
}

} // namespace bz::app
