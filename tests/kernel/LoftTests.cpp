#include "../Fixtures.h"
#include "document/LoftFeature.h"
#include "document/WorkPlaneFeature.h"
#include "kernel/Model.h"

#include <doctest.h>

// The fast set: every pull request runs it (bz_tests -ts=fast, STAB-0 step 4).
TEST_SUITE_BEGIN("fast");

using namespace bz;
using namespace bz::test;
using doc::FeatureState;

namespace {

/// A 40 x 40 square on XY and a section on a work plane `height` above.
struct TwoSections {
    doc::Document         d;
    doc::SketchFeature*   bottom = nullptr;
    doc::SketchFeature*   top = nullptr;
    doc::LoftFeature*     loft = nullptr;
    explicit TwoSections(bool circleOnTop) {
        bottom = &AddSketch(d);
        AddRect(d, *bottom, {-20, -20}, {20, 20});
        auto wp = std::make_unique<doc::WorkPlaneFeature>();
        wp->id = d.Ids().Next();
        wp->name = "Плоскость1";
        wp->base = doc::origin::kPlaneXY;
        wp->offset.expression = "30";
        const ObjectId plane = wp->id;
        d.Insert(std::move(wp), d.FeatureCount());
        top = &AddSketch(d, plane);
        if (circleOnTop) AddCircle(d, *top, {0, 0}, 10);
        else AddRect(d, *top, {-20, -20}, {20, 20});
        auto l = std::make_unique<doc::LoftFeature>();
        l->id = d.Ids().Next();
        l->name = "Лофт1";
        l->sections = {bottom->id, top->id};
        loft = l.get();
        d.Insert(std::move(l), d.FeatureCount());
    }
};

} // namespace

TEST_CASE("loft between two equal squares is a prism") {
    TwoSections s(false);
    s.loft->ruled = true;
    kernel::Model model;
    model.Rebuild(s.d);
    REQUIRE(s.loft->status.state == FeatureState::Ok);
    CHECK(model.Volume() == doctest::Approx(40.0 * 40 * 30).epsilon(1e-6));
}

TEST_CASE("loft from a square to a circle") {
    TwoSections s(true);
    kernel::Model model;
    model.Rebuild(s.d);
    REQUIRE(s.loft->status.state == FeatureState::Ok);
    const double v = model.Volume();
    // Between the circle prism and the square prism of the same height.
    CHECK(v > kPi * 100 * 30);
    CHECK(v < 40.0 * 40 * 30);
    CHECK(model.BoundingBox()->max.z == doctest::Approx(30.0).epsilon(1e-4));
}

TEST_CASE("loft needs two sections with one outline each") {
    TwoSections s(true);
    s.loft->sections = {s.bottom->id};
    kernel::Model model;
    model.Rebuild(s.d);
    CHECK(s.loft->status.state == FeatureState::Error);

    s.loft->sections = {s.bottom->id, s.top->id};
    AddCircle(s.d, *s.top, {15, 15}, 2);   // a second outline on the top
    s.d.MarkChanged(0);
    model.Rebuild(s.d);
    CHECK(s.loft->status.state == FeatureState::Error);
}

TEST_SUITE_END();

#include "GuidedLoftCases.h"

#include "document/BzcFile.h"
#include "document/JsonIO.h"
#include "document/Commands.h"
#include "kernel/occt/SketchGeometry.h"

namespace {
struct GuidedDocument {
    doc::Document d;
    ObjectId first, last, rail, secondRail, loft, poleA, poleB;
    ObjectId Plane(ObjectId base, const char* off) {
        auto p = std::make_unique<doc::WorkPlaneFeature>();
        p->id=d.Ids().Next();p->base=base;p->offset.expression=off;
        auto id=p->id;d.Insert(std::move(p),d.FeatureCount());return id;
    }
    ObjectId Rail(const char* offset, bool remember) {
        auto& sk=AddSketch(d,Plane(doc::origin::kPlaneXZ,offset));
        auto& s=sk.sketch;auto& ids=d.Ids();
        auto a=s.AddPoint(ids,{2,0}),b=s.AddPoint(ids,{5,10.0/3}),
            c=s.AddPoint(ids,{5,20.0/3}),e=s.AddPoint(ids,{2,10});
        s.AddSpline(ids,{a,b,c,e},false);
        if(remember){poleA=b;poleB=c;}return sk.id;
    }
    GuidedDocument() {
        auto& a=AddSketch(d);AddRect(d,a,{-2,-2},{2,2});first=a.id;
        auto& b=AddSketch(d,Plane(doc::origin::kPlaneXY,"10"));AddRect(d,b,{-2,-2},{2,2});last=b.id;
        rail=Rail("2",true);secondRail=Rail("-2",false);
        auto l=std::make_unique<doc::LoftFeature>();l->id=d.Ids().Next();
        l->sections={first,last};loft=l->id;d.Insert(std::move(l),d.FeatureCount());
    }
    doc::LoftFeature& L(){return *d.FindAs<doc::LoftFeature>(loft);}
};
}

TEST_SUITE_BEGIN("fast");
TEST_CASE("guided loft document rebuild save reopen and associative undo redo") {
    GuidedDocument f;kernel::Model model;model.Rebuild(f.d);
    REQUIRE(f.L().status.state==FeatureState::Ok);
    CHECK(model.Volume()==doctest::Approx(160));
    const auto legacy=doc::DocumentToJson(f.d);
    CHECK(legacy.find("\"guides\"")==std::string::npos);
    auto old=doc::DocumentFromJson(legacy);REQUIRE(old);
    CHECK(old->FindAs<doc::LoftFeature>(f.loft)->guides.empty());
    f.L().guides={f.rail};f.d.MarkChanged(0);model.Rebuild(f.d);
    REQUIRE(f.L().status.state==FeatureState::Ok);
    CHECK(model.Volume()==doctest::Approx(190).epsilon(1e-6));
    CHECK(f.L().Dependencies()==std::vector<ObjectId>{f.first,f.last,f.rail});
    doc::History history;
    auto edit=f.d.Find(f.rail)->Clone();
    auto& sk=static_cast<doc::SketchFeature&>(*edit).sketch;
    sk.FindPoint(f.poleA)->pos.x=6;sk.FindPoint(f.poleB)->pos.x=6;
    history.Execute(f.d,doc::ReplaceFeature(std::move(edit),"guide edit"));
    model.Rebuild(f.d);REQUIRE(f.L().status.state==FeatureState::Ok);
    CHECK(model.Volume()==doctest::Approx(200).epsilon(1e-6));
    history.Undo(f.d);model.Rebuild(f.d);CHECK(model.Volume()==doctest::Approx(190).epsilon(1e-6));
    history.Redo(f.d);model.Rebuild(f.d);CHECK(model.Volume()==doctest::Approx(200).epsilon(1e-6));
    const auto path=std::filesystem::temp_directory_path()/"bc-k3-guided-loft-document.bzc";
    REQUIRE(doc::SaveBzc(f.d,path,"tests"));
    auto opened=doc::LoadBzc(path);std::filesystem::remove(path);REQUIRE(opened);
    auto* l=opened->FindAs<doc::LoftFeature>(f.loft);REQUIRE(l);
    CHECK(l->guides==std::vector<ObjectId>{f.rail});
    kernel::Model fresh;fresh.Rebuild(*opened);REQUIRE(l->status.state==FeatureState::Ok);
    CHECK(fresh.Volume()==doctest::Approx(200).epsilon(1e-6));
    l->guides.push_back(f.secondRail);opened->MarkChanged(0);fresh.Rebuild(*opened);
    REQUIRE(l->status.state==FeatureState::Ok);
    CHECK(fresh.Volume()==doctest::Approx(230).epsilon(1e-6));
}
TEST_CASE("guided loft document rejects invalid guide without legacy fallback") {
    GuidedDocument f;kernel::Model model;
    for(auto guide:std::vector<ObjectId>{ObjectId{999999},f.first}){
        f.L().guides={guide};f.d.MarkChanged(0);model.Rebuild(f.d);
        CHECK(f.L().status.state==FeatureState::Error);CHECK(model.Bodies().empty());
    }
    f.L().guides={f.rail};f.L().ruled=true;f.d.MarkChanged(0);model.Rebuild(f.d);
    CHECK(f.L().status.state==FeatureState::Error);CHECK(model.Bodies().empty());
    f.L().ruled=false;f.d.Find(f.rail)->suppressed=true;f.d.MarkChanged(0);model.Rebuild(f.d);
    CHECK(f.L().status.state==FeatureState::Error);CHECK(model.Bodies().empty());
    nlohmann::json j;f.L().SaveFields(j);j["guides"]="invalid";
    doc::LoftFeature invalid;CHECK_FALSE(invalid.LoadFields(j));
}
TEST_CASE("guided loft refuses suppressed or future sections and recovers after restoration") {
    GuidedDocument f;kernel::Model model;f.L().guides={f.rail};
    model.Rebuild(f.d);REQUIRE(f.L().status.state==FeatureState::Ok);
    f.d.Find(f.last)->suppressed=true;
    f.d.MarkChanged(static_cast<std::size_t>(f.d.IndexOf(f.last)));model.Rebuild(f.d);
    CHECK(f.L().status.state==FeatureState::Error);CHECK(model.Bodies().empty());
    f.d.Find(f.last)->suppressed=false;
    f.d.MarkChanged(static_cast<std::size_t>(f.d.IndexOf(f.last)));model.Rebuild(f.d);
    REQUIRE(f.L().status.state==FeatureState::Ok);CHECK(model.Volume()==doctest::Approx(190));
    f.d.Move(f.last,f.d.FeatureCount()-1);model.Rebuild(f.d);
    CHECK(f.L().status.state==FeatureState::Error);CHECK(model.Bodies().empty());
}
TEST_CASE("guided loft rejects silent curve omission from a guide sketch") {
    GuidedDocument f;kernel::Model model;f.L().guides={f.rail};
    model.Rebuild(f.d);REQUIRE(f.L().status.state==FeatureState::Ok);
    auto& sk=f.d.FindAs<doc::SketchFeature>(f.rail)->sketch;
    const auto pt=sk.AddPoint(f.d.Ids(),{1,1});
    auto bad=sk.AddLine(f.d.Ids(),pt,pt);
    f.d.MarkChanged(static_cast<std::size_t>(f.d.IndexOf(f.rail)));model.Rebuild(f.d);
    CHECK(f.L().status.state==FeatureState::Error);CHECK(model.Bodies().empty());
    sk.lines.erase(std::remove_if(sk.lines.begin(),sk.lines.end(),[&](const auto& l){return l.id==bad;}),sk.lines.end());
    f.d.MarkChanged(0);model.Rebuild(f.d);REQUIRE(f.L().status.state==FeatureState::Ok);
    sketch::Text text;text.id=f.d.Ids().Next();text.text="";sk.texts.push_back(text);
    f.d.MarkChanged(0);model.Rebuild(f.d);
    CHECK(f.L().status.state==FeatureState::Error);CHECK(model.Bodies().empty());
}
TEST_CASE("guided loft serialization uses a distinct feature type; empty guided type is refused") {
    GuidedDocument f;f.L().guides={f.rail};
    const auto json=doc::DocumentToJson(f.d);
    CHECK(json.find("\"type\": \"guided_loft\"")!=std::string::npos);
    doc::LoadReport report;auto current=doc::DocumentFromJson(json,&report);REQUIRE(current);
    CHECK(report.warnings.empty());
    REQUIRE(current->FindAs<doc::LoftFeature>(f.loft));
    auto damaged=nlohmann::json::parse(json);
    for(auto& feature:damaged["features"])if(feature["id"]==f.loft.value){feature["type"]="guided_loft";feature.erase("guides");}
    auto unreadable=doc::DocumentFromJson(damaged.dump(),&report);REQUIRE(unreadable);
    CHECK_FALSE(unreadable->FindAs<doc::LoftFeature>(f.loft));
    CHECK_FALSE(report.warnings.empty());
    kernel::Model model;model.Rebuild(*unreadable);CHECK(model.Bodies().empty());
}
TEST_CASE("guided loft edge contact follows a document work plane and survives save reopen") {
    GuidedDocument f;f.L().guides={f.rail};
    const auto plane=f.d.FindAs<doc::SketchFeature>(f.rail)->placement.support;
    f.d.FindAs<doc::WorkPlaneFeature>(plane)->offset.expression="0";
    kernel::Model model;model.Rebuild(f.d);REQUIRE(f.L().status.state==FeatureState::Ok);
    CHECK(model.Volume()==doctest::Approx(190).epsilon(1e-6));
    const auto path=std::filesystem::temp_directory_path()/"bc-k3-edge-contact-document.bzc";
    REQUIRE(doc::SaveBzc(f.d,path,"tests"));
    auto opened=doc::LoadBzc(path);std::filesystem::remove(path);REQUIRE(opened);
    kernel::Model fresh;fresh.Rebuild(*opened);
    REQUIRE(opened->FindAs<doc::LoftFeature>(f.loft)->status.state==FeatureState::Ok);
    CHECK(fresh.Volume()==doctest::Approx(190).epsilon(1e-6));
}
TEST_CASE("guided circular loft document rebuild and BZC retain the true circles and guide") {
    GuidedDocument f;f.L().guides={f.rail};
    for(auto id:{f.first,f.last}) {
        auto* sk=f.d.FindAs<doc::SketchFeature>(id);
        sk->sketch=sketch::Sketch{};sk->sketch.EnsureOrigin(f.d.Ids());AddCircle(f.d,*sk,{0,0},2);
    }
    const auto plane=f.d.FindAs<doc::SketchFeature>(f.rail)->placement.support;
    f.d.FindAs<doc::WorkPlaneFeature>(plane)->offset.expression="0";
    auto& guide=f.d.FindAs<doc::SketchFeature>(f.rail)->sketch;
    guide.FindPoint(f.poleA)->pos.x=2.75;guide.FindPoint(f.poleB)->pos.x=2.75;
    kernel::Model model;model.Rebuild(f.d);REQUIRE(f.L().status.state==FeatureState::Ok);
    const double volume=model.Volume();CHECK(volume>40*std::numbers::pi_v<double>+1);
    const auto path=std::filesystem::temp_directory_path()/"bc-k3-circle-document.bzc";
    REQUIRE(doc::SaveBzc(f.d,path,"tests"));
    auto opened=doc::LoadBzc(path);std::filesystem::remove(path);REQUIRE(opened);
    CHECK(opened->FindAs<doc::SketchFeature>(f.first)->sketch.circles.size()==1);
    kernel::Model fresh;fresh.Rebuild(*opened);
    REQUIRE(opened->FindAs<doc::LoftFeature>(f.loft)->status.state==FeatureState::Ok);
    CHECK(fresh.Volume()==doctest::Approx(volume).epsilon(1e-8));
}
TEST_SUITE_END();
