#include "../Fixtures.h"
#include "document/WorkPlaneFeature.h"
#include "document/LoftFeature.h"
#include "document/SweepFeature.h"
#include "document/BzcFile.h"
#include "document/Commands.h"
#include "document/HoleFeature.h"
#include "document/ThreadFeature.h"
#include "document/PatternFeature.h"
#include "kernel/Import.h"
#include "kernel/Model.h"
#include "kernel/occt/ModelImpl.h"
#include <BRepCheck_Analyzer.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <STEPControl_Writer.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <doctest.h>
#include <filesystem>
#include <cmath>

using namespace bz;
using namespace bz::test;
using doc::FeatureState;
namespace {
template<class F> F& SafetyAdd(doc::Document& d, std::unique_ptr<F> f) {
    f->id=d.Ids().Next(); f->name=d.UniqueFeatureName(std::string(f->Type())); auto* p=f.get();
    d.Insert(std::move(f),d.FeatureCount());return *p;
}
ObjectId SafetyPlane(doc::Document& d, std::string z) {
    auto p=std::make_unique<doc::WorkPlaneFeature>();p->base=doc::origin::kPlaneXY;p->offset.expression=z;return SafetyAdd(d,std::move(p)).id;
}
void SafetyReload(doc::Document& d,ObjectId id,FeatureState state,double volume,const char* key) {
    const auto path=std::filesystem::temp_directory_path() / (std::string("bz-geometry-safety-")+key+".bzc");
    REQUIRE(doc::SaveBzc(d,path,"geometry safety"));
    auto read=doc::LoadBzc(path);REQUIRE(read);
    kernel::Model cold;cold.Rebuild(*read);
    REQUIRE(read->Find(id));CHECK(read->Find(id)->status.state==state);CHECK(cold.Volume()==doctest::Approx(volume).epsilon(1e-6));
    std::filesystem::remove(path);
}
void CheckResult(doc::Feature& f,kernel::Model& m,FeatureState state,double volume) {
    CHECK(f.status.state==state);CHECK(m.Volume()==doctest::Approx(volume).epsilon(1e-6));
    for(const auto& b:m.GetImpl().bodies) CHECK(BRepCheck_Analyzer(b.shape).IsValid());
}
}
TEST_SUITE_BEGIN("fast");
TEST_CASE("G02 suppression cannot leave a sketch tool alive in incremental or cold recompute") {
    doc::Document d;auto& s=AddSketch(d);AddRect(d,s,{0,0},{10,10});auto& ex=AddExtrude(d,s.id,"5");kernel::Model m;m.Rebuild(d);
    CheckResult(ex,m,FeatureState::Ok,500);
    s.suppressed=true;d.MarkChanged(0);m.Rebuild(d);CheckResult(ex,m,FeatureState::Error,0);SafetyReload(d,ex.id,FeatureState::Error,0,"G02-ex");
    s.suppressed=false;d.MarkChanged(0);m.Rebuild(d);CheckResult(ex,m,FeatureState::Ok,500);
    doc::Document l;auto& a=AddSketch(l);AddCircle(l,a,{0,0},5);auto p=SafetyPlane(l,"10");auto& b=AddSketch(l,p);AddCircle(l,b,{0,0},5);
    auto f=std::make_unique<doc::LoftFeature>();f->sections={a.id,b.id};f->ruled=true;auto& loft=SafetyAdd(l,std::move(f));kernel::Model lm;lm.Rebuild(l);CheckResult(loft,lm,FeatureState::Ok,250*kPi);
    b.suppressed=true;l.MarkChanged(static_cast<size_t>(l.IndexOf(b.id)));lm.Rebuild(l);CheckResult(loft,lm,FeatureState::Error,0);SafetyReload(l,loft.id,FeatureState::Error,0,"G02-loft");
    b.suppressed=false;l.MarkChanged(static_cast<size_t>(l.IndexOf(b.id)));lm.Rebuild(l);CheckResult(loft,lm,FeatureState::Ok,250*kPi);
}
TEST_CASE("G03 suppressed path or hole centres are not live inputs") {
    doc::Document d;auto& p=AddSketch(d,doc::origin::kPlaneXZ);AddCircle(d,p,{0,0},2);auto& path=AddSketch(d);
    auto a=path.sketch.AddPoint(d.Ids(),{0,0}),b=path.sketch.AddPoint(d.Ids(),{0,50});path.sketch.AddLine(d.Ids(),a,b);auto f=std::make_unique<doc::SweepFeature>();f->sketch=p.id;f->path=path.id;auto& s=SafetyAdd(d,std::move(f));kernel::Model m;m.Rebuild(d);
    CheckResult(s,m,FeatureState::Ok,200*kPi);path.suppressed=true;d.MarkChanged(static_cast<size_t>(d.IndexOf(path.id)));m.Rebuild(d);CheckResult(s,m,FeatureState::Error,0);SafetyReload(d,s.id,FeatureState::Error,0,"G03-sweep");
    doc::Document h;auto& sk=AddSketch(h);AddRect(h,sk,{-5,-5},{5,5});AddExtrude(h,sk.id,"10");auto wp=SafetyPlane(h,"10");auto& points=AddSketch(h,wp);AddCircle(h,points,{0,0},1);
    auto hf=std::make_unique<doc::HoleFeature>();hf->sketch=points.id;hf->face={{0,0,1},{0,0,10}};hf->throughAll=true;hf->diameter.expression="2";auto& hole=SafetyAdd(h,std::move(hf));kernel::Model hm;hm.Rebuild(h);
    CheckResult(hole,hm,FeatureState::Ok,1000-10*kPi);points.suppressed=true;h.MarkChanged(static_cast<size_t>(h.IndexOf(points.id)));hm.Rebuild(h);CheckResult(hole,hm,FeatureState::Error,1000);SafetyReload(h,hole.id,FeatureState::Error,1000,"G03-hole");
}
TEST_CASE("G04 suppressed work plane is not a valid placement") {
    doc::Document d;auto id=SafetyPlane(d,"10");auto& s=AddSketch(d,id);AddRect(d,s,{0,0},{10,10});auto& ex=AddExtrude(d,s.id,"5");kernel::Model m;m.Rebuild(d);CheckResult(ex,m,FeatureState::Ok,500);
    auto* wp=d.FindAs<doc::WorkPlaneFeature>(id);REQUIRE(wp);wp->suppressed=true;d.MarkChanged(0);m.Rebuild(d);CheckResult(ex,m,FeatureState::Error,0);SafetyReload(d,ex.id,FeatureState::Error,0,"G04");
    ex.distance.expression="6";d.MarkChanged(static_cast<size_t>(d.IndexOf(ex.id)));m.Rebuild(d);
    CHECK(s.status.state==FeatureState::Warning);CheckResult(ex,m,FeatureState::Error,0);
    ex.distance.expression="7";d.MarkChanged(static_cast<size_t>(d.IndexOf(ex.id)));
    const auto start=m.FirstToRebuild(d);auto fork=m.Fork(start);auto copied=d.Clone();
    REQUIRE(fork.RebuildSlice(copied,static_cast<size_t>(-1),kernel::Model::Stopped::KeepShown,1.0));
    CheckResult(*copied.Find(ex.id),fork,FeatureState::Error,0);m.Adopt(std::move(fork),start);
    CHECK(m.Volume()==doctest::Approx(0));SafetyReload(d,ex.id,FeatureState::Error,0,"G04-suffix");
    wp->suppressed=false;d.MarkChanged(0);m.Rebuild(d);CheckResult(ex,m,FeatureState::Ok,700);
}
TEST_CASE("G08 invalid sketch expression cannot yield valid downstream solid") {
    doc::Document d;auto& s=AddSketch(d);auto c=s.sketch.AddPoint(d.Ids(),{0,0});auto circle=s.sketch.AddCircle(d.Ids(),c,5);sketch::Constraint r;r.type=sketch::ConstraintType::Radius;r.refs={circle};r.parameter={"r","5",Quantity::Length,5,{}};s.sketch.AddConstraint(d.Ids(),r);auto& ex=AddExtrude(d,s.id,"10");kernel::Model m;m.Rebuild(d);
    CheckResult(ex,m,FeatureState::Ok,250*kPi);s.sketch.constraints.back().parameter.expression="unknown_var";d.MarkChanged(0);m.Rebuild(d);CheckResult(ex,m,FeatureState::Error,0);SafetyReload(d,ex.id,FeatureState::Error,0,"G08");
}
TEST_CASE("G14 pattern cannot consume a removed cached source") {
    doc::Document d;auto& s=AddSketch(d);AddRect(d,s,{0,0},{20,10});AddExtrude(d,s.id,"5");auto& h=AddSketch(d);AddCircle(d,h,{5,5},1);auto& cut=AddExtrude(d,h.id,"5",doc::BooleanOp::Cut);const auto cutId=cut.id;
    auto f=std::make_unique<doc::PatternFeature>();f->sources={cutId};f->count1.expression="2";f->spacing1.expression="10";auto& pat=SafetyAdd(d,std::move(f));kernel::Model m;m.Rebuild(d);CheckResult(pat,m,FeatureState::Ok,1000-10*kPi);
    const auto idx=static_cast<size_t>(d.IndexOf(cutId));auto removed=d.Take(cutId);m.Rebuild(d);CheckResult(pat,m,FeatureState::Error,1000);SafetyReload(d,pat.id,FeatureState::Error,1000,"G14");
    d.Insert(std::move(removed),idx);m.Rebuild(d);CheckResult(pat,m,FeatureState::Ok,1000-10*kPi);
}
TEST_CASE("G13 nonpositive or microscopic radius cannot silently drop a ring contour") {
    for(const std::string bad:{"0","-2","0.0000001"}) {
        doc::Document d;auto& s=AddSketch(d);AddCircle(d,s,{0,0},5);auto c=s.sketch.AddPoint(d.Ids(),{0,0});auto circle=s.sketch.AddCircle(d.Ids(),c,2);sketch::Constraint r;r.type=sketch::ConstraintType::Radius;r.refs={circle};r.parameter={"r","2",Quantity::Length,2,{}};s.sketch.AddConstraint(d.Ids(),r);auto& ex=AddExtrude(d,s.id,"10");kernel::Model m;m.Rebuild(d);CheckResult(ex,m,FeatureState::Ok,210*kPi);
        s.sketch.constraints.back().parameter.expression=bad;d.MarkChanged(0);m.Rebuild(d);CHECK(s.status.state==FeatureState::Error);CheckResult(ex,m,FeatureState::Error,0);CHECK(s.sketch.RadiusOf(circle)==doctest::Approx(2));
        s.sketch.constraints.back().parameter.expression="2";d.MarkChanged(0);m.Rebuild(d);CheckResult(ex,m,FeatureState::Ok,210*kPi);
    }
}
TEST_CASE("G01 loft cannot silently fill an internal contour") {
    for(bool ring:{false,true}) {
        doc::Document d;auto& a=AddSketch(d);AddCircle(d,a,{0,0},5);if(ring) AddCircle(d,a,{0,0},2);
        auto p=SafetyPlane(d,"10");auto& b=AddSketch(d,p);AddCircle(d,b,{0,0},5);if(ring)AddCircle(d,b,{0,0},2);
        auto f=std::make_unique<doc::LoftFeature>();f->sections={a.id,b.id};f->ruled=true;auto& l=SafetyAdd(d,std::move(f));kernel::Model m;m.Rebuild(d);
        CheckResult(l,m,ring?FeatureState::Error:FeatureState::Ok,ring?0:250*kPi);
    }
}
TEST_CASE("G09 taper must reach specified axial depth or fail") {
    for(bool circle:{false,true})for(const std::string ang:{"20","30","45","60"}) {
        doc::Document d;auto& s=AddSketch(d);if(circle)AddCircle(d,s,{0,0},5);else AddRect(d,s,{-5,-5},{5,5});auto& ex=AddExtrude(d,s.id,"10");ex.taper.expression=ang;kernel::Model m;m.Rebuild(d);
        if(ang=="20"){CHECK(ex.status.state==FeatureState::Ok);auto b=m.BoundingBox();REQUIRE(b);CHECK(b->max.z==doctest::Approx(10).epsilon(1e-6));}
        else CheckResult(ex,m,FeatureState::Error,0);
    }
}
TEST_CASE("G15 slanted target must be reached, including distant and behind planes") {
    for(double z:{50.,5000.,-50.}) {
        doc::Document d;auto p=std::make_unique<doc::WorkPlaneFeature>();p->method=doc::WorkPlaneMethod::ThreePoints;p->points={{0,0,z},{1,0,z+1},{0,1,z}};auto& wp=SafetyAdd(d,std::move(p));auto& s=AddSketch(d);AddRect(d,s,{0,0},{10,10});auto& ex=AddExtrude(d,s.id,"10");ex.extent=doc::ExtentType::ToPlane;ex.toPlane=wp.id;kernel::Model m;m.Rebuild(d);
        CheckResult(ex,m,FeatureState::Ok,100*std::abs(z+5));auto b=m.BoundingBox();REQUIRE(b);CHECK(b->min.z==doctest::Approx(std::min(0.,z)).epsilon(1e-6));CHECK(b->max.z==doctest::Approx(std::max(0.,z+10)).epsilon(1e-6));
    }
}
TEST_CASE("G05 open STEP face has no material volume and no printable mesh export") {
    auto base=BRepPrimAPI_MakeCylinder(5,10).Shape();TopoDS_Face face;
    for(TopExp_Explorer e(base,TopAbs_FACE);e.More();e.Next()){auto f=TopoDS::Face(e.Current());if(BRepAdaptor_Surface(f).GetType()==GeomAbs_Cylinder)face=f;}
    REQUIRE(!face.IsNull());const auto dir=std::filesystem::temp_directory_path()/"bz-geometry-G05";std::filesystem::create_directories(dir);
    STEPControl_Writer wr;REQUIRE(wr.Transfer(face,STEPControl_AsIs)==IFSelect_RetDone);REQUIRE(wr.Write((dir/"open.step").string().c_str())==IFSelect_RetDone);
    auto r=kernel::ImportFile(dir/"open.step");REQUIRE(r);doc::Document d;auto& f=SafetyAdd(d,std::make_unique<doc::ImportFeature>(std::move(r->feature)));kernel::Model m;m.Rebuild(d);
    CHECK(f.status.state==FeatureState::Warning);CHECK(m.Volume()==doctest::Approx(0));auto props=m.Properties();REQUIRE(props);CHECK(props->area==doctest::Approx(100*kPi));CHECK(props->volume==doctest::Approx(0));
    CHECK_FALSE(m.ExportStl(dir/"bad.stl"));CHECK_FALSE(m.Export3mf(dir/"bad.3mf"));CHECK(m.ExportStep(dir/"ok.step"));
    std::filesystem::remove_all(dir);
}
TEST_CASE("G05 mixed solid and sheet component still reports material overlap") {
    kernel::Model m;
    auto box=BRepPrimAPI_MakeBox(10,10,10).Shape();
    auto shifted=BRepPrimAPI_MakeBox(gp_Pnt(8,0,0),10,10,10).Shape();
    auto remote=BRepPrimAPI_MakeBox(gp_Pnt(100,0,0),10,10,10).Shape();
    TopExp_Explorer open(remote,TopAbs_FACE);REQUIRE(open.More());
    BRep_Builder builder;TopoDS_Compound mixed;builder.MakeCompound(mixed);
    builder.Add(mixed,box);builder.Add(mixed,open.Current());
    auto& impl=m.EditImpl();impl.bodies.push_back({ObjectId{100},"mixed",mixed});impl.bodies.push_back({ObjectId{101},"solid",shifted});
    ++impl.revision;
    const auto& overlap=m.Interferences();REQUIRE(overlap.size()==1);
    CHECK(overlap.front().volume==doctest::Approx(200));
}
TEST_CASE("G12 incompatible external thread nominal is a real and cosmetic error") {
    for(bool cosmetic:{false,true})for(double size:{6.,8.}) {
        doc::Document d;auto& s=AddSketch(d);AddCircle(d,s,{0,0},3);AddExtrude(d,s.id,"10");auto f=std::make_unique<doc::ThreadFeature>();f->face=doc::CylinderTouch{{0,0,0},{0,0,1},3,{1,0,0}};f->pitch.expression="1.25";f->size=size;f->cosmetic=cosmetic;auto& t=SafetyAdd(d,std::move(f));kernel::Model m;m.Rebuild(d);
        if(size==8)CheckResult(t,m,FeatureState::Error,90*kPi);
        else{CHECK(t.status.state==FeatureState::Ok);if(!cosmetic) CHECK(m.Volume()<90*kPi-1);}
    }
}
TEST_CASE("G07 suppressed hole owner cannot transfer cut to unrelated body") {
    doc::Document d;auto& s=AddSketch(d);AddRect(d,s,{-5,-5},{5,5});auto& ex=AddExtrude(d,s.id,"5");const ObjectId owner=ex.id;auto p=SafetyPlane(d,"20");auto& t=AddSketch(d,p);AddRect(d,t,{-5,-5},{5,5});AddExtrude(d,t.id,"5");
    auto h=std::make_unique<doc::HoleFeature>();h->face={{0,0,1},{0,0,5}};h->centres={{0,0}};h->depth.expression="2";h->diameter.expression="2";auto& hole=SafetyAdd(d,std::move(h));kernel::Model m;m.Rebuild(d);
    CheckResult(hole,m,FeatureState::Ok,1000-2*kPi);CHECK(hole.targetBody==owner);CHECK(hole.Dependencies()==std::vector<ObjectId>{owner});
    SafetyReload(d,hole.id,FeatureState::Ok,1000-2*kPi,"G07-owner");
    doc::History undo;
    auto suppressed=ex.Clone();suppressed->suppressed=true;
    undo.Execute(d,doc::ReplaceFeature(std::move(suppressed),"Suppress owner"));m.Rebuild(d);CheckResult(hole,m,FeatureState::Error,500);CHECK(hole.face.point.z==doctest::Approx(5));CHECK(hole.targetBody==owner);
    SafetyReload(d,hole.id,FeatureState::Error,500,"G07-suppressed");
    // A pre-upgrade file without the owner field also must not jump to a
    // remote plane. There is no unique original picked face to migrate.
    auto legacy=d.Clone();legacy.FindAs<doc::HoleFeature>(hole.id)->targetBody={};legacy.MarkChanged(0);
    kernel::Model old;old.Rebuild(legacy);CheckResult(*legacy.Find(hole.id),old,FeatureState::Error,500);
    undo.Undo(d);m.Rebuild(d);CheckResult(hole,m,FeatureState::Ok,1000-2*kPi);
    undo.Redo(d);m.Rebuild(d);CheckResult(hole,m,FeatureState::Error,500);
    undo.Undo(d);m.Rebuild(d);
    auto* restored=d.FindAs<doc::ExtrudeFeature>(owner);REQUIRE(restored);restored->distance.expression="6";d.MarkChanged(static_cast<size_t>(d.IndexOf(owner)));m.Rebuild(d);CheckResult(hole,m,FeatureState::Ok,1100-2*kPi);CHECK(hole.face.point.z==doctest::Approx(6));CHECK(hole.targetBody==owner);
    auto removed=d.Take(owner);m.Rebuild(d);CheckResult(hole,m,FeatureState::Error,500);CHECK(hole.face.point.z==doctest::Approx(6));
    d.MarkChanged(static_cast<size_t>(d.IndexOf(hole.id)));
    const auto start=m.FirstToRebuild(d);auto fork=m.Fork(start);auto copied=d.Clone();fork.Rebuild(copied);m.Adopt(std::move(fork),start);CHECK(m.Volume()==doctest::Approx(500));
    (void)removed;
}
TEST_CASE("G06 a group cannot silently skip a drill inside the stock bounding box but outside its material") {
    doc::Document d;auto& s=AddSketch(d);AddCircle(d,s,{0,0},5);AddExtrude(d,s.id,"10");
    auto h=std::make_unique<doc::HoleFeature>();h->face={{0,0,1},{0,0,10}};h->centres={{0,0},{4.8,4.8}};h->diameter.expression="1";h->throughAll=true;
    auto& hole=SafetyAdd(d,std::move(h));kernel::Model m;m.Rebuild(d);
    CheckResult(hole,m,FeatureState::Error,250*kPi);
    hole.centres={{0,0},{3,0}};d.MarkChanged(static_cast<size_t>(d.IndexOf(hole.id)));m.Rebuild(d);CheckResult(hole,m,FeatureState::Ok,245*kPi);
}
TEST_CASE("G06 a single drill missing actual stock and a sketch group cannot claim success") {
    doc::Document d;auto& s=AddSketch(d);AddCircle(d,s,{0,0},5);auto& stock=AddExtrude(d,s.id,"10");
    auto h=std::make_unique<doc::HoleFeature>();h->face={{0,0,1},{0,0,10}};h->targetBody=stock.id;h->centres={{4.8,4.8}};h->diameter.expression="1";h->throughAll=true;
    auto& hole=SafetyAdd(d,std::move(h));kernel::Model m;m.Rebuild(d);CheckResult(hole,m,FeatureState::Error,250*kPi);
    doc::Document q;auto& profile=AddSketch(q);AddCircle(q,profile,{0,0},5);auto& solid=AddExtrude(q,profile.id,"10");auto p=SafetyPlane(q,"10");auto& centers=AddSketch(q,p);AddCircle(q,centers,{0,0},0.1);AddCircle(q,centers,{4.8,4.8},0.1);
    auto f=std::make_unique<doc::HoleFeature>();f->sketch=centers.id;f->targetBody=solid.id;f->throughAll=true;f->diameter.expression="1";auto& group=SafetyAdd(q,std::move(f));kernel::Model n;n.Rebuild(q);CheckResult(group,n,FeatureState::Error,250*kPi);
}
TEST_SUITE_END();
