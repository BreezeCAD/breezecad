#pragma once

#include "core/Expected.h"

#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>

#include <vector>

namespace bz::kernel::occt {

/// A solid through closed `outlines` in order; `ruled`: flat between them.
Expected<TopoDS_Shape> MakeLoft(const std::vector<TopoDS_Wire>& outlines, bool ruled);
/// Guide-constrained solid (separate from ordinary ThruSections).
Expected<TopoDS_Shape> MakeGuidedLoft(const std::vector<TopoDS_Wire>& outlines, const std::vector<TopoDS_Wire>& guides);

} // namespace bz::kernel::occt
