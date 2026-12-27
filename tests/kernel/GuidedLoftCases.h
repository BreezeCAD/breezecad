#pragma once
// Synthetic independent kernel tests shared by bz_tests and the small native
// guided-loft spike. No user geometry, no reliance on displayed tessellation.
#include "kernel/occt/Loft.h"
#include <BRepAlgoAPI_Check.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRep_Builder.hxx>
#include <BRepTools.hxx>
#include <TopoDS_Compound.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_Circle.hxx>
#include <GC_MakeSegment.hxx>
#include <numbers>
#include <GProp_GProps.hxx>
#include <gp_Ax1.hxx>
#include <gp_Trsf.hxx>
#include <NCollection_Array1.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <doctest.h>
#include <array>
#include <cmath>
#include <vector>

namespace {
using GuidedPoints=std::array<gp_Pnt,4>;
GuidedPoints GuideSquare(double z,double shift=0) {
    return {{{-2,-2,z},{2+shift,-2,z},{2,2,z},{-2,2,z}}};
}
TopoDS_Wire GuidePolygon(const GuidedPoints& p) {
    BRepBuilderAPI_MakePolygon w;for(const auto& v:p)w.Add(v);w.Close();return w.Wire();
}
Handle(Geom_BezierCurve) GuideBend(gp_Pnt a,gp_Pnt b,double dx=3,double z1=10./3,double z2=20./3,double dy=0) {
    NCollection_Array1<gp_Pnt> ps(1,4);ps.SetValue(1,a);
    ps.SetValue(2,gp_Pnt(a.X()+dx,a.Y()+dy,z1));ps.SetValue(3,gp_Pnt(b.X()+dx,b.Y()+dy,z2));ps.SetValue(4,b);
    return new Geom_BezierCurve(ps);
}
TopoDS_Wire GuideWire(const Handle(Geom_Curve)& curve) {return BRepBuilderAPI_MakeWire(BRepBuilderAPI_MakeEdge(curve).Edge()).Wire();}
double GuideVolume(const TopoDS_Shape& solid) {GProp_GProps p;BRepGProp::VolumeProperties(solid,p);return p.Mass();}
double GuideEdgeError(const TopoDS_Shape& solid,const Handle(Geom_Curve)& curve) {
    double maxDev=0;
    for(int s=0;s<=32;++s){
        const double t=curve->FirstParameter()+(curve->LastParameter()-curve->FirstParameter())*s/32.;
        const auto v=BRepBuilderAPI_MakeVertex(curve->Value(t)).Vertex();double best=1e9;
        for(TopExp_Explorer it(solid,TopAbs_EDGE);it.More();it.Next()){
            BRepExtrema_DistShapeShape d(v,it.Current());if(d.IsDone())best=std::min(best,d.Value());
        }
        maxDev=std::max(maxDev,best);
    }
    return maxDev;
}
void CheckCircularSolidSurface(const TopoDS_Shape& solid,double r0,double r1) {
    // Independent analytic sections of cylinder/frustum, bidirectional
    // sampled surface comparison in addition to independently known volume.
    BRep_Builder builder;TopoDS_Compound faces;builder.MakeCompound(faces);
    for(TopExp_Explorer it(solid,TopAbs_FACE);it.More();it.Next())builder.Add(faces,it.Current());
    double forward=0,reverse=0;int samples=0;
    for(double z:{1.,5.,9.})for(int n=0;n<32;++n) {
        double a=2*std::numbers::pi_v<double>*n/32.,r=r0+(r1-r0)*z/10.;
        auto p=BRepBuilderAPI_MakeVertex(gp_Pnt(r*std::cos(a),r*std::sin(a),z)).Vertex();
        BRepExtrema_DistShapeShape d(p,faces);REQUIRE(d.IsDone());forward=std::max(forward,d.Value());
    }
    for(TopExp_Explorer it(solid,TopAbs_FACE);it.More();it.Next()) {
        auto face=TopoDS::Face(it.Current());BRepAdaptor_Surface surface(face);double u0,u1,v0,v1;
        BRepTools::UVBounds(face,u0,u1,v0,v1);
        for(int i=1;i<4;++i)for(int j=1;j<4;++j) {
            gp_Pnt p=surface.Value(u0+(u1-u0)*i/4.,v0+(v1-v0)*j/4.);
            if(p.Z()<=1e-7||p.Z()>=10-1e-7)continue; // end caps, not lateral surfaces
            reverse=std::max(reverse,std::abs(std::hypot(p.X(),p.Y())-(r0+(r1-r0)*p.Z()/10.)));++samples;
        }
    }
    CHECK(samples>=36);CHECK(forward<=1e-5);CHECK(reverse<=1e-5);
}
void CheckGuidedSolid(const TopoDS_Shape& solid,double expected) {
    CHECK(solid.ShapeType()==TopAbs_SOLID);
    CHECK(BRepCheck_Analyzer(solid).IsValid());
    CHECK(BRepAlgoAPI_Check(solid,true,true).IsValid());
    CHECK(GuideVolume(solid)==doctest::Approx(expected).epsilon(1e-6));
}
} // namespace

TEST_SUITE_BEGIN("fast");
TEST_CASE("guided loft kernel: equal sections actually follow one or two curved boundary rails") {
    const auto bottom=GuideSquare(0),top=GuideSquare(10);
    const std::vector<TopoDS_Wire> sections{GuidePolygon(bottom),GuidePolygon(top)};
    const auto a=GuideBend(bottom[1],top[1]),b=GuideBend(bottom[2],top[2]);
    auto plain=bz::kernel::occt::MakeLoft(sections,false);REQUIRE(plain);
    CHECK(GuideVolume(*plain)==doctest::Approx(160));
    auto single=bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(a)});REQUIRE(single);
    // δ(t)=9t(1−t); square area =16+2δ, height10 → 190 mm³.
    CheckGuidedSolid(*single,190);CHECK(GuideEdgeError(*single,a)<=1e-5);
    auto reversed=bz::kernel::occt::MakeGuidedLoft(sections,{TopoDS::Wire(GuideWire(a).Reversed())});REQUIRE(reversed);
    CHECK(GuideVolume(*reversed)==doctest::Approx(190));CHECK(GuideEdgeError(*reversed,a)<=1e-5);
    auto pair=bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(a),GuideWire(b)});REQUIRE(pair);
    // Both right vertices shift: A=16+4δ → 220 mm³.
    CheckGuidedSolid(*pair,220);CHECK(GuideEdgeError(*pair,a)<=1e-5);CHECK(GuideEdgeError(*pair,b)<=1e-5);
}
TEST_CASE("guided loft kernel: physically reversed curve on translated rotated sections") {
    auto bottom=GuideSquare(0),top=GuideSquare(10);
    auto rail=GuideBend(bottom[1],top[1]);
    gp_Trsf rotation,translation;
    rotation.SetRotation(gp_Ax1(gp_Pnt(0,0,0),gp_Dir(1,2,3)),0.91);
    translation.SetTranslation(gp_Vec(10,-20,30));
    const gp_Trsf tr=translation*rotation;
    for(auto& p:bottom)p.Transform(tr);
    for(auto& p:top)p.Transform(tr);
    rail->Transform(tr);
    rail->Reverse(); // reverse the underlying curve, not merely the edge orientation
    auto result=bz::kernel::occt::MakeGuidedLoft({GuidePolygon(bottom),GuidePolygon(top)},{GuideWire(rail)});
    REQUIRE(result);
    CheckGuidedSolid(*result,190);
    CHECK(GuideEdgeError(*result,rail)<=1e-5);
}
TEST_CASE("guided loft kernel: ordered middle section lies exactly on rail") {
    const auto bottom=GuideSquare(0),middle=GuideSquare(5,2.25),top=GuideSquare(10);
    const auto rail=GuideBend(bottom[1],top[1]);
    const std::vector<TopoDS_Wire> sections{GuidePolygon(bottom),GuidePolygon(middle),GuidePolygon(top)};
    auto result=bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(rail)});REQUIRE(result);
    CheckGuidedSolid(*result,190);CHECK(GuideEdgeError(*result,rail)<=1e-5);
    const std::vector<TopoDS_Wire> missed{GuidePolygon(bottom),GuidePolygon(GuideSquare(5,2)),GuidePolygon(top)};
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(missed,{GuideWire(rail)}));
    const std::vector<TopoDS_Wire> unordered{GuidePolygon(bottom),GuidePolygon(top),GuidePolygon(middle)};
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(unordered,{GuideWire(rail)}));
}
TEST_CASE("guided loft kernel: exact circular sections and real curved radial rail") {
    const double angle=.37;
    auto circle=[](double z,double r,gp_Pnt center=gp_Pnt(0,0,0)) {
        center.SetZ(z);return GuideWire(new Geom_Circle(gp_Ax2(center,gp_Dir(0,0,1)),r));
    };
    auto radial=[&](double r,double z){return gp_Pnt(r*std::cos(angle),r*std::sin(angle),z);};
    auto straight=GC_MakeSegment(radial(2,0),radial(2,10)).Value();
    const auto bottom=circle(0,2),top=circle(10,2);
    auto cylinder=bz::kernel::occt::MakeGuidedLoft({bottom,top},{GuideWire(straight)});
    REQUIRE(cylinder);CheckGuidedSolid(*cylinder,40*std::numbers::pi_v<double>);CheckCircularSolidSurface(*cylinder,2,2);
    const auto rail=GuideBend(radial(2,0),radial(2,10),.75*std::cos(angle),10./3,20./3,.75*std::sin(angle));
    auto curved=bz::kernel::occt::MakeGuidedLoft({bottom,top},{GuideWire(rail)});REQUIRE(curved);
    CHECK(BRepCheck_Analyzer(*curved).IsValid());CHECK(BRepAlgoAPI_Check(*curved,true,true).IsValid());
    CHECK(GuideVolume(*curved)>GuideVolume(*cylinder)+1.0);CHECK(GuideEdgeError(*curved,rail)<=1e-5);
    for(double z:{0.,10.}) {
        Handle(Geom_Circle) reference=new Geom_Circle(gp_Ax2(gp_Pnt(0,0,z),gp_Dir(0,0,1)),2);
        CHECK(GuideEdgeError(*curved,reference)<=1e-5);
    }
    auto coneRail=GC_MakeSegment(radial(2,0),radial(3,10)).Value();
    auto frustum=bz::kernel::occt::MakeGuidedLoft({bottom,circle(10,3)},{GuideWire(coneRail)});REQUIRE(frustum);
    CheckGuidedSolid(*frustum,190*std::numbers::pi_v<double>/3);CheckCircularSolidSurface(*frustum,2,3);
    const auto opposite=GuideBend({-2*std::cos(angle),-2*std::sin(angle),0},
                               {-2*std::cos(angle),-2*std::sin(angle),10},
                               -.75*std::cos(angle),10./3,20./3,-.75*std::sin(angle));
    auto pair=bz::kernel::occt::MakeGuidedLoft({bottom,top},{GuideWire(rail),GuideWire(opposite)});REQUIRE(pair);
    auto reordered=bz::kernel::occt::MakeGuidedLoft({bottom,top},{GuideWire(opposite),GuideWire(rail)});REQUIRE(reordered);
    CHECK(GuideVolume(*pair)==doctest::Approx(GuideVolume(*reordered)).epsilon(1e-8));
    CHECK(GuideVolume(*pair)>GuideVolume(*curved));CHECK(GuideEdgeError(*pair,rail)<=1e-5);
    CHECK(GuideEdgeError(*pair,opposite)<=1e-5);
    auto middle=circle(5,2+.75*.75);
    auto through=bz::kernel::occt::MakeGuidedLoft({bottom,middle,top},{GuideWire(rail)});REQUIRE(through);
    CHECK(BRepCheck_Analyzer(*through).IsValid());CHECK(GuideEdgeError(*through,rail)<=1e-5);
    Handle(Geom_Circle) tilted=new Geom_Circle(gp_Ax2(gp_Pnt(0,0,10),gp_Dir(.001,0,1)),2);
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft({bottom,GuideWire(tilted)},{GuideWire(rail)}));
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft({bottom,circle(10,2,{.1,0,0})},{GuideWire(rail)}));
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft({bottom,top},{GuideWire(GuideBend(radial(2,0),{0,2,10}))}));
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft({bottom,top},{GuideWire(GuideBend(radial(2.001,0),radial(2,10)))}));
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft({bottom,top},{GuideWire(rail),GuideWire(rail)}));
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft({bottom,GuidePolygon(GuideSquare(10))},{GuideWire(rail)}));
}
TEST_CASE("guided loft kernel: exact guide contact inside straight section edges") {
    const auto bottom=GuideSquare(0),top=GuideSquare(10);
    const std::vector<TopoDS_Wire> sections{GuidePolygon(bottom),GuidePolygon(top)};
    // Contact on the middle of right edge, not its original endpoints.
    const auto rail=GuideBend({2,0,0},{2,0,10});
    auto result=bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(rail)});
    REQUIRE(result);
    CheckGuidedSolid(*result,190);
    CHECK(GuideEdgeError(*result,rail)<=1e-5);
    const auto a=GuideBend({2,-1,0},{2,-1,10}),b=GuideBend({2,1,0},{2,1,10});
    // Two interior rails shift a 2mm central strip plus two triangular
    // side strips; A=16+3δ, independent integral gives 205 mm³.
    for(const auto& guides:std::vector<std::vector<TopoDS_Wire>>{{GuideWire(a),GuideWire(b)},
                                                            {GuideWire(b),GuideWire(a)}}) {
        auto pair=bz::kernel::occt::MakeGuidedLoft(sections,guides);REQUIRE(pair);
        CheckGuidedSolid(*pair,205);
        CHECK(GuideEdgeError(*pair,a)<=1e-5);CHECK(GuideEdgeError(*pair,b)<=1e-5);
    }
    auto middle=GuideSquare(5);middle[1].SetX(4.25);middle[2].SetX(4.25);
    auto spanning=bz::kernel::occt::MakeGuidedLoft({sections[0],GuidePolygon(middle),sections[1]},{GuideWire(rail)});
    REQUIRE(spanning);CHECK(BRepCheck_Analyzer(*spanning).IsValid());CHECK(GuideEdgeError(*spanning,rail)<=1e-5);
    auto near=GuideBend({2,-1.9999,0},{2,-1.9999,10});
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(near)}));
    // Exact miss beyond 1e-7 mm must not be snapped to the outline.
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(GuideBend({2.001,0,0},{2.001,0,10}))}));
    // A guide changes contact order relative to another guide: ambiguous.
    const auto lower=GuideBend({2,-1,0},{2,1,10});
    const auto upper=GuideBend({2,1,0},{2,-1,10});
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(lower),GuideWire(upper)}));
    // Vertex-to-interior contact changes the section's segmentation.
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(GuideBend(bottom[1],{2,0,10}))}));
}
TEST_CASE("guided loft kernel: incompatible guides are refused instead of ignored") {
    const auto bottom=GuideSquare(0),top=GuideSquare(10);
    const std::vector<TopoDS_Wire> sections{GuidePolygon(bottom),GuidePolygon(top)};
    const auto a=GuideBend(bottom[1],top[1]);
    const auto wrong=GuideBend(bottom[2],top[3]);
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(a),GuideWire(wrong)}));
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(a),GuideWire(a)}));
    // Endpoint off the original outline.
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(GuideBend({0,-1.99,0},{0,-2,10}))}));
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(GuideBend(bottom[1],top[1],3,8,2))}));
    // Correct endpoint indices but a rail crosses the neighbouring default
    // rail in the middle; a valid-looking end section cannot hide this.
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(GuideBend(bottom[1],top[1],0,10./3,20./3,6))}));
    NCollection_Array1<gp_Pnt> excessive(1,10);
    for(int i=1;i<=10;++i)excessive.SetValue(i,{2,-2,10.*(i-1)/9.});
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft(sections,{GuideWire(new Geom_BezierCurve(excessive))}));
    auto tilted=top;tilted[2].SetZ(11);
    CHECK_FALSE(bz::kernel::occt::MakeGuidedLoft({GuidePolygon(bottom),GuidePolygon(tilted)},{GuideWire(a)}));
}
TEST_SUITE_END();
