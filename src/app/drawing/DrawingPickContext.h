#pragma once
#include "core/Id.h"
#include <cstdint>

namespace bz::app {
/// The identity of a transient drawing pick. Reopen is not the same session
/// even when path, local object IDs and revision all happen to coincide.
struct DrawingPickContext {
    std::uint64_t session = 0;
    ObjectId sheet;
    std::uint64_t revision = 0;
    bool Matches(std::uint64_t s, ObjectId sh, std::uint64_t r) const {
        return session != 0 && session == s && sheet == sh && revision == r;
    }
};
}
