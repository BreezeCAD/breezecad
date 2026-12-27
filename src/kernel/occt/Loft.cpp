#include "kernel/occt/Loft.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAlgoAPI_Check.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GC_MakeSegment.hxx>
#include <GeomAPI_ProjectPointOnCurve.hxx>
#include <GeomConvert.hxx>
#include <GeomFill_BSplineCurves.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_Circle.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <GProp_GProps.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Solid.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <Standard_Failure.hxx>
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <numbers>

namespace bz::kernel::occt {

Expected<TopoDS_Shape> MakeLoft(const std::vector<TopoDS_Wire>& outlines, bool ruled) {
    try {
        BRepOffsetAPI_ThruSections loft(/*isSolid=*/true, ruled);
        loft.CheckCompatibility(true);   // matches the outlines' starts, so the loft does not twist
        for (const TopoDS_Wire& w : outlines) loft.AddWire(w);
        loft.Build();
        if (!loft.IsDone()) return Error{"Лофт не строится через эти сечения"};
        const TopoDS_Shape result = loft.Shape();
        if (!BRepCheck_Analyzer(result).IsValid()) return Error{"Лофт получился некорректным"};
        return result;
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка лофта: {}", failure.GetMessageString())};
    }
}

namespace {
using Curve = Handle(Geom_BSplineCurve);
using Polygon = std::vector<gp_Pnt>;

// Conservative first guided-loft domain. Limits bound the number of sewn
// faces and the expensive final self-interference test. No fallback to a
// section-only loft when a selected guide cannot be honored.
constexpr double kContact = 1e-7;    // mm, section/guide contact
constexpr double kSew = 1e-6;       // mm
constexpr double kBoundary = 1e-5; // mm, final measured boundary check
constexpr std::size_t kMaxSections = 8, kMaxVertices = 16;

bool Finite(const gp_Pnt& p) {
    return std::isfinite(p.X()) && std::isfinite(p.Y()) && std::isfinite(p.Z());
}
Expected<Polygon> ReadPolygon(const TopoDS_Wire& wire) {
    if (wire.IsNull() || !BRep_Tool::IsClosed(wire) || !BRepCheck_Analyzer(wire).IsValid())
        return Error{"Лофт с направляющими: сечение должно быть замкнутым контуром"};
    Polygon points;
    for (BRepTools_WireExplorer it(wire); it.More(); it.Next()) {
        if (BRepAdaptor_Curve(it.Current()).GetType() != GeomAbs_Line)
            return Error{"Лофт с направляющими: пока поддерживаются сечения из прямых отрезков"};
        if (it.CurrentVertex().IsNull()) return Error{"Лофт с направляющими: повреждён контур сечения"};
        const gp_Pnt p = BRep_Tool::Pnt(it.CurrentVertex());
        if (!Finite(p)) return Error{"Лофт с направляющими: повреждён контур сечения"};
        points.push_back(p);
        if (points.size() > kMaxVertices) return Error{"Лофт с направляющими: слишком много вершин в сечении"};
    }
    std::size_t edges = 0;
    for (TopExp_Explorer it(wire, TopAbs_EDGE); it.More(); it.Next()) ++edges;
    if (points.size() < 3 || points.size() != edges) return Error{"Лофт с направляющими: повреждён контур сечения"};
    return points;
}
gp_Vec PolygonNormal(const Polygon& p) {
    gp_Vec n(0,0,0);
    for (std::size_t i = 0; i < p.size(); ++i)
        n += gp_Vec(p.front(),p[i]).Crossed(gp_Vec(p.front(),p[(i+1)%p.size()]));
    return n;
}
double Height(const gp_Pnt& p, const gp_Pnt& origin, const gp_Vec& axis) {
    return gp_Vec(origin,p).Dot(axis);
}
bool OrientConvex(Polygon& p, const gp_Pnt& origin, const gp_Vec& axis, double height) {
    for (const auto& v : p) if (std::abs(Height(v,origin,axis)-height) > kContact) return false;
    const double area = PolygonNormal(p).Dot(axis);
    if (!std::isfinite(area) || std::abs(area) <= 1e-8) return false;
    if (area < 0) std::reverse(p.begin()+1,p.end());
    // All vertices must lie in the same half-plane of each consistently
    // oriented edge, with a proper corner. This rejects self-crossing star
    // polygons as well as concave contours and collapsed/collinear sides.
    for (std::size_t i = 0; i < p.size(); ++i) {
        const auto j = (i+1)%p.size();const gp_Vec edge(p[i],p[j]);
        if (edge.Magnitude() < .001) return false;
        const double eps = kContact*edge.Magnitude();
        if (edge.Crossed(gp_Vec(p[i],p[(j+1)%p.size()])).Dot(axis) <= eps) return false;
        for (const auto& v : p) if (edge.Crossed(gp_Vec(p[i],v)).Dot(axis) < -eps) return false;
    }
    return true;
}
struct Guide {
    Curve curve;
    std::vector<std::size_t> vertex;
    std::vector<double> parameter;
    std::size_t column = 0;
};
Expected<Guide> ReadGuideCurve(const TopoDS_Wire& wire,const gp_Pnt& origin,const gp_Vec& axis) {
    if (wire.IsNull() || BRep_Tool::IsClosed(wire))
        return Error{"Направляющая лофта должна быть открытой кривой"};
    if (!BRepCheck_Analyzer(wire).IsValid()) return Error{"Направляющая лофта повреждена"};
    TopExp_Explorer it(wire,TopAbs_EDGE);
    if (!it.More()) return Error{"Направляющая лофта пуста"};
    const auto edge = TopoDS::Edge(it.Current());it.Next();
    if (it.More()) return Error{"Направляющая лофта: пока одна непрерывная кривая в каждом эскизе"};
    double first=0,last=0;
    const auto source=BRep_Tool::Curve(edge,first,last);
    if (source.IsNull() || !std::isfinite(first) || !std::isfinite(last) || !(last>first))
        return Error{"Направляющая лофта повреждена"};
    Guide out;
    out.curve=GeomConvert::CurveToBSplineCurve(new Geom_TrimmedCurve(source,first,last));
    if (out.curve.IsNull() || out.curve->NbPoles()<2) return Error{"Не удалось преобразовать направляющую лофта"};
    if (out.curve->NbPoles()>64 || out.curve->Degree()>8) return Error{"Направляющая лофта слишком сложная"};
    if (Height(out.curve->EndPoint(),origin,axis)<Height(out.curve->StartPoint(),origin,axis)) out.curve->Reverse();
    // Strict monotonicity of the axial B-spline control coordinates (and
    // positive weights) guarantees no return/crossing of an ordered section
    // plane. Conservative: curves with nonmonotone poles are not admitted.
    double previous=-std::numeric_limits<double>::infinity();
    for (int i=1;i<=out.curve->NbPoles();++i) {
        const gp_Pnt p=out.curve->Pole(i);const double h=Height(p,origin,axis),w=out.curve->Weight(i);
        if (!Finite(p) || !std::isfinite(h) || !std::isfinite(w) || w<=0 || !(h>previous+1e-10))
            return Error{"Направляющая лофта должна идти последовательно от первого сечения к последнему"};
        previous=h;
    }
    return out;
}

// A strictly axially monotone guide has a unique crossing of each plane.
// Endpoint ties are accepted only within the existing contact tolerance.
Expected<double> GuideParameterAtHeight(const Guide& g,double h,const gp_Pnt& origin,const gp_Vec& axis) {
    const double first=g.curve->FirstParameter(),last=g.curve->LastParameter();
    const double a=Height(g.curve->StartPoint(),origin,axis),b=Height(g.curve->EndPoint(),origin,axis);
    if(h<a-kContact || h>b+kContact) return Error{"Направляющая лофта должна пересекать каждое сечение"};
    double lo=first,hi=last;
    if(std::abs(h-a)<=kContact) hi=lo;
    else if(std::abs(h-b)<=kContact) lo=hi;
    else for(int n=0;n<80;++n) {
        const double mid=lo+(hi-lo)*.5;
        if(Height(g.curve->Value(mid),origin,axis)<h)lo=mid;else hi=mid;
    }
    const double t=lo+(hi-lo)*.5;
    if(std::abs(Height(g.curve->Value(t),origin,axis)-h)>kContact)
        return Error{"Направляющая лофта должна пересекать каждое сечение"};
    return t;
}

// The original polygons have already passed strict convexity. A contact in
// the interior of a straight edge is an exact subdivision of that edge.
// Find its unique plane crossing from the provably monotone rail, rather
// than approximating the rail by a polyline or resampling the section.
Expected<Polygon> SplitContacts(const Polygon& polygon,const std::vector<Guide>& guides,
                                const gp_Pnt& origin,const gp_Vec& axis) {
    const double h=Height(polygon.front(),origin,axis);
    std::vector<std::vector<std::pair<double,gp_Pnt>>> splits(polygon.size());
    for (const auto& g:guides) {
        auto parameter=GuideParameterAtHeight(g,h,origin,axis);if(!parameter)return parameter.GetError();
        const gp_Pnt contact=g.curve->Value(*parameter);
        bool existing=false;
        for(const auto& v:polygon)if(v.Distance(contact)<=kContact){existing=true;break;}
        if(existing)continue;
        std::optional<std::size_t> edge;double t=0;gp_Pnt split;
        for(std::size_t j=0;j<polygon.size();++j) {
            const auto& start=polygon[j];const auto& end=polygon[(j+1)%polygon.size()];
            const gp_Vec side(start,end);
            const double u=gp_Vec(start,contact).Dot(side)/side.SquareMagnitude();
            if(u<=0 || u>=1)continue;
            const gp_Pnt projected=start.Translated(side*u);
            if(projected.Distance(contact)>kContact)continue;
            if(edge)return Error{"Направляющая лофта неоднозначно пересекает сечение"};
            edge=j;t=u;split=projected;
        }
        if(!edge)return Error{"Направляющая лофта должна проходить по контуру каждого сечения"};
        splits[*edge].emplace_back(t,split);
    }
    Polygon expanded;
    for(std::size_t j=0;j<polygon.size();++j) {
        expanded.push_back(polygon[j]);
        auto& points=splits[j];
        std::sort(points.begin(),points.end(),[](const auto& a,const auto& b){return a.first<b.first;});
        for(const auto& [t,p]:points) {
            (void)t;
            if(expanded.back().Distance(p)<.001 || p.Distance(polygon[(j+1)%polygon.size()])<.001)
                return Error{"Направляющие лофта слишком близки друг к другу или к вершине"};
            expanded.push_back(p);
        }
    }
    if(expanded.size()>kMaxVertices)return Error{"Лофт с направляющими: слишком много вершин в сечении"};
    return expanded;
}

Status LocateGuide(Guide& out,const std::vector<Polygon>& polygons) {
    const double low=out.curve->FirstParameter(),high=out.curve->LastParameter();
    for (std::size_t s=0;s<polygons.size();++s) {
        std::optional<std::size_t> vertex;double t=0;
        for (std::size_t j=0;j<polygons[s].size();++j) {
            const auto& p=polygons[s][j];double distance=1e300,parameter=0;
            if (s==0) {distance=p.Distance(out.curve->StartPoint());parameter=low;}
            else if (s+1==polygons.size()) {distance=p.Distance(out.curve->EndPoint());parameter=high;}
            else {
                GeomAPI_ProjectPointOnCurve project(p,out.curve,low,high);
                if (project.NbPoints()>0) {distance=project.LowerDistance();parameter=project.LowerDistanceParameter();}
            }
            if (distance<=kContact) {
                if (vertex) return Error{"Направляющая лофта неоднозначно пересекает сечение"};
                vertex=j;t=parameter;
            }
        }
        if (!vertex) return Error{"Направляющая лофта должна проходить через вершину каждого сечения"};
        if (!out.parameter.empty() && !(t>out.parameter.back()+1e-12*(high-low)))
            return Error{"Направляющая лофта пересекает сечения не по порядку"};
        out.vertex.push_back(*vertex);out.parameter.push_back(t);
    }
    return Status::Ok();
}
Curve Line(const gp_Pnt& a,const gp_Pnt& b) {return GeomConvert::CurveToBSplineCurve(GC_MakeSegment(a,b).Value());}
Curve CopyCurve(const Curve& c,bool reversed=false) {
    auto d=Handle(Geom_BSplineCurve)::DownCast(c->Copy());
    if (reversed) d->Reverse();
    return d;
}
TopoDS_Face PolygonFace(const Polygon& p) {
    BRepBuilderAPI_MakePolygon w;for(const auto& v:p)w.Add(v);w.Close();
    return BRepBuilderAPI_MakeFace(w.Wire()).Face();
}
bool OnEdges(const TopoDS_Compound& edges,const gp_Pnt& p) {
    BRepExtrema_DistShapeShape d(BRepBuilderAPI_MakeVertex(p).Vertex(),edges);
    return d.IsDone() && d.NbSolution()>0 && d.Value()<=kBoundary;
}
struct GuidedSolid {
    TopoDS_Solid solid;
    TopoDS_Compound edges;
};
Expected<GuidedSolid> FinishGuidedSolid(BRepBuilderAPI_Sewing& sew,const std::vector<Guide>& guides) {
    sew.Perform();const auto shellShape=sew.SewedShape();
    if (shellShape.IsNull() || sew.NbFreeEdges()!=0 || sew.NbMultipleEdges()!=0 || shellShape.ShapeType()!=TopAbs_SHELL)
        return Error{"Лофт с направляющими не образовал замкнутое тело"};
    auto solid=BRepBuilderAPI_MakeSolid(TopoDS::Shell(shellShape)).Solid();
    if (!BRepLib::OrientClosedSolid(solid) || !BRepCheck_Analyzer(solid).IsValid() || !BRepAlgoAPI_Check(solid,true,true).IsValid())
        return Error{"Лофт с направляющими получился некорректным или самопересекающимся"};
    GProp_GProps props;BRepGProp::VolumeProperties(solid,props);
    if (!std::isfinite(props.Mass()) || props.Mass()<=0) return Error{"Лофт с направляющими не имеет объёма"};
    // Independent final contact checks against the actual resulting
    // *edges*, not the volume or a rendered tessellation.
    BRep_Builder builder;TopoDS_Compound edges;builder.MakeCompound(edges);
    for (TopExp_Explorer it(solid,TopAbs_EDGE);it.More();it.Next())builder.Add(edges,it.Current());
    for (const auto& g:guides) for (std::size_t s=0;s+1<g.parameter.size();++s)
        for (int i=0;i<=8;++i) {
            const double t=g.parameter[s]+(g.parameter[s+1]-g.parameter[s])*i/8.;
            if (!OnEdges(edges,g.curve->Value(t)))return Error{"Направляющая не совпала с границей построенного лофта"};
        }
    return GuidedSolid{solid,edges};
}

constexpr double kTau=2*std::numbers::pi_v<double>;
std::optional<gp_Circ> FullCircle(const TopoDS_Wire& wire) {
    if(wire.IsNull() || !BRep_Tool::IsClosed(wire) || !BRepCheck_Analyzer(wire).IsValid())return std::nullopt;
    TopExp_Explorer it(wire,TopAbs_EDGE);if(!it.More())return std::nullopt;
    const BRepAdaptor_Curve c(TopoDS::Edge(it.Current()));it.Next();
    if(it.More() || c.GetType()!=GeomAbs_Circle ||
       std::abs(c.LastParameter()-c.FirstParameter()-kTau)>1e-10)return std::nullopt;
    return c.Circle();
}
gp_Pnt CirclePoint(const gp_Pnt& center,const gp_Vec& x,const gp_Vec& y,double r,double angle) {
    return center.Translated(x*(r*std::cos(angle))+y*(r*std::sin(angle)));
}
Curve CircleArc(const gp_Circ& circle,double a,double b) {
    return GeomConvert::CurveToBSplineCurve(new Geom_TrimmedCurve(new Geom_Circle(circle),a,b));
}
Expected<TopoDS_Shape> MakeGuidedCircles(const std::vector<gp_Circ>& profiles,const std::vector<TopoDS_Wire>& wires) {
    if(wires.size()>kMaxVertices)return Error{"Лофт: слишком много направляющих для вершин сечений"};
    auto origin=profiles.front().Location();
    gp_Vec axis(profiles.front().Axis().Direction());
    if(Height(profiles[1].Location(),origin,axis)<0)axis.Reverse();
    const gp_Vec x(profiles.front().XAxis().Direction()),y=axis.Crossed(x);
    double previous=-1,minRadius=std::numeric_limits<double>::infinity();
    std::vector<gp_Circ> circles;
    for(const auto& c:profiles) {
        const auto center=c.Location();const double h=Height(center,origin,axis),r=c.Radius();
        if(!Finite(center) || !std::isfinite(r) || r<.001 || !(h>previous+kContact) ||
           gp_Vec(c.Axis().Direction()).Crossed(axis).Magnitude()*r>kContact ||
           gp_Vec(origin,center).Crossed(axis).Magnitude()>kContact)
            return Error{"Круговые сечения лофта должны быть соосными и идти по порядку"};
        previous=h;minRadius=std::min(minRadius,r);
        circles.emplace_back(gp_Ax2(center,gp_Dir(axis),gp_Dir(x)),r);
    }
    struct RailAngle { Guide guide; double angle; };
    std::vector<RailAngle> sorted;
    for(const auto& wire:wires) {
        auto g=ReadGuideCurve(wire,origin,axis);if(!g)return g.GetError();
        const gp_Vec fromCenter(origin,g->curve->StartPoint());
        const double cx=fromCenter.Dot(x),cy=fromCenter.Dot(y);
        double angle=std::atan2(cy,cx);if(angle<0)angle+=kTau;
        const gp_Vec radial=x*std::cos(angle)+y*std::sin(angle);
        const gp_Vec tangent=axis.Crossed(radial);
        // Keep all poles in a radial half-plane. We do not silently support
        // twisting around the axis, nor angularly varying contact.
        for(int p=1;p<=g->curve->NbPoles();++p) {
            const gp_Vec v(origin,g->curve->Pole(p));
            if(std::abs(v.Dot(tangent))>kContact || v.Dot(radial)<.001)
                return Error{"Направляющая кругового лофта должна лежать в одной радиальной полуплоскости"};
        }
        for(std::size_t s=0;s<circles.size();++s) {
            const auto& c=circles[s];
            const double h=Height(c.Location(),origin,axis);
            auto parameter=GuideParameterAtHeight(*g,h,origin,axis);if(!parameter)return parameter.GetError();
            const auto contact=CirclePoint(c.Location(),x,y,c.Radius(),angle);
            const auto p=g->curve->Value(*parameter);
            if(p.Distance(contact)>kContact ||
               (s==0 && p.Distance(g->curve->StartPoint())>kContact) ||
               (s+1==circles.size() && p.Distance(g->curve->EndPoint())>kContact) ||
               (!g->parameter.empty() && !(*parameter>g->parameter.back())))
                return Error{"Направляющая лофта должна проходить по контуру каждого сечения"};
            g->parameter.push_back(*parameter);
        }
        sorted.push_back({std::move(*g),angle});
    }
    std::sort(sorted.begin(),sorted.end(),[](const auto& a,const auto& b){return a.angle<b.angle;});
    std::vector<double> angles;std::vector<Guide> guides;
    for(std::size_t i=0;i<sorted.size();++i) {
        const double a=sorted[i].angle,b=i+1<sorted.size()?sorted[i+1].angle:sorted.front().angle+kTau;
        const double span=b-a;
        if(span*minRadius<.001)return Error{"Направляющие лофта слишком близки друг к другу или к вершине"};
        // Exact rational arc intervals at most pi/2. Additional seams are
        // deterministic subdivisions of the gaps between actual guides.
        const auto n=std::max(1,static_cast<int>(std::ceil(span/(kTau/4)-1e-12)));
        sorted[i].guide.column=angles.size();guides.push_back(std::move(sorted[i].guide));
        for(int j=0;j<n;++j)angles.push_back(a+span*j/n);
    }
    if(angles.size()>kMaxVertices)return Error{"Лофт с направляющими: слишком много вершин в сечении"};
    const std::size_t count=angles.size();
    std::vector<std::vector<Curve>> arcs;
    for(const auto& c:circles) {
        std::vector<Curve> section;
        for(std::size_t j=0;j<count;++j) {
            const double end=j+1<count?angles[j+1]:angles.front()+kTau;
            section.push_back(CircleArc(c,angles[j],end));
        }
        arcs.push_back(std::move(section));
    }
    BRepBuilderAPI_Sewing sew(kSew);
    for(const auto s:{std::size_t{0},circles.size()-1}) {
        BRepBuilderAPI_MakeWire wire;
        for(const auto& c:arcs[s])wire.Add(BRepBuilderAPI_MakeEdge(c).Edge());
        if(!wire.IsDone())return Error{"Лофт с направляющими не образовал замкнутое тело"};
        BRepBuilderAPI_MakeFace face(wire.Wire());if(!face.IsDone())return Error{"Лофт с направляющими не образовал замкнутое тело"};
        sew.Add(face.Face());
    }
    for(std::size_t s=0;s+1<circles.size();++s) {
        std::vector<Curve> rails(count);
        for(std::size_t j=0;j<count;++j)rails[j]=Line(arcs[s][j]->StartPoint(),arcs[s+1][j]->StartPoint());
        for(const auto& g:guides) {
            auto segment=CopyCurve(g.curve);segment->Segment(g.parameter[s],g.parameter[s+1]);rails[g.column]=segment;
        }
        for(std::size_t j=0;j<count;++j) {
            const auto k=(j+1)%count;
            GeomFill_BSplineCurves fill(CopyCurve(arcs[s][j]),CopyCurve(rails[k]),CopyCurve(arcs[s+1][j],true),
                                        CopyCurve(rails[j],true),GeomFill_StretchStyle);
            BRepBuilderAPI_MakeFace face(fill.Surface(),kContact);
            if(!face.IsDone())return Error{"Не удалось построить поверхность между направляющими лофта"};
            sew.Add(face.Face());
        }
    }
    auto result=FinishGuidedSolid(sew,guides);if(!result)return result.GetError();
    // Independently check the original analytic circles themselves, rather
    // than sampling only fitted/split curves or their seam points.
    for(const auto& c:profiles)for(int n=0;n<64;++n)
        if(!OnEdges(result->edges,CirclePoint(c.Location(),gp_Vec(c.XAxis().Direction()),
                                              gp_Vec(c.YAxis().Direction()),c.Radius(),kTau*n/64.)))
            return Error{"Сечение не совпало с границей построенного лофта"};
    return result->solid;
}
} // namespace

Expected<TopoDS_Shape> MakeGuidedLoft(const std::vector<TopoDS_Wire>& outlines,const std::vector<TopoDS_Wire>& guideWires) {
    try {
        if (outlines.size()<2 || outlines.size()>kMaxSections || guideWires.empty())
            return Error{"Лофт с направляющими: нужны от двух до восьми сечений и хотя бы одна направляющая"};
        std::vector<gp_Circ> circles;
        for(const auto& outline:outlines)if(auto c=FullCircle(outline))circles.push_back(*c);
        if(circles.size()==outlines.size())return MakeGuidedCircles(circles,guideWires);
        if(!circles.empty())return Error{"Лофт с направляющими пока не поддерживает смешанные круговые и многоугольные сечения"};
        std::vector<Polygon> polygons;
        for (const auto& outline:outlines) {
            auto p=ReadPolygon(outline);if(!p)return p.GetError();
            if (!polygons.empty() && p->size()!=polygons.front().size())
                return Error{"Лофт с направляющими: сечения должны иметь одинаковое число вершин"};
            polygons.push_back(std::move(*p));
        }
        if (guideWires.size()>kMaxVertices) return Error{"Лофт: слишком много направляющих для вершин сечений"};
        const auto origin=polygons.front().front();gp_Vec axis=PolygonNormal(polygons.front());
        if (axis.Magnitude()<=1e-8) return Error{"Лофт: вырожденное первое сечение"};
        axis.Normalize();
        if (Height(polygons[1].front(),origin,axis)<0) axis.Reverse();
        double previous=-1;
        for (auto& p:polygons) {
            const double h=Height(p.front(),origin,axis);
            if (!(h>previous+kContact) || !OrientConvex(p,origin,axis,h))
                return Error{"Лофт с направляющими: сечения должны быть выпуклыми, в параллельных плоскостях по порядку"};
            previous=h;
        }
        std::vector<Guide> guides;
        for (const auto& wire:guideWires) {
            auto g=ReadGuideCurve(wire,origin,axis);if(!g)return g.GetError();
            guides.push_back(std::move(*g));
        }
        for(auto& polygon:polygons) {
            auto expanded=SplitContacts(polygon,guides,origin,axis);if(!expanded)return expanded.GetError();
            polygon=std::move(*expanded);
        }
        const auto count=polygons.front().size();
        for(const auto& p:polygons)if(p.size()!=count)
            return Error{"Лофт с направляющими: сечения должны иметь одинаковое число вершин после разбиения"};
        if(guides.size()>count)return Error{"Лофт: слишком много направляющих для вершин сечений"};
        std::vector<bool> used(count);
        for (auto& g:guides) {
            if(auto status=LocateGuide(g,polygons);!status)return status.GetError();
            const auto& anchor=guides.front();
            g.column=(g.vertex.front()+count-anchor.vertex.front())%count;
            for (std::size_t s=0;s<polygons.size();++s)
                if ((g.vertex[s]+count-anchor.vertex[s])%count!=g.column)
                    return Error{"Направляющие лофта пересекают несовместимые вершины сечений"};
            if (used[g.column]) return Error{"Вершина сечения лофта не может иметь две направляющие"};
            used[g.column]=true;
        }
        for (std::size_t s=0;s<polygons.size();++s) {
            auto& p=polygons[s];std::rotate(p.begin(),p.begin()+static_cast<std::ptrdiff_t>(guides.front().vertex[s]),p.end());
        }
        BRepBuilderAPI_Sewing sew(kSew);sew.Add(PolygonFace(polygons.front()));sew.Add(PolygonFace(polygons.back()));
        for (std::size_t s=0;s+1<polygons.size();++s) {
            const auto& a=polygons[s];const auto& b=polygons[s+1];
            std::vector<Curve> rails(count);
            for (std::size_t j=0;j<count;++j) rails[j]=Line(a[j],b[j]);
            for (const auto& g:guides) {
                auto segment=CopyCurve(g.curve);segment->Segment(g.parameter[s],g.parameter[s+1]);
                rails[g.column]=segment;
            }
            for (std::size_t j=0;j<count;++j) {
                const auto k=(j+1)%count;
                // Four actual BSpline boundaries: lower section edge, rail
                // at its end, upper section edge, rail at its start. The
                // verified StretchStyle interpolates all four. This is a
                // piecewise patch loft (C0 at section seams), not AddWire.
                GeomFill_BSplineCurves fill(Line(a[j],a[k]),CopyCurve(rails[k]),Line(b[k],b[j]),
                                            CopyCurve(rails[j],true),GeomFill_StretchStyle);
                BRepBuilderAPI_MakeFace face(fill.Surface(),kContact);
                if (!face.IsDone()) return Error{"Не удалось построить поверхность между направляющими лофта"};
                sew.Add(face.Face());
            }
        }
        auto result=FinishGuidedSolid(sew,guides);if(!result)return result.GetError();
        const auto& edges=result->edges;
        for (const auto& p:polygons) for (std::size_t j=0;j<p.size();++j) {
            const gp_Pnt mid((p[j].XYZ()+p[(j+1)%p.size()].XYZ())*.5);
            if (!OnEdges(edges,p[j]) || !OnEdges(edges,mid))return Error{"Сечение не совпало с границей построенного лофта"};
        }
        return result->solid;
    } catch (const Standard_Failure& failure) {
        return Error{std::format("Ошибка лофта с направляющими: {}",failure.GetMessageString())};
    }
}

} // namespace bz::kernel::occt
