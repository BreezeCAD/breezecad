#include "kernel/ThreadMigration.h"

#include "core/I18n.h"
#include "document/BzcFile.h"
#include "document/ExtrudeFeature.h"
#include "document/Origin.h"
#include "document/SketchFeature.h"
#include "kernel/occt/ModelImpl.h"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp_Cylinder.hxx>
#include <nlohmann/json.hpp>

#include <cmath>

namespace bz::kernel {

Status UniqueThreadCylinder(const TopoDS_Shape& solid, const doc::CylinderTouch& ref) {
    const Vec3 dir = ref.axisDir.Normalized();
    int matches = 0;
    for (TopExp_Explorer it(solid, TopAbs_FACE); it.More(); it.Next()) {
        const BRepAdaptor_Surface surface(TopoDS::Face(it.Current()));
        if (surface.GetType() != GeomAbs_Cylinder) continue;
        const auto cylinder = surface.Cylinder();
        const auto axis = cylinder.Axis().Direction();
        const auto point = cylinder.Axis().Location();
        const Vec3 offset = Vec3{point.X(), point.Y(), point.Z()} - ref.axisPoint;
        if (Vec3{axis.X(), axis.Y(), axis.Z()}.Cross(dir).Length() < 1e-7 &&
            offset.Cross(dir).Length() < 1e-6 && std::abs(cylinder.Radius() - ref.radius) < 1e-6)
            ++matches;
    }
    if (matches == 0) return Error{Tr("Указанная грань резьбы не найдена")};
    if (matches != 1) return Error{Tr("Неоднозначная грань резьбы")};
    return Status::Ok();
}

Expected<ThreadMeasure> MeasureM8(std::string_view document) {
    doc::LoadReport report;
    auto part = doc::DocumentFromJson(document, &report);
    if (!part) return part.GetError();
    if (!report.warnings.empty()) return Error{report.warnings.front()};
    if (part->FeatureCount() != 3 || part->EndMarker() != 3)
        return Error{Tr("Ожидались эскиз, выдавливание и резьба без отката")};
    const auto& features = part->Features();
    const auto* sketch = dynamic_cast<const doc::SketchFeature*>(features[0].get());
    const auto* extrude = dynamic_cast<const doc::ExtrudeFeature*>(features[1].get());
    const auto* thread = dynamic_cast<const doc::ThreadFeature*>(features[2].get());
    if (!sketch || !extrude || !thread || !thread->face || extrude->sketch != sketch->id ||
        !sketch->projections.empty() || !sketch->contextProjections.empty() ||
        sketch->placement.onFace || sketch->placement.support != doc::origin::kPlaneXY ||
        extrude->extent != doc::ExtentType::Distance || extrude->reversed ||
        thread->cosmetic || !thread->fullLength || thread->fromOtherEnd || thread->leftHanded || thread->size != 8 ||
        (thread->face->axisDir - Vec3{0, 0, 1}).Length() > 1e-7)
        return Error{Tr("Не подтверждён рецепт правой резьбы M8 на всю длину или нарушена ссылка на эскиз")};
    // Reject malformed fields that a normal open can discard or default.
    if (nlohmann::json::parse(doc::DocumentToJson(*part)) != nlohmann::json::parse(document))
        return Error{Tr("Деталь не проходит обратную сериализацию без потерь")};

    Model model;
    model.RebuildUpTo(*part, 1, Model::Stopped::ShowAtStop);
    const auto& bodies = model.GetImpl().bodies;
    if (bodies.size() != 1 || bodies.front().mesh) return Error{Tr("Ожидалось одно тело перед резьбой")};
    if (auto match = UniqueThreadCylinder(bodies.front().shape, *thread->face); !match) return match.GetError();
    model.Rebuild(*part);
    for (const auto& f : features)
        if (f->status.state != doc::FeatureState::Ok)
            return Error{Trf("Ошибка перестроения операции {} — {}", f->id.value, f->status.message)};
    if (!thread->site || thread->site->nominal != 8 || std::abs(thread->pitch.value - 1.25) > 1e-9)
        return Error{Tr("Не подтверждён номинал или шаг M8×1,25")};

    const bool external = thread->site->external;
    const auto props = model.Properties();
    const Vec3 expectedMin = external ? Vec3{-4, -4, 0} : Vec3{-13 / std::sqrt(3.), -6.5, 0};
    const Vec3 expectedMax = external ? Vec3{4, 4, 5} : Vec3{13 / std::sqrt(3.), 6.5, 6.8};
    if (bodies.size() != 1 || !props || !BRepCheck_Analyzer(bodies.front().shape).IsValid() ||
        std::abs(thread->site->length - expectedMax.z) > 1e-6 ||
        (props->bounds.min - expectedMin).Length() > 1e-4 || (props->bounds.max - expectedMax).Length() > 1e-4)
        return Error{Tr("Неверное тело или габариты контрольной пары M8")};

    GProp_GProps volume;
    BRepGProp::VolumeProperties(bodies.front().shape, volume, 1e-7, true);
    // Independent integrals of the profiles used by asm_m8_iso4032.
    if (!std::isfinite(volume.Mass()) || volume.Mass() <= 0 ||
        (!thread->legacyProfile && std::abs(volume.Mass() - (external ? 204.860899 : 713.839175)) >= 0.05))
        return Error{Trf("Объём {} мм³ не прошёл проверку профиля M8", volume.Mass())};
    return ThreadMeasure{thread->id, external, thread->legacyProfile, thread->site->length, volume.Mass()};
}

Status VerifyThreadAssembly(const Model& shown, std::size_t count) {
    const auto& bodies = shown.GetImpl().bodies;
    if (bodies.size() != count) return Error{Tr("После открытия сборки потеряно тело")};
    for (std::size_t i = 0; i < count; ++i) {
        if (!BRepCheck_Analyzer(bodies[i].shape).IsValid()) return Error{Tr("Повреждено тело компонента")};
        for (std::size_t j = 0; j < i; ++j) {
            BRepAlgoAPI_Common common(bodies[i].shape, bodies[j].shape);
            if (!common.IsDone() || common.Shape().IsNull()) return Error{Tr("Не удалось проверить пересечение")};
            GProp_GProps v;
            BRepGProp::VolumeProperties(common.Shape(), v);
            if (!std::isfinite(v.Mass()) || std::abs(v.Mass()) >= 1e-6)
                return Error{Trf("Пересечение компонентов {} и {} в копии", bodies[i].id.value, bodies[j].id.value)};
        }
    }
    return Status::Ok();
}

} // namespace bz::kernel
