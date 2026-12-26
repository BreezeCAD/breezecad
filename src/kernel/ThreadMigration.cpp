#include "kernel/ThreadMigration.h"

#include "core/I18n.h"
#include "document/BzcFile.h"
#include "document/ExtrudeFeature.h"
#include "document/Origin.h"
#include "document/SketchFeature.h"
#include "document/StandardParts.h"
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

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <string_view>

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

namespace {

bool ValidSketchIds(const doc::Document& part, const sketch::Sketch& sk) {
    std::set<ObjectId> ids;
    const auto unique = [&](ObjectId id) {
        return id.value >= doc::origin::kFirstUserId && id.value < IdGenerator::kLargest && ids.insert(id).second;
    };
    for (const auto& feature : part.Features())
        if (!unique(feature->id)) return false;
    for (const auto& p : sk.points)
        if (!unique(p.id) || p.projected) return false;
    for (const auto& line : sk.lines)
        if (!unique(line.id) || line.projected ||
            sk.KindOf(line.start) != sketch::EntityKind::Point || sk.KindOf(line.end) != sketch::EntityKind::Point) return false;
    for (const auto& c : sk.circles)
        if (!unique(c.id) || c.projected || sk.KindOf(c.center) != sketch::EntityKind::Point) return false;
    for (const auto& c : sk.constraints) {
        if (!unique(c.id)) return false;
        for (auto ref : c.refs)
            if (ref && (sk.KindOf(ref) == sketch::EntityKind::None || sk.KindOf(ref) == sketch::EntityKind::Constraint))
                return false;
    }
    return sk.circles.size() == 1 && (sk.lines.empty() || sk.lines.size() == 6) &&
           sk.splines.empty() && sk.texts.empty() && sk.arcs.empty() && sk.ellipses.empty();
}

// StandardParts::Builder::Thread retains the unrounded catalogue radius,
// while Builder::Var("D1", ...) writes the diameter with two decimals.
// Only the exact catalogue formula and its driving dimension qualify.
doc::CylinderTouch Reference(const doc::Document& part, const sketch::Sketch& sk, const doc::ThreadFeature& thread) {
    auto ref = *thread.face;
    constexpr double catalogue = (8 - 1.0825 * 1.25) / 2;
    if (std::abs(ref.radius - catalogue) < 1e-12 && thread.pitch.expression == "P" && sk.lines.size() == 6 &&
        std::ranges::count_if(part.variables, [](const auto& v) {
            return v.name == "D1" && v.expression == "6.65" && std::abs(v.value - 6.65) < 1e-9 && !v.HasError();
        }) == 1 && std::ranges::any_of(sk.constraints, [&](const auto& c) {
            return c.type == sketch::ConstraintType::Diameter && !c.reference &&
                   c.refs[0] == sk.circles.front().id && c.parameter.expression == "D1" && std::abs(c.parameter.value - 6.65) < 1e-9;
        }))
        ref.radius = 6.65 / 2;
    return ref;
}

// Paths are relative to the feature array. Only the six driven X coordinates
// of Builder::Hexagon can carry roundoff from re-solving the 13 mm head.
// Keep the saved values. Check every other difference, including constraints,
// references, cached dimension values and the rest of the sketch, exactly.
bool HeadRoundoff(const nlohmann::json& features, const nlohmann::json& change) {
    if (change.at("op") != "replace" || !change.at("value").is_number_float()) return false;
    const auto& path = change.at("path").get_ref<const std::string&>();
    constexpr std::array<std::string_view, 6> paths{
        "/2/points/1/pos/0", "/2/points/2/pos/0", "/2/points/3/pos/0",
        "/2/points/4/pos/0", "/2/points/5/pos/0", "/2/points/6/pos/0"};
    const auto it = std::ranges::find(paths, std::string_view(path));
    if (it == paths.end()) return false;
    const auto i = static_cast<std::size_t>(it - paths.begin());
    const auto& points = features.at(2).at("points");
    if (points.size() != 7) return false;
    constexpr std::array<double, 6> factors{1., .5, -.5, -1., -.5, .5};
    const double analytic = factors[i] * (13. / std::sqrt(3.));
    const double expected = points.at(i + 1).at("pos").at(0).get<double>();
    const double actual = change.at("value").get<double>();
    // < 2e-12 mm throughout this head, below 0.2% of the sketch solver's
    // 1e-9 mm threshold. Scale by the known geometry, never by the input.
    const double limit = 1e-12 + 1e-13 * std::abs(analytic);
    return std::abs(expected - analytic) <= limit && std::abs(actual - analytic) <= limit &&
           std::abs(actual - expected) <= limit;
}

// Only the built-in five-operation ISO 4017 M8x20 recipe qualifies. Do not
// select by name, by feature count alone, or by the presence of a hexagon.
// MakePart constructs a fresh document in memory without touching the cache.
Status CheckBolt(const nlohmann::json& source, bool legacy) {
    auto made = doc::parts::MakePart({"iso4017", "M8", 20, true});
    if (!made) return made.GetError();
    Model reference;
    reference.Rebuild(made->doc);
    for (const auto& feature : made->doc.Features())
        if (feature->status.state != doc::FeatureState::Ok)
            return Error{Tr("Не удалось перестроить эталонный болт ISO 4017")};
    auto recipe = nlohmann::json::parse(doc::DocumentToJson(made->doc));
    if (legacy) recipe.at("features").back().erase("profile");
    for (const char* key : {"units", "variables", "features", "nextId"}) {
        const auto& expected = recipe.at(key);
        if (source.at(key) == expected) continue;
        for (const auto& change : nlohmann::json::diff(expected, source.at(key))) {
            if (std::string_view(key) == "features" && HeadRoundoff(expected, change)) continue;
            return Error{Trf("Отличие от эталона ISO 4017 M8×20 — {}{}", key, change.at("path").get<std::string>())};
        }
    }
    return Status::Ok();
}

} // namespace

Expected<ThreadMeasure> MeasureM8(std::string_view document) {
    doc::LoadReport report;
    auto part = doc::DocumentFromJson(document, &report);
    if (!part) return part.GetError();
    if (!report.warnings.empty()) return Error{report.warnings.front()};
    const bool bolt = part->FeatureCount() == 5;
    if ((!bolt && part->FeatureCount() != 3) || part->EndMarker() != part->FeatureCount())
        return Error{Tr("Ожидался полный рецепт пары M8 без отката")};
    const auto& features = part->Features();
    const auto* thread = dynamic_cast<const doc::ThreadFeature*>(features.back().get());
    if (!thread || !thread->face || thread->cosmetic || !thread->fullLength || thread->fromOtherEnd ||
        thread->leftHanded || thread->size != 8 || (thread->face->axisDir - Vec3{0, 0, 1}).Length() > 1e-7)
        return Error{Tr("Не подтверждён рецепт правой резьбы M8 на всю длину")};
    if (!part->look.faces.empty()) return Error{Tr("Не подтверждена привязка оформления грани детали")};
    const auto source = nlohmann::json::parse(document);
    if (nlohmann::json::parse(doc::DocumentToJson(*part)) != source)
        return Error{Tr("Деталь не проходит обратную сериализацию без потерь")};
    const auto* sketch = dynamic_cast<const doc::SketchFeature*>(features[0].get());
    if (bolt) {
        if (auto match = CheckBolt(source, thread->legacyProfile); !match) return match.GetError();
    } else {
        const auto* extrude = dynamic_cast<const doc::ExtrudeFeature*>(features[1].get());
        if (!sketch || !extrude || extrude->sketch != sketch->id ||
            !sketch->projections.empty() || !sketch->contextProjections.empty() ||
            sketch->placement.onFace || sketch->placement.support != doc::origin::kPlaneXY ||
            extrude->extent != doc::ExtentType::Distance || extrude->reversed)
            return Error{Tr("Не подтверждены эскиз и выдавливание пары M8")};
        if (!ValidSketchIds(*part, sketch->sketch)) return Error{Tr("Повреждены идентификаторы или связи эскиза M8")};
    }

    Model model;
    model.RebuildUpTo(*part, part->FeatureCount() - 2, Model::Stopped::ShowAtStop);
    const auto& bodies = model.GetImpl().bodies;
    if (bodies.size() != 1 || bodies.front().mesh) return Error{Tr("Ожидалось одно тело перед резьбой")};
    const auto ref = bolt ? *thread->face : Reference(*part, sketch->sketch, *thread);
    if (auto match = UniqueThreadCylinder(bodies.front().shape, ref); !match) return match.GetError();
    model.Rebuild(*part);
    for (const auto& f : features)
        if (f->status.state != doc::FeatureState::Ok)
            return Error{Trf("Ошибка перестроения операции {} — {}", f->id.value, f->status.message)};
    if (!thread->site || thread->site->nominal != 8 || std::abs(thread->pitch.value - 1.25) > 1e-9)
        return Error{Tr("Не подтверждён номинал или шаг M8×1,25")};

    const bool external = thread->site->external;
    const auto props = model.Properties();
    if (bolt && !external) return Error{Tr("У болта должна быть наружная резьба")};
    const double radius = 13 / std::sqrt(3.);
    const Vec3 expectedMin = bolt ? Vec3{-radius, -6.5, -20} : external ? Vec3{-4, -4, 0} : Vec3{-radius, -6.5, 0};
    const Vec3 expectedMax = bolt ? Vec3{radius, 6.5, 5.3} : external ? Vec3{4, 4, 5} : Vec3{radius, 6.5, 6.8};
    const double length = bolt ? 20 - 1.25 : expectedMax.z;
    if (bodies.size() != 1 || !props || !BRepCheck_Analyzer(bodies.front().shape).IsValid() ||
        std::abs(thread->site->length - length) > 1e-6 ||
        (props->bounds.min - expectedMin).Length() > 1e-4 || (props->bounds.max - expectedMax).Length() > 1e-4)
        return Error{Tr("Неверное тело или габариты контрольной пары M8")};

    GProp_GProps volume;
    BRepGProp::VolumeProperties(bodies.front().shape, volume, 1e-7, true);
    // Independent profile integrals. For ISO 4017 include the hexagonal
    // head and tip frustum, and subtract only the closed-ended sweep.
    const double target = bolt ? 1600.675455 : external ? 204.860899 : 713.839175;
    if (!std::isfinite(volume.Mass()) || volume.Mass() <= 0 ||
        (!thread->legacyProfile && std::abs(volume.Mass() - target) >= 0.05))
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
