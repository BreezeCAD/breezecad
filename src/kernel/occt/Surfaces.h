#pragma once

#include "core/Expected.h"
#include "core/Math.h"
#include "document/SketchFeature.h"

#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>

namespace bz::kernel::occt {

/// All non-construction profile curves, with no silent dropping of broken
/// edges or text. One connected wire; open and closed both allowed.
Expected<TopoDS_Wire> SurfaceProfile(const doc::SketchFeature& sketch);

/// Real BRep sheet made by translating the one profile wire, never capped.
Expected<TopoDS_Shape> MakeExtrudedSurface(const TopoDS_Wire& profile, Vec3 direction, double distance);

/// An open exact shell or face made into one closed solid; reject invalid,
/// incomplete or self-intersecting offsets. Sign chooses the normal side.
Expected<TopoDS_Shape> ThickenSurface(const TopoDS_Shape& surface, double distance);

/// Loft a sheet through ordered curves, all open or all closed.
Expected<TopoDS_Shape> MakeLoftSurface(const std::vector<TopoDS_Wire>& sections, bool ruled);

/// One closed planar boundary, no automatic hole bridging or arbitrary patch.
Expected<TopoDS_Shape> FillPlanarSurface(const TopoDS_Wire& profile);

/// Join exact contiguous sheets into one closed solid; reject any free edges.
Expected<TopoDS_Shape> SewSurfacesToSolid(const std::vector<TopoDS_Shape>& sheets);

/// Trim by an origin or placed work plane, preserving exactly one connected
/// sheet. Both sides must have positive area and preserve the original area.
Expected<TopoDS_Shape> TrimSurfaceByPlane(const TopoDS_Shape& sheet, const Frame& plane, bool keepFront);

/// Whether an exact face occurs outside any solid (also in compounds).
/// A triangle-only mesh has no analytic surface and isn't a CAD sheet.
bool HasLooseSurface(const TopoDS_Shape& shape);

} // namespace bz::kernel::occt
