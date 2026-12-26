#pragma once

#include "core/Expected.h"
#include "document/ThreadFeature.h"

class TopoDS_Shape;

namespace bz::kernel {

class Model;

/// The normal thread picker uses the closest cylinder. An automatic
/// conversion must instead prove that exactly one cylinder matches.
Status UniqueThreadCylinder(const TopoDS_Shape& solid, const doc::CylinderTouch& ref);

struct ThreadMeasure {
    ObjectId feature;
    bool external;
    bool legacy;
    double length;
    double volume;
};

/// The #235 reference pair or the ISO 4017 M8x20 bolt with the same nut. Re-evaluates the recipe from scratch.
Expected<ThreadMeasure> MeasureM8(std::string_view document);

/// Check every placed pair, including a failed Common (not a zero volume).
Status VerifyThreadAssembly(const Model& shown, std::size_t count);

} // namespace bz::kernel
