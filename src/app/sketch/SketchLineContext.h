#pragma once
#include "sketch/Sketch.h"

#include <optional>
#include <unordered_set>

namespace bz::app {

/// Straight line targeted by the context menu and an optional selected partner.
struct SketchLineContext {
    ObjectId line, partner;
    static SketchLineContext Capture(const sketch::Sketch& sk, ObjectId clicked,
                                     const std::unordered_set<ObjectId>& selection);
    std::optional<sketch::Constraint> Alignment(const sketch::Sketch& sk, sketch::ConstraintType type) const;
};

} // namespace bz::app
