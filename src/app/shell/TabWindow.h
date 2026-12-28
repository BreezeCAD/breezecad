#pragma once
#include <algorithm>
#include <cstddef>
#include <span>

namespace bz::app {
/// The contiguous visible subset of tabs. The menu exposes every tab; when
/// possible the active tab is always visible. Widths include visual padding.
struct TabWindow { std::size_t first=0, end=0; };
inline TabWindow VisibleTabs(std::span<const float> widths,float available,float gap,int active) {
    if (available<=0 || widths.empty()) return {};
    auto fit = [&](std::size_t start) {
        std::size_t end=start;float used=0;
        for (;end<widths.size();++end) {
            const float need=std::min(widths[end],available)+(end==start?0:gap);
            if (used+need>available+0.001f) break;
            used+=need;
        }
        return end;
    };
    const auto firstEnd=fit(0);
    if (active<0 || static_cast<std::size_t>(active)<firstEnd || static_cast<std::size_t>(active)>=widths.size()) return {0,firstEnd};
    const auto target=static_cast<std::size_t>(active);
    std::size_t start=target;float used=std::min(widths[target],available);
    while (start>0 && used+gap+std::min(widths[start-1],available)<=available) {
        --start;used+=gap+std::min(widths[start],available);
    }
    return {start,fit(start)};
}
}
