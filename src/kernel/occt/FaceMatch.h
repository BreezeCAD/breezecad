#pragma once
// Finding a referenced flat face again on a rebuilt body (see doc::FaceReference).

#include "document/FaceReference.h"
#include "document/WorkPlaneFeature.h"

#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>

#include <optional>

namespace bz::kernel::occt {

/// The flat face of `body` with the reference's outward normal whose plane is
/// nearest the stored point; among faces in that same plane, the one nearest
/// the point. «Та же плоскость» и равенство расстояний — окно в долях
/// диагонали габарита тела. Две грани в плоскости на одном расстоянии —
/// неоднозначно: nullopt и true в `ambiguous`, грань просят выбрать заново.
/// nullopt when no flat face faces that way.
std::optional<TopoDS_Face> ResolveFace(const TopoDS_Shape& body, const doc::FaceReference& ref,
                                       bool* ambiguous = nullptr);

/// doc::PlaneFrame of the referenced face as it is on `body` now (the
/// stored point moved onto the face's current plane); nullopt when the face
/// is not found.
std::optional<Frame> ResolvePlaneFrame(const TopoDS_Shape& body, const doc::FaceReference& ref);

/// Migration without a body ID requires a face at the saved point.
std::optional<TopoDS_Face> ResolveFaceAtPoint(const TopoDS_Shape& body, const doc::FaceReference& ref, bool& ambiguous);
Frame PlaneFrameOnFace(const TopoDS_Face& face, const doc::FaceReference& ref);

/// Any face of `body` (curved too) the reference points at: the one nearest
/// its point whose normal there does not turn away from the stored one.
std::optional<TopoDS_Face> ResolveAnyFace(const TopoDS_Shape& body, const doc::FaceReference& ref, bool curvedOnly = false);

/// Outward unit normal of `face` at the point of it nearest `around`.
std::optional<Vec3> NormalAt(const TopoDS_Face& face, const Vec3& around);

/// Outward unit normal of a flat face (nullopt for a curved one).
std::optional<Vec3> PlanarNormal(const TopoDS_Face& face);

/// The cylindrical face of `body` matching `ref` (parallel axis, nearest),
/// as it is now; nullopt when none is near.
std::optional<doc::CylinderTouch> ResolveCylinder(const TopoDS_Shape& body, const doc::CylinderTouch& ref);

} // namespace bz::kernel::occt
