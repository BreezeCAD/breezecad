#include "app/sketch/SketchLineContext.h"

namespace bz::app {

SketchLineContext SketchLineContext::Capture(const sketch::Sketch& sk, ObjectId clicked,
                                               const std::unordered_set<ObjectId>& selection) {
    if (!sk.FindLine(clicked)) return {};
    SketchLineContext context{clicked, {}};
    if (selection.size() != 2 || !selection.contains(clicked)) return context;
    for (const ObjectId id : selection)
        if (id != clicked && sk.FindLine(id)) context.partner = id;
    return context;
}

std::optional<sketch::Constraint> SketchLineContext::Alignment(const sketch::Sketch& sk, sketch::ConstraintType type) const {
    if (!sk.FindLine(line)) return std::nullopt;
    sketch::Constraint c;
    c.type = type;
    c.refs[0] = line;
    switch (type) {
        case sketch::ConstraintType::Horizontal:
        case sketch::ConstraintType::Vertical:
            return c;
        case sketch::ConstraintType::Parallel:
        case sketch::ConstraintType::Perpendicular:
        case sketch::ConstraintType::Collinear:
            if (partner == line || !sk.FindLine(partner)) return std::nullopt;
            c.refs[1] = partner;
            return c;
        default:
            return std::nullopt;
    }
}

} // namespace bz::app
