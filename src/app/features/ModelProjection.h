#pragma once
// Quick projection in the 3D Model tab. A detached ordinary SketchFeature
// is staged from the same projection primitives used by the sketch editor.
// No preview, cancel, or rejected selection can consume document IDs or
// alter the original document / history.
#include "app/sketch/ProjectInto.h"
#include "core/I18n.h"
#include "document/WorkPlaneFeature.h"
#include "kernel/Model.h"

#include <algorithm>
#include <cmath>

namespace bz::app {

struct ModelProjectionTarget {
    ObjectId sketch;              ///< existing sketch, otherwise a new one
    doc::SketchPlacement placement;
};

struct ResolvedProjectionTarget {
    doc::SketchPlacement placement;
    std::size_t before;          ///< only bodies before this index are eligible
};

inline Expected<ResolvedProjectionTarget> ResolveModelProjectionTarget(const doc::Document& doc,
                                                                        const ModelProjectionTarget& target) {
    std::size_t before = doc.EndMarker();
    doc::SketchPlacement placement = target.placement;
    if (target.sketch) {
        const auto* sk = doc.FindAs<doc::SketchFeature>(target.sketch);
        const int index = doc.IndexOf(target.sketch);
        if (!sk || sk->suppressed || index < 0 || !doc.IsActive(static_cast<std::size_t>(index)))
            return Error{"Целевой эскиз недоступен"};
        before = static_cast<std::size_t>(index);
        placement = sk->placement;
    }
    if (!before) return Error{"Перед целевым эскизом нет тел для проекции"};
    if (placement.onFace) {
        const int support = doc.IndexOf(placement.support);
        const auto* feature = doc.Find(placement.support);
        if (!feature || feature->suppressed || support < 0 || static_cast<std::size_t>(support) >= before ||
            !placement.face.IsSet())
            return Error{"Плоская грань назначения недоступна"};
    } else if (const auto plane = doc::origin::PlaneFrame(placement.support)) {
        placement.frame = *plane;
    } else {
        const auto* wp = doc.FindAs<doc::WorkPlaneFeature>(placement.support);
        const int index = doc.IndexOf(placement.support);
        if (!wp || wp->suppressed || !wp->frame || index < 0 || static_cast<std::size_t>(index) >= before)
            return Error{"Рабочая плоскость назначения недоступна"};
        placement.frame = *wp->frame;
    }
    const Frame& frame = placement.frame;
    const auto validVec = [](Vec3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
    if (!validVec(frame.origin) || !validVec(frame.xDir) || !validVec(frame.normal) ||
        std::abs(frame.xDir.Length() - 1.0) > 1e-6 || std::abs(frame.normal.Length() - 1.0) > 1e-6 ||
        std::abs(frame.xDir.Dot(frame.normal)) > 1e-6)
        return Error{"Плоскость проекции некорректна"};
    return ResolvedProjectionTarget{placement, before};
}

inline Expected<std::unique_ptr<doc::SketchFeature>> BuildModelProjection(const doc::Document& doc, const kernel::Model& model,
                                                                          const ModelProjectionTarget& target,
                                                                          const std::vector<doc::EdgeReference>& picked,
                                                                          bool linked) {
    if (picked.empty()) return Error{"Выберите рёбра или контур грани"};
    if (picked.size() > 256) return Error{"Выбрано больше 256 рёбер"};
    const auto resolved = ResolveModelProjectionTarget(doc, target);
    if (!resolved) return resolved.GetError();
    if (resolved->placement.onFace &&
        !model.ProjectionFaceMatches(resolved->placement.face, resolved->placement.frame, resolved->before))
        return Error{"Грань назначения изменилась или потеряна — выберите назначение заново"};
    std::vector<doc::EdgeReference> refs;
    refs.reserve(picked.size());
    for (const auto& ref : picked)
        if (std::ranges::find(refs, ref) == refs.end()) refs.push_back(ref);
    auto curves = model.ProjectEdges(refs, resolved->placement.frame, resolved->before);
    if (!curves) return curves.GetError();
    // The local IdGenerator starts at the same value as the current
    // document. The caller reserves the resulting IDs only when committing.
    doc::Document staging;
    staging.Ids() = doc.Ids();
    staging.units = doc.units;
    auto draft = std::make_unique<doc::SketchFeature>();
    if (target.sketch) {
        *draft = *doc.FindAs<doc::SketchFeature>(target.sketch);
        if (draft->HasBrokenProjections()) return Error{"Сначала исправьте потерянные проекции целевого эскиза"};
    } else {
        draft->id = staging.Ids().Next();
        draft->name = doc.UniqueFeatureName(Tr("Эскиз"));
        draft->sketch.EnsureOrigin(staging.Ids());
    }
    draft->placement = resolved->placement;
    Projector put(staging, *draft, 1e-6, linked, false, true);
    for (std::size_t i = 0; i < refs.size(); ++i) {
        doc::Projection link;
        link.edge = refs[i];
        if (linked && std::ranges::any_of(draft->projections, [&](const doc::Projection& p) {
                return p.of == doc::Projection::Of::Edge && p.edge == link.edge;
            })) continue; // same source already linked
        if (put.Present((*curves)[i]))
            return Error{"Проекция совпадает с существующей геометрией — выберите другие рёбра"};
        if (!put.Curve((*curves)[i], linked ? &link : nullptr))
            return Error{"Контур не удалось перенести полностью"};
    }
    if (put.added == 0) return Error{"Это уже спроецировано"};
    return draft;
}

} // namespace bz::app
