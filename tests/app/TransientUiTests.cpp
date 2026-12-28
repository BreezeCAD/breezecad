#include "app/drawing/DrawingPickContext.h"
#include "app/shell/TabWindow.h"
#include <doctest.h>
#include <vector>
using namespace bz;
using namespace bz::app;
TEST_CASE("drawing transient picks refuse other session sheet and revision") {
    DrawingPickContext picked{7,ObjectId{42},3};
    CHECK(picked.Matches(7,ObjectId{42},3));
    CHECK_FALSE(picked.Matches(8,ObjectId{42},3));
    CHECK_FALSE(picked.Matches(7,ObjectId{43},3));
    CHECK_FALSE(picked.Matches(7,ObjectId{42},4));
    CHECK_FALSE(DrawingPickContext{}.Matches(7,ObjectId{42},3));
}
TEST_CASE("project tab window stays bounded and contains the active tab") {
    for (float scale:{0.75f,1.f,1.25f,1.5f,2.f}) for (float screen:{320.f,800.f,1920.f}) {
        const float available=std::max(0.f,screen-(52+72+4)*scale);
        std::vector<float> widths;
        for (int i=0;i<24;i++) widths.push_back((48.f+(i%6)*130.f)*scale);
        for (int active=0;active<24;active++) {
            auto v=VisibleTabs(widths,available>=48*scale?available:0,2*scale,active);
            CHECK(v.first<=v.end); CHECK(v.end<=widths.size());
            if (available>=48*scale) { CHECK(v.first<=static_cast<std::size_t>(active)); CHECK(static_cast<std::size_t>(active)<v.end); }
            float total=0;
            for (std::size_t i=v.first;i<v.end;i++) total+=std::min(widths[i],available)+(i==v.first?0:2*scale);
            CHECK(total<=available+0.002f);
        }
    }
    std::vector<float> shortWidths{80,90,100};
    auto all=VisibleTabs(shortWidths,500,2,2);
    CHECK(all.first==0); CHECK(all.end==3);
}
