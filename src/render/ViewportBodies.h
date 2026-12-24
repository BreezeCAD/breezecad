#pragma once
// The body source used by Viewport::Sync, independent of the graphics context.

#include "kernel/occt/ModelImpl.h"

#include <algorithm>
#include <optional>

namespace bz::render {

struct ViewportBodies {
    std::optional<std::size_t> before;

    const std::vector<kernel::Body>& Source(const kernel::Model& model) const {
        if (!before) return model.GetImpl().bodies;
        // Never substitute the finished part for a missing cache entry.
        static const std::vector<kernel::Body> none;
        const auto& after = model.GetImpl().bodiesAfter;
        return *before > 0 && *before <= after.size() ? after[*before - 1] : none;
    }

    bool IncludesDecoration(const kernel::Model& model, ObjectId id) const {
        if (!before) return true;
        const auto& order = model.GetImpl().cachedOrder;
        if (*before > order.size() || *before > model.GetImpl().bodiesAfter.size()) return false;
        const auto stop = order.begin() + static_cast<std::ptrdiff_t>(*before);
        return std::find(order.begin(), stop, id) != stop;
    }

    // A thumbnail of an intermediate step would replace the document's picture.
    bool CanPreview() const { return !before; }
};

}   // namespace bz::render
