#pragma once

#include "core/Expected.h"
#include "document/HoleFeature.h"

#include <TopoDS_Shape.hxx>

namespace bz::kernel::occt {

struct DrilledHole {
    TopoDS_Shape body;
    TopoDS_Shape tool;   ///< copied by patterns only if this operation removed material
};

/// Drill on the resolved face. A cut that misses the body is an error.
Expected<DrilledHole> DrillHoles(const TopoDS_Shape& body, const doc::HoleFeature& feature);

/// Moves the centres held on an axis (feature.concentric) to where that axis,
/// found again on `body`, crosses the hole's face now; the references follow
/// the edge or face as it is now. Returns how many axes were not found (their
/// centres stay where they were). An edge on `previousPlane` stays on the
/// current hole plane even if the support face moved during the rebuild.
std::size_t FollowAxes(const TopoDS_Shape& body, doc::HoleFeature& feature, const Frame& previousPlane);

} // namespace bz::kernel::occt
