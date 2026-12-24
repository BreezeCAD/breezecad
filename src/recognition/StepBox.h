// SPDX-License-Identifier: MPL-2.0
#pragma once
// ADR-0013: a detached sketch + extrusion for a single XY-aligned STEP box.
// Only accepts a fresh ImportFile result. Never applies a change to the part.

#include "core/FaultGuard.h"
#include "core/I18n.h"
#include "document/ExtrudeFeature.h"
#include "document/Origin.h"
#include "document/SketchFeature.h"
#include "kernel/Import.h"
#include "kernel/Model.h"
#include "kernel/Topology.h"
#include "sketch/Shapes.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <utility>

namespace bz::recognition {

enum class BoxStatus { Verified, Mesh, Ambiguous, Unsupported, BudgetExceeded, Cancelled, Unverified };

struct BoxBudget {
    std::size_t maxPackedBytes = 16 * 1024;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const std::atomic<bool>* cancel = nullptr;

    // Cooperative boundaries, not an interrupt inside a kernel call.
    std::optional<BoxStatus> Stop() const {
        if (cancel && cancel->load()) return BoxStatus::Cancelled;
        if (std::chrono::steady_clock::now() >= deadline) return BoxStatus::BudgetExceeded;
        return std::nullopt;
    }
};

struct BoxEstimate {
    int bodies = 0;
    std::uint64_t triangles = 0;
    std::size_t faces = 0, edges = 0;    // not measured for inputs rejected before decoding
    std::optional<int> sketches, features;   // unknown until the six sides are identified
};

struct BoxPreview {
    BoxStatus status = BoxStatus::Unverified;
    BoxEstimate estimate;
    std::optional<doc::Document> candidate;
};

namespace step_box {

inline constexpr double kPositionTolerance = 1e-6;   // mm

inline bool SameMeasure(double measured, double expected) {
    return std::isfinite(expected) && expected > 0 && std::abs(measured - expected) <= expected * 1e-8;
}

// Six distinct outward planes and all twelve different pairs of adjacent
// planes. Match both endpoints in either order. For these straight edges
// the same bound holds between endpoints by linear interpolation.
inline bool Matches(const kernel::Topology& topology, const kernel::Bounds& box) {
    if (topology.faces.size() != 6 || topology.edges.size() != 12) return false;
    constexpr std::array<Vec3, 3> axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    const Vec3 size = box.max - box.min;
    std::array<std::size_t, 6> sides{};
    std::array<bool, 6> seen{};
    for (std::size_t i = 0; i < sides.size(); ++i) {
        const auto& face = topology.faces[i];
        if (face.kind != doc::SurfaceKind::Plane || face.edges.size() != 4) return false;
        // Side 2*k is the lower plane of axis k, 2*k+1 the upper one.
        std::size_t side = 0;
        for (; side < 6; ++side) {
            const Vec3 normal = axes[side / 2] * (side % 2 ? 1.0 : -1.0);
            if ((face.normal - normal).Length() <= kDirectionNoise) break;
        }
        if (side == 6 || seen[side]) return false;
        const auto axis = side / 2;
        const Vec3 corner = side % 2 ? box.max : box.min;
        if (!(std::abs((face.point - corner).Dot(axes[axis])) <= kPositionTolerance)) return false;
        if (!SameMeasure(face.area, size.Dot(axes[(axis + 1) % 3]) * size.Dot(axes[(axis + 2) % 3]))) return false;
        seen[side] = true;
        sides[i] = side;
    }

    std::array<std::array<bool, 6>, 6> pairs{};
    for (const auto& edge : topology.edges) {
        if (edge.kind != doc::CurveKind::Line || edge.closed || edge.faces.size() != 2) return false;
        const auto first = static_cast<std::size_t>(edge.faces[0]), second = static_cast<std::size_t>(edge.faces[1]);
        if (first >= sides.size() || second >= sides.size()) return false;
        const auto [a, b] = std::minmax(sides[first], sides[second]);
        if (a / 2 == b / 2 || pairs[a][b]) return false;
        pairs[a][b] = true;
        Vec3 lo = box.min, hi = box.max;
        for (auto side : {a, b}) {
            const Vec3 axis = axes[side / 2];
            if (side % 2) lo = lo + axis * size.Dot(axis);
            else hi = hi - axis * size.Dot(axis);
        }
        const auto aligned = [&](Vec3 p, Vec3 q) {
            return (edge.start - p).Length() <= kPositionTolerance && (edge.end - q).Length() <= kPositionTolerance;
        };
        if (!aligned(lo, hi) && !aligned(hi, lo)) return false;
    }
    return true;
}

inline doc::Document Build(const kernel::Bounds& box) {
    doc::Document part;
    auto& ids = part.Ids();
    auto profile = std::make_unique<doc::SketchFeature>();
    profile->id = ids.Next();
    profile->name = part.UniqueFeatureName(N_("Эскиз"));
    profile->placement = {doc::origin::kPlaneXY, *doc::origin::PlaneFrame(doc::origin::kPlaneXY), false, {}};
    auto& sk = profile->sketch;
    const auto origin = sk.EnsureOrigin(ids);
    const Vec2 lo{box.min.x, box.min.y}, hi{box.max.x, box.max.y};
    const auto anchor = lo == Vec2{} ? origin : sk.AddPoint(ids, lo);
    if (anchor != origin) {
        sketch::Constraint fix;
        fix.type = sketch::ConstraintType::Fix;
        fix.refs[0] = anchor;
        fix.fixedAt = lo;
        sk.AddConstraint(ids, fix);
    }
    const auto rect = sketch::AddCornerRectangle(sk, ids, anchor, sk.AddPoint(ids, hi));
    const auto profileId = profile->id;
    part.Insert(std::move(profile), 0);
    // Name each dimension after the previous one is visible to the document.
    const auto dimension = [&](ObjectId side, double length) {
        sketch::Constraint c;
        c.type = sketch::ConstraintType::Length;
        c.refs[0] = side;
        c.parameter.name = part.NextParameterName();
        c.parameter.expression = std::format("{} mm", length);
        sk.AddConstraint(ids, c);
    };
    dimension(rect.sides[0], hi.x - lo.x);
    dimension(rect.sides[1], hi.y - lo.y);

    auto solid = std::make_unique<doc::ExtrudeFeature>();
    solid->id = ids.Next();
    solid->name = part.UniqueFeatureName(N_("Выдавливание"));
    solid->sketch = profileId;
    solid->distance.name = part.NextParameterName();
    solid->distance.expression = std::format("{} mm", box.max.z);
    part.Insert(std::move(solid), 1);
    return part;
}

inline BoxStatus Evaluate(const kernel::ImportResult& input, const BoxBudget& budget, BoxPreview& out) {
    const auto& feature = input.feature;
    out.estimate.bodies = feature.bodyCount;
    out.estimate.triangles = feature.triangles;
    if (const auto stop = budget.Stop()) return *stop;
    if (feature.kind == doc::ImportKind::Mesh) return BoxStatus::Mesh;
    if (feature.bodyCount != 1) return BoxStatus::Ambiguous;
    if (!input.warnings.empty() || !feature.data || feature.data->empty()) return BoxStatus::Unverified;
    if (feature.sourceFormat != "STEP" || feature.triangles != 0) return BoxStatus::Unsupported;
    if (feature.data->size() > budget.maxPackedBytes) return BoxStatus::BudgetExceeded;

    // Rebuild a copy of the exact import. Pairing a caller's Model with its
    // feature id alone could accidentally validate stale geometry.
    doc::Document source;
    auto body = feature.Clone();
    body->id = source.Ids().Next();
    source.Insert(std::move(body), 0);
    kernel::Model original;
    original.Rebuild(source);
    if (const auto stop = budget.Stop()) return *stop;
    if (source.Features()[0]->status.state != doc::FeatureState::Ok) return BoxStatus::Unverified;
    if (original.Bodies().size() != 1) return BoxStatus::Ambiguous;
    const auto topology = kernel::DescribeTopology(original);
    out.estimate.faces = topology.faces.size();
    out.estimate.edges = topology.edges.size();
    if (const auto stop = budget.Stop()) return *stop;
    // DescribeTopology also returns an empty result on a kernel error.
    if (topology.faces.empty()) return BoxStatus::Unverified;
    if (out.estimate.faces != 6 || out.estimate.edges != 12) return BoxStatus::Unsupported;
    const auto reference = original.Properties();
    if (const auto stop = budget.Stop()) return *stop;
    if (!reference) return BoxStatus::Unverified;
    auto box = reference->bounds;
    const Vec3 size = box.max - box.min;
    // Keep distinct corners well outside the matching tolerance.
    if (!(size.x >= 1e-3 && size.y >= 1e-3 && size.z >= 1e-3)) return BoxStatus::Unsupported;
    box.min.z = 0;
    box.max.z = size.z;
    if (!Matches(topology, box)) return BoxStatus::Unsupported;

    out.estimate.sketches = 1;
    out.estimate.features = 2;   // the sketch and a single extrusion
    if (const auto stop = budget.Stop()) return *stop;
    auto part = Build(box);
    kernel::Model rebuilt;
    rebuilt.Rebuild(part);
    if (const auto stop = budget.Stop()) return *stop;
    for (const auto& f : part.Features())
        if (f->status.state != doc::FeatureState::Ok) return BoxStatus::Unverified;
    const auto* profile = dynamic_cast<const doc::SketchFeature*>(part.Features().front().get());
    if (!profile || profile->analysis.degreesOfFreedom != 0 || rebuilt.Bodies().size() != 1) return BoxStatus::Unverified;
    const auto actual = rebuilt.Properties();
    if (const auto stop = budget.Stop()) return *stop;
    if (!actual || !SameMeasure(actual->volume, reference->volume) || !SameMeasure(actual->area, reference->area) ||
        !((actual->centre - reference->centre).Length() <= kPositionTolerance)) return BoxStatus::Unverified;
    const bool matches = Matches(kernel::DescribeTopology(rebuilt), box);
    if (const auto stop = budget.Stop()) return *stop;
    if (!matches) return BoxStatus::Unverified;

    // Rebuild cleared the dirty range for our temporary model only. Another
    // model can have matching document-local ids but completely different bodies.
    part.KeepDirtyFrom(0);
    out.candidate.emplace(std::move(part));
    return BoxStatus::Verified;
}

} // namespace step_box

/// Run off the UI thread after ImportFile, before moving its feature into
/// the document. Discarding the preview leaves the normal import intact.
inline BoxPreview PreviewStepBox(const kernel::ImportResult& input, const BoxBudget& budget = {}) {
    BoxPreview result;
    try {
        if (!guard::RunGuarded([&] { result.status = step_box::Evaluate(input, budget, result); })) return {};
    } catch (...) {
        return {};
    }
    return result;
}

} // namespace bz::recognition
