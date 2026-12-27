#include "render/Viewport.h"
#include "render/ViewportBodies.h"

#include "core/FaultGuard.h"
#include "core/Log.h"
#include "core/Profile.h"
#include "kernel/occt/Import.h"
#include "kernel/occt/EdgeMatch.h"
#include "kernel/occt/FaceMatch.h"
#include "kernel/occt/Measure.h"
#include "kernel/occt/ModelImpl.h"
#include "kernel/occt/Section.h"
#include "render/FloorShadow.h"
#include "render/PhotoPixels.h"
#include "render/TexturedFaces.h"
#include "core/Image.h"

#include <AIS_InteractiveContext.hxx>
#include <Graphic3d_ArrayOfTriangles.hxx>
#include <Graphic3d_AspectFillArea3d.hxx>
#include <Graphic3d_Group.hxx>
#include <Graphic3d_LightSet.hxx>
#include <Graphic3d_ShaderObject.hxx>
#include <Graphic3d_ShaderProgram.hxx>
#include <Prs3d_Presentation.hxx>
#include <BRepLib.hxx>
#include <Graphic3d_SequenceOfHClipPlane.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <TopExp_Explorer.hxx>
#include <map>
#include <AIS_ColoredDrawer.hxx>
#include <AIS_ColoredShape.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <AIS_Shape.hxx>
#include <BRepTools.hxx>
#include <BRep_Tool.hxx>
#include <gp_Cylinder.hxx>
#include <Aspect_DisplayConnection.hxx>
#include <Aspect_NeutralWindow.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <GeomAbs_Shape.hxx>
#include <Graphic3d_Camera.hxx>
#include <Image_AlienPixMap.hxx>
#include <V3d_ImageDumpOptions.hxx>
#include <Graphic3d_ClipPlane.hxx>
#include <Graphic3d_SequenceOfHClipPlane.hxx>
#include <Graphic3d_Mat4d.hxx>
#include <Graphic3d_Vec2.hxx>
#include <NCollection_Vec4.hxx>
#include <OpenGl_ArbFBO.hxx>
#include <OpenGl_Context.hxx>
#include <OpenGl_FrameBuffer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopExp.hxx>
#include <OpenGl_GraphicDriver.hxx>
#include <OpenGl_Texture.hxx>
#include <Prs3d_Drawer.hxx>
#include <Prs3d_IsoAspect.hxx>
#include <Prs3d_LineAspect.hxx>
#include <StdPrs_ToolTriangulatedShape.hxx>
#include <Prs3d_ShadingAspect.hxx>
#include <SelectMgr_EntityOwner.hxx>
#include <SelectMgr_Selection.hxx>
#include <SelectMgr_SensitiveEntity.hxx>
#include <Select3D_SensitiveEntity.hxx>
#include <Poly_Triangulation.hxx>
#include <TopLoc_Location.hxx>
#include <StdSelect_BRepOwner.hxx>
#include <StdSelect_ViewerSelector3d.hxx>
#include <TopoDS.hxx>
#include <V3d_AmbientLight.hxx>
#include <V3d_DirectionalLight.hxx>
#include <V3d_View.hxx>
#include <V3d_Viewer.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>

#if defined(BZ_MOBILE)
#include <chrono>
#else
#include <GLFW/glfw3.h>   // glfwGetTime for camera animation
#endif

#include <Select3D_SensitiveTriangulation.hxx>
#include <Standard_Version.hxx>
#if OCC_VERSION_HEX >= 0x070700
#include <Select3D_SensitiveCylinder.hxx>
#include <Select3D_SensitiveSphere.hxx>
#include <Select3D_SensitiveCircle.hxx>
#endif

#include <algorithm>
#include <format>
#include <type_traits>
#include <cmath>
#include <vector>

namespace bz::render {
namespace {

/// Lights that follow the camera: a key light from the upper left and a
/// weaker fill from the right, plus ambient. A single light straight along
/// the view would make the three faces of an isometric box look the same.
/// Directions are in view space (x right, y up, z towards the viewer) and
/// point the way the light travels.
Handle(V3d_DirectionalLight) SetUpLights(const Handle(V3d_Viewer)& viewer) {
    // Strength is set through the light colour: with sRGB rendering off,
    // OCCT ignores SetIntensity. Levels were measured and solved so the faces
    // of an isometric box read as roughly 0.84 / 0.70 / 0.58 (top / right / front).
    const auto grey = [](double level) { return Quantity_Color(level, level, level, Quantity_TOC_RGB); };
    Handle(V3d_AmbientLight) ambient = new V3d_AmbientLight(grey(0.75));
    Handle(V3d_DirectionalLight) key = new V3d_DirectionalLight(gp_Dir(0.3, -0.75, -0.6), grey(0.37), true);
    Handle(V3d_DirectionalLight) fill = new V3d_DirectionalLight(gp_Dir(-0.8, 0.1, -0.6), grey(0.31), true);
    viewer->AddLight(ambient);
    viewer->AddLight(key);
    viewer->AddLight(fill);
    viewer->SetLightOn();
    return key;
}

// OpenGL sized formats (not declared by every platform's GL 1.1 header).
constexpr int kGlRgba8           = 0x8058;
constexpr int kGlDepth24Stencil8 = 0x88F0;

/// Aspect_Drawable is a pointer on Windows and macOS but an integer X11 id
/// on Linux; converts the stored handle to whichever it is.
template <class T>
T HandleAs(std::uintptr_t handle) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(handle);
    else return static_cast<T>(handle);
}

gp_Pnt ToPnt(Vec3 v) { return {v.x, v.y, v.z}; }
gp_Dir ToDir(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3   ToVec(const gp_XYZ& p) { return {p.X(), p.Y(), p.Z()}; }

Quantity_Color ToQuantity(const Color& c) {
    return Quantity_Color(static_cast<double>(c.r), static_cast<double>(c.g), static_cast<double>(c.b), Quantity_TOC_sRGB);
}

double SmoothStep(double t) { return t * t * (3.0 - 2.0 * t); }

/// A camera orientation as a unit quaternion: how the camera axes (right,
/// up, back) are turned from the model axes. Interpolating it turns the view
/// along the shortest way, with the up direction staying at a right angle to
/// the line of sight, whatever the two views are (even opposite ones).
struct Orientation {
    double w = 1, x = 0, y = 0, z = 0;

    static Orientation FromView(Vec3 dir, Vec3 up) {
        const Vec3 back = (-dir).Normalized();
        Vec3 right = up.Cross(back);
        if (right.Length() < 1e-9) right = std::abs(back.z) < 0.9 ? Vec3{0, 0, 1}.Cross(back) : Vec3{1, 0, 0}.Cross(back);
        right = right.Normalized();
        const Vec3 u = back.Cross(right);
        // Rotation matrix with columns right, u, back -> quaternion.
        const double m00 = right.x, m01 = u.x, m02 = back.x;
        const double m10 = right.y, m11 = u.y, m12 = back.y;
        const double m20 = right.z, m21 = u.z, m22 = back.z;
        Orientation q;
        const double trace = m00 + m11 + m22;
        if (trace > 0) {
            const double k = 0.5 / std::sqrt(trace + 1.0);
            q = {0.25 / k, (m21 - m12) * k, (m02 - m20) * k, (m10 - m01) * k};
        } else if (m00 > m11 && m00 > m22) {
            const double k = 2.0 * std::sqrt(1.0 + m00 - m11 - m22);
            q = {(m21 - m12) / k, 0.25 * k, (m01 + m10) / k, (m02 + m20) / k};
        } else if (m11 > m22) {
            const double k = 2.0 * std::sqrt(1.0 + m11 - m00 - m22);
            q = {(m02 - m20) / k, (m01 + m10) / k, 0.25 * k, (m12 + m21) / k};
        } else {
            const double k = 2.0 * std::sqrt(1.0 + m22 - m00 - m11);
            q = {(m10 - m01) / k, (m02 + m20) / k, (m12 + m21) / k, 0.25 * k};
        }
        return q.Normalized();
    }

    Orientation Normalized() const {
        const double n = std::sqrt(w * w + x * x + y * y + z * z);
        return {w / n, x / n, y / n, z / n};
    }

    Vec3 Rotate(Vec3 v) const {
        // v' = v + 2w (q x v) + 2 q x (q x v), q = (x, y, z)
        const Vec3 q{x, y, z};
        const Vec3 t = q.Cross(v) * 2.0;
        return v + t * w + q.Cross(t);
    }

    Vec3 Direction() const { return -Rotate({0, 0, 1}); }
    Vec3 Up() const { return Rotate({0, 1, 0}); }

    static Orientation Slerp(Orientation a, Orientation b, double t) {
        double dot = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
        if (dot < 0) {   // the shorter way round
            b = {-b.w, -b.x, -b.y, -b.z};
            dot = -dot;
        }
        if (dot > 0.9995) {
            return Orientation{a.w + (b.w - a.w) * t, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t}
                .Normalized();
        }
        const double angle = std::acos(dot);
        const double sa = std::sin((1 - t) * angle) / std::sin(angle), sb = std::sin(t * angle) / std::sin(angle);
        return Orientation{a.w * sa + b.w * sb, a.x * sa + b.x * sb, a.y * sa + b.y * sb, a.z * sa + b.z * sb}.Normalized();
    }
};

/// Sketch frame on a planar face: normal points out of the material, the
/// origin is the world origin projected onto the plane, and X follows the
/// world X axis (or Y when the face faces along X), as users expect.
/// A reference to `face` found again by a point inside it: the middle of
/// one of its display triangles (never on an edge shared with a neighbour).
std::optional<doc::FaceReference> FaceReferenceOf(const TopoDS_Face& face) {
    TopLoc_Location location;
    const Handle(Poly_Triangulation) mesh = BRep_Tool::Triangulation(face, location);
    if (mesh.IsNull() || mesh->NbTriangles() < 1) return std::nullopt;
    int a = 0, b = 0, c = 0;
    mesh->Triangle(1).Get(a, b, c);
    const gp_Trsf toModel = location.Transformation();
    const gp_XYZ sum = mesh->Node(a).Transformed(toModel).XYZ() + mesh->Node(b).Transformed(toModel).XYZ() +
                       mesh->Node(c).Transformed(toModel).XYZ();
    const Vec3 point = ToVec(sum / 3.0);
    const std::optional<Vec3> normal = kernel::occt::NormalAt(face, point);
    if (!normal) return std::nullopt;
    return doc::FaceReference{*normal, point, true};
}

/// OCCT 7.7+ picks cylindrical, conical and spherical faces by analytic
/// shapes (Select3D_SensitiveCylinder / Sphere). On faces made by our
/// extrusions OCCT 7.8 places the cylinder wrongly (z -25..0 for a boss
/// standing at z 5..30): the face is drawn but the cursor passes through it,
/// to whatever is behind — a boss could not be measured, extruded up to or
/// projected. A flat face bounded by one circle (the cap of a boss) gets a
/// Select3D_SensitiveCircle that picks only along its rim: a click on the
/// cap went through to the wall behind, so "Начать эскиз" on it did nothing.
/// Those faces are picked by their triangles instead (the shaded display
/// has meshed them already), as every other face is.
void PickCurvedFacesByMesh(const Handle(SelectMgr_Selection)& selection) {
#if OCC_VERSION_HEX >= 0x070700
    std::vector<Handle(Select3D_SensitiveEntity)> entities;
    bool replaced = false;
    for (const Handle(SelectMgr_SensitiveEntity)& entity : selection->Entities()) {
        Handle(Select3D_SensitiveEntity) sensitive = entity->BaseSensitive();
        if (sensitive->IsKind(STANDARD_TYPE(Select3D_SensitiveCylinder)) || sensitive->IsKind(STANDARD_TYPE(Select3D_SensitiveSphere)) ||
            sensitive->IsKind(STANDARD_TYPE(Select3D_SensitiveCircle))) {
            const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(sensitive->OwnerId());
            if (!owner.IsNull() && owner->Shape().ShapeType() == TopAbs_FACE) {
                TopLoc_Location location;
                const Handle(Poly_Triangulation) mesh = BRep_Tool::Triangulation(TopoDS::Face(owner->Shape()), location);
                if (!mesh.IsNull() && mesh->NbTriangles() > 0) {
                    Handle(Select3D_SensitiveTriangulation) triangles = new Select3D_SensitiveTriangulation(owner, mesh, location, true);
                    triangles->SetSensitivityFactor(sensitive->SensitivityFactor());
                    sensitive = triangles;
                    replaced = true;
                }
            }
        }
        entities.push_back(sensitive);
    }
    if (!replaced) return;
    selection->Clear();
    for (const Handle(Select3D_SensitiveEntity)& e : entities) selection->Add(e);
#else
    (void)selection;
#endif
}

/// A body as shown: AIS_ColoredShape whose curved faces pick by their mesh.
class BodyShape : public AIS_ColoredShape {
public:
    using AIS_ColoredShape::AIS_ColoredShape;
    void ComputeSelection(const Handle(SelectMgr_Selection)& selection, const Standard_Integer mode) override {
        AIS_ColoredShape::ComputeSelection(selection, mode);
        PickCurvedFacesByMesh(selection);
    }
    DEFINE_STANDARD_RTTI_INLINE(BodyShape, AIS_ColoredShape)
};

/// «Живой вид»: see-through plastic (the Glass finish, clear and smoked
/// polycarbonate) as plastic, not a tinted film. OCCT's Phong has no Fresnel
/// (only its PBR mode, which is for the whole view and needs every material
/// and light retuned), so the plastic gets a small program of its own:
/// - Fresnel: toward the outline the surface reflects more and lets less
///   through — the rims read as the walls' thickness;
/// - a studio gradient sampled along reflected and refracted rays;
/// - highlights stay bright through the transparency;
/// - inner walls (back faces) fainter than the front.
/// Written for the blended order-independent transparency of the live view.
const char* const kGlassVertex = R"glsl(
THE_SHADER_OUT vec3 Normal;
THE_SHADER_OUT vec4 Position;
THE_SHADER_OUT vec4 PositionWorld;
void main() {
  PositionWorld = occModelWorldMatrix * occVertex;
  Position      = occWorldViewMatrix * PositionWorld;
  Normal        = normalize((occWorldViewMatrixInverseTranspose * occModelWorldMatrixInverseTranspose * vec4(occNormal, 0.0)).xyz);
  gl_Position   = occProjectionMatrix * Position;
}
)glsl";

const char* const kGlassFragment = R"glsl(
THE_SHADER_IN vec3 Normal;
THE_SHADER_IN vec4 Position;
THE_SHADER_IN vec4 PositionWorld;
void main() {
#if defined(THE_MAX_CLIP_PLANES) && (THE_MAX_CLIP_PLANES > 0)
  for (int i = 0; i < occClipPlaneCount; ++i) {
    vec4 eq = occClipPlaneEquations[i];
    if (dot(eq.xyz, PositionWorld.xyz / PositionWorld.w) + eq.w < 0.0) discard;
  }
#endif
  bool front = gl_FrontFacing;
  vec3 n = normalize(Normal);
  if (!front) n = -n;
  // To the eye: along the axis for the parallel projection, else to the point.
  vec3 v = occProjectionMatrix[3][3] > 0.5 ? vec3(0.0, 0.0, 1.0) : normalize(-Position.xyz / Position.w);
  vec3 diffuse = vec3(0.0), specular = vec3(0.0);
  float shine = max(occMaterial_Shininess(front), 64.0);
  for (int i = 0; i < occLightSourcesCount; ++i) {
    if (occLight_Type(i) != OccLightType_Direct) continue;
    vec3 l = normalize((occWorldViewMatrix * vec4(occLight_Position(i), 0.0)).xyz);
    vec3 light = occLight_Specular(i).rgb * occLight_Intensity(i);
    float nl = max(dot(n, l), 0.0);
    diffuse += light * nl;
    if (nl > 0.0) specular += light * pow(max(dot(n, normalize(l + v)), 0.0), shine);
  }
  vec4  base = occMaterial_Diffuse(front);   // a: how opaque the plastic is head-on
  vec3  colour = occLightAmbient.rgb * occMaterial_Ambient(front) * 0.6 + diffuse * base.rgb;
  float facing = clamp(abs(dot(n, v)), 0.0, 1.0);
  float fresnel = 0.04 + 0.96 * pow(1.0 - facing, 5.0);
  // The reflected surroundings: a bright sky above, a greyer ground below
  // (by the reflected ray, in the world: Z up) — the top reads lighter than
  // the walls, as plastic under a studio light.
  vec3  r = (occWorldViewMatrixInverse * vec4(reflect(-v, n), 0.0)).xyz;
  vec3  sky = mix(vec3(0.62, 0.66, 0.72), vec3(1.0), smoothstep(-0.35, 0.65, normalize(r).z));
  vec3  t = (occWorldViewMatrixInverse * vec4(refract(-v, n, 0.63), 0.0)).xyz;
  float transmitted = smoothstep(-0.8, 0.6, t.z);
  colour = mix(colour, base.rgb * mix(0.65, 1.0, transmitted), 0.18);
  // Keep the transmitted wall readable against a light backdrop; reflections and alpha stay independent.
  colour = mix(colour * 0.88, sky, 0.3 + 0.6 * fresnel);
  float alpha = mix(base.a, 1.0, fresnel * 0.7);
  if (!front) alpha *= 0.6;
  vec3 glint = specular * 1.6;
  colour += glint;
  alpha = max(alpha, clamp(max(glint.r, max(glint.g, glint.b)), 0.0, 0.9));
  vec4 surface = vec4(colour, alpha);
#if defined(OCC_WRITE_WEIGHT_OIT_COVERAGE)
  // OCCT can fall back to one colour target when the OIT framebuffer is unavailable.
  // The shader still has its OIT variant, but ordinary blending needs straight RGBA.
  if (occOitOutput == 0) {
    occFragColor = surface;
    return;
  }
#endif
  occSetFragColor(surface);
}
)glsl";

/// «Живой вид»: the floor under the bodies. Only the shadow on it shows: a
/// grid whose points carry the shadow's colour, as opaque as the shadow is
/// dark there (FloorShadow), clear everywhere else — no plane, no border
/// against the background. Unlit, so the camera's lights neither tint it
/// nor cast their own (hard) shadow on it; never picked.
class FloorShape : public AIS_InteractiveObject {
public:
    FloorShape(const render::FloorShadowSpec& spec, render::FloorShadowMap map, const bz::Color& shade)
        : mySpec(spec), myMap(std::move(map)), myShade(shade) {}

    void Compute(const Handle(PrsMgr_PresentationManager)&, const Handle(Prs3d_Presentation)& presentation, const Standard_Integer) override {
        const int n = myMap.size;
        if (n < 2) return;
        const auto byte = [](double v) { return static_cast<std::uint8_t>(std::clamp(std::lround(v * 255), 0L, 255L)); };
        // How opaque each point is: the shadow, faded out toward the floor's rim.
        std::vector<std::uint8_t> alpha(myMap.value.size());
        int i0 = n, i1 = -1, j0 = n, j1 = -1;
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) {
                const double u = 2.0 * i / (n - 1) - 1, v = 2.0 * j / (n - 1) - 1;
                const double t = std::clamp((std::sqrt(u * u + v * v) - 0.7) / 0.3, 0.0, 1.0);
                const std::uint8_t a = byte(myMap.At(i, j) * myShade.a * (1 - t * t * (3 - 2 * t)));
                alpha[static_cast<std::size_t>(j * n + i)] = a;
                if (a == 0) continue;
                i0 = std::min(i0, i), i1 = std::max(i1, i), j0 = std::min(j0, j), j1 = std::max(j1, j);
            }
        if (i1 < 0) return;   // nothing in shadow
        // Only the part with a shadow, a point wider: its rim fades to clear.
        i0 = std::max(0, i0 - 1), j0 = std::max(0, j0 - 1), i1 = std::min(n - 1, i1 + 1), j1 = std::min(n - 1, j1 + 1);
        const int w = i1 - i0 + 1, h = j1 - j0 + 1;
        Handle(Graphic3d_ArrayOfTriangles) array =
            new Graphic3d_ArrayOfTriangles(w * h, (w - 1) * (h - 1) * 6, Graphic3d_ArrayFlags_VertexNormal | Graphic3d_ArrayFlags_VertexColor);
        double sr = 0, sg = 0, sb = 0;
        ToQuantity(myShade).Values(sr, sg, sb, Quantity_TOC_sRGB);
        const double step = 2.0 * mySpec.half / (n - 1);
        for (int j = j0; j <= j1; ++j)
            for (int i = i0; i <= i1; ++i) {
                const int at = array->AddVertex(gp_Pnt(mySpec.centre.x - mySpec.half + i * step, mySpec.centre.y - mySpec.half + j * step, mySpec.z),
                                                gp_Dir(0, 0, 1));
                array->SetVertexColor(at, NCollection_Vec4<uint8_t>(byte(sr), byte(sg), byte(sb), alpha[static_cast<std::size_t>(j * n + i)]));
            }
        for (int j = 0; j + 1 < h; ++j)
            for (int i = 0; i + 1 < w; ++i) {
                const int a = j * w + i + 1, b = a + 1, c = a + w, d = c + 1;
                array->AddEdges(a, b, d);
                array->AddEdges(a, d, c);
            }
        Handle(Graphic3d_AspectFillArea3d) aspect = new Graphic3d_AspectFillArea3d();
        aspect->SetInteriorStyle(Aspect_IS_SOLID);
        aspect->SetShadingModel(Graphic3d_TypeOfShadingModel_Unlit);
        Graphic3d_MaterialAspect material(Graphic3d_NameOfMaterial_UserDefined);
        material.SetColor(ToQuantity(myShade));
        material.SetTransparency(0.02f);   // into the see-through pass, where the vertices' alpha blends
        aspect->SetFrontMaterial(material);
        aspect->SetBackMaterial(material);
        aspect->SetInteriorColor(ToQuantity(myShade));
        aspect->SetAlphaMode(Graphic3d_AlphaMode_Blend, 0.0f);
        aspect->SetDistinguishOff();
        Handle(Graphic3d_Group) group = presentation->NewGroup();
        group->SetGroupPrimitivesAspect(aspect);
        group->AddPrimitiveArray(array);
    }
    void ComputeSelection(const Handle(SelectMgr_Selection)&, const Standard_Integer) override {}
    DEFINE_STANDARD_RTTI_INLINE(FloorShape, AIS_InteractiveObject)

private:
    render::FloorShadowSpec mySpec;
    render::FloorShadowMap  myMap;
    bz::Color               myShade;
};

/// The same for a plain AIS_Shape (the bodies picked "as they were").
class PickShape : public AIS_Shape {
public:
    using AIS_Shape::AIS_Shape;
    void ComputeSelection(const Handle(SelectMgr_Selection)& selection, const Standard_Integer mode) override {
        AIS_Shape::ComputeSelection(selection, mode);
        PickCurvedFacesByMesh(selection);
    }
    DEFINE_STANDARD_RTTI_INLINE(PickShape, AIS_Shape)
};

/// The owner by which the face selection mode of `shape` picks `face`
/// (null if that mode was never computed or the face is not there).
Handle(SelectMgr_EntityOwner) FaceOwner(const Handle(AIS_InteractiveObject)& shape, const TopoDS_Face& face) {
    const int mode = AIS_Shape::SelectionMode(TopAbs_FACE);
    if (!shape->HasSelection(mode)) return nullptr;
    for (const Handle(SelectMgr_SensitiveEntity)& entity : shape->Selection(mode)->Entities()) {
        const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(entity->BaseSensitive()->OwnerId());
        if (!owner.IsNull() && owner->Shape().IsSame(face)) return Handle(SelectMgr_EntityOwner)(owner);
    }
    return nullptr;
}

std::optional<Frame> PlanarFaceFrame(const TopoDS_Face& face) {
    BRepAdaptor_Surface surface(face);
    if (surface.GetType() != GeomAbs_Plane) return std::nullopt;
    const gp_Pln pln = surface.Plane();
    Vec3 normal = ToVec(pln.Axis().Direction().XYZ());
    if (!pln.Position().Direct()) normal = -normal;   // a left-handed (mirrored) frame: X × Y is opposite its axis
    if (face.Orientation() == TopAbs_REVERSED) normal = -normal;

    const Vec3 location = ToVec(pln.Location().XYZ());
    const Vec3 origin = normal * location.Dot(normal);

    const auto projectOnPlane = [&](Vec3 v) { return v - normal * v.Dot(normal); };
    Vec3 xDir = projectOnPlane({1, 0, 0});
    if (xDir.Length() < 1e-6) xDir = projectOnPlane({0, 1, 0});
    return Frame{origin, xDir.Normalized(), normal};
}

} // namespace

// --- Impl -------------------------------------------------------------------

namespace {

/// How finely bodies are meshed for display, by quality level (0 best).
/// Finer than OCCT's default (20°): round faces look round.
void SetMeshPrecision(const Handle(Prs3d_Drawer)& drawer, int quality) {
    static constexpr double kAngle[] = {4.0, 8.0, 15.0}, kCoefficient[] = {0.0005, 0.001, 0.003};
    drawer->SetDeviationAngle(kAngle[quality] * kPi / 180.0);
    drawer->SetDeviationCoefficient(kCoefficient[quality]);
    // Not a "change" for OCCT: a new presentation with its own precision
    // would otherwise wipe the shape's triangles (ClearOnOwnDeflectionChange)
    // and mesh it all again. SetQuality cleans them itself when it changes.
    drawer->UpdatePreviousDeviationAngle();
    drawer->UpdatePreviousDeviationCoefficient();
}

/// Meshes `shape` for display at `quality`, so drawing it never meshes. A
/// fault or an exception inside BRepMesh (it happens on some spline faces:
/// hundreds of them after a «Пружина» cut) is caught here, on the shape's
/// own triangles: they are cleaned and the shape is meshed coarser.
enum class Meshed { AsAsked, Coarser, Coarsest, Failed };

/// The precision a presentation must ask for, so drawing finds the triangles
/// MeshForDisplay made good enough and does not mesh again (unguarded).
void SetMeshPrecisionFor(const Handle(Prs3d_Drawer)& drawer, int quality, Meshed meshed) {
    if (meshed == Meshed::Coarser) {
        SetMeshPrecision(drawer, 2);
    } else if (meshed == Meshed::Coarsest) {
        SetMeshPrecision(drawer, 2);
        drawer->SetDeviationAngle(30.0 * kPi / 180.0);
        drawer->SetDeviationCoefficient(0.01);
        drawer->UpdatePreviousDeviationAngle();
        drawer->UpdatePreviousDeviationCoefficient();
    } else {
        SetMeshPrecision(drawer, std::clamp(quality, 0, 2));
    }
}

/// Failed: even the coarsest mesh did not work — the body is then shown as
/// edges only (in AIS_Shaded OCCT would mesh it inside drawing, unguarded).
Meshed MeshForDisplay(const TopoDS_Shape& shape, int quality) {
    const auto attempt = [&](int level, double angleDeg, double coefficient) {
        Handle(Prs3d_Drawer) drawer = new Prs3d_Drawer();
        SetMeshPrecision(drawer, level);
        if (angleDeg > 0) {
            drawer->SetDeviationAngle(angleDeg * kPi / 180.0);
            drawer->SetDeviationCoefficient(coefficient);
        }
        bool ok = false;
        std::string fault;
        const bool survived = guard::RunGuarded(
            [&] {
                try {
                    StdPrs_ToolTriangulatedShape::Tessellate(shape, drawer);
                    ok = true;
                } catch (...) {   // Standard_Failure and anything else
                }
            },
            &fault);
        if (!survived) log::Error("Meshing for display faulted ({}) at quality {}", fault, level);
        if (survived && ok) return true;
        guard::RunGuarded([&] {
            try {
                BRepTools::Clean(shape);   // half-made triangles must not be drawn
            } catch (...) {
            }
        });
        return false;
    };
    const int level = std::clamp(quality, 0, 2);
    if (attempt(level, 0, 0)) return Meshed::AsAsked;
    if (level < 2 && attempt(2, 0, 0)) return Meshed::Coarser;
    if (attempt(2, 30.0, 0.01)) return Meshed::Coarsest;
    return Meshed::Failed;
}

} // namespace

namespace {

/// How wide a tile of the section hatching is on screen (it holds four
/// lines): about the texture's own size, so a line stays a crisp line.
constexpr double kHatchTilePixels = 48.0;

/// Thin lines at 45 degrees on white: multiplied by the cut's colour, they
/// are the usual hatching of cut material. The tile repeats without a seam.
Handle(Graphic3d_Texture2D) MakeHatchTexture() {
    constexpr int size = 64, period = 16;   // four lines a tile
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(size) * size * 4);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const int d = (x + y) % period;
            const double off = std::min(d, period - d) / std::sqrt(2.0);   // texels from the line's middle
            const double line = std::clamp(1.4 - off, 0.0, 1.0);           // about 2 px wide, soft edges
            const auto v = static_cast<std::uint8_t>(std::lround(255.0 - line * 150.0));
            std::uint8_t* p = &rgba[(static_cast<std::size_t>(y) * size + static_cast<std::size_t>(x)) * 4];
            p[0] = p[1] = p[2] = v;
            p[3] = 255;
        }
    return MakePictureTexture(size, size, rgba);
}

/// How long the cutting plane stands still before its cut is hatched.
constexpr std::chrono::milliseconds kCapsDelay{150};

} // namespace

struct Viewport::Impl {
    Handle(OpenGl_GraphicDriver)     driver;
    Handle(V3d_Viewer)               viewer;
    Handle(V3d_View)                 view;
    Handle(AIS_InteractiveContext)   context;
    Handle(Aspect_NeutralWindow)     occtWindow;
    Handle(OpenGl_FrameBuffer)       fbo;

    double width = 1, height = 1, pixelScale = 1;
    int    fbWidth = 1, fbHeight = 1;

    struct Shown {
        ObjectId                 body;
        Handle(AIS_ColoredShape) shape;   ///< coloured face by face where the look says so
        int                      depthBias = 0;   ///< see kDepthBiasClasses
    };
    std::vector<Shown> shown;

    /// Faces of different bodies that lie in one plane (bodies touching,
    /// overlapping, flush) have the same depth: the depth test picks between
    /// them pixel by pixel by rounding, and the two colours or pictures break
    /// into stripes and specks that shimmer as the view turns. Each body is
    /// pushed back by its own few depth steps instead, so one of them always
    /// wins, the same one everywhere. The push is tiny (tens of steps of the
    /// 24-bit depth buffer: thousandths of a millimetre), so nothing that is
    /// truly in front is hidden. A body keeps its class while it is shown;
    /// bodies with the same class (one in kDepthBiasClasses) are rarely in
    /// contact with each other.
    static constexpr int   kDepthBiasClasses = 16;
    static constexpr float kDepthBiasStep    = 4.0f;   ///< depth steps between two classes
    int nextDepthBias = 0;
    /// OCCT's own push of faces (factor 1, units 1: edges are drawn over
    /// them) plus the body's class. `depthBias` past the classes: behind
    /// every body (the faded surroundings).
    static Graphic3d_PolygonOffset DepthBias(int depthBias) {
        Graphic3d_PolygonOffset offset;
        offset.Mode = Aspect_POM_Fill;
        offset.Factor = 1.0f;
        offset.Units = 1.0f + kDepthBiasStep * static_cast<float>(depthBias);
        return offset;
    }
    /// Bodies shown a moment ago, hidden but kept with their meshes: closing
    /// an operation without applying it brings the old shapes back at once.
    std::vector<Shown> spare;
    static constexpr std::size_t kSpare = 4;
    std::vector<ObjectId> hiddenBodies;   ///< left out of `shown` (SetHiddenBodies)
    /// Cosmetic threads and the like: drawn, never picked.
    std::vector<Handle(AIS_Shape)> decorations;

    /// Measuring (see SetMeasuring).
    struct Measuring {
        bool                           on = false;
        std::array<TopoDS_Shape, 2>      picked;   ///< null: that slot is empty
        std::array<Handle(AIS_Shape), 2> marks;    ///< the picked entities, highlighted
        Viewport::Measured             result;
    } measuring;

    /// Selection modes of the shown bodies for the current state.
    void ActivateShown() {
        for (const auto& s : shown) {
            context->Deactivate(s.shape);
            // Faces covered with a picture are picked on their skin.
            if (const auto it = textured.find(s.shape.get()); it != textured.end())
                for (const auto& obj : it->second)
                    if (!Handle(TexturedFaces)::DownCast(obj).IsNull()) {
                        context->Deactivate(obj);
                        if (!original.active) context->Activate(obj, AIS_Shape::SelectionMode(TopAbs_FACE));
                    }
            if (original.active) continue;
            context->Activate(s.shape, AIS_Shape::SelectionMode(TopAbs_FACE));
            if (measuring.on) {
                context->Activate(s.shape, AIS_Shape::SelectionMode(TopAbs_EDGE));
                context->Activate(s.shape, AIS_Shape::SelectionMode(TopAbs_VERTEX));
            }
        }
        ShowSelected();
    }

    /// Faces the user chose (Viewport::SetSelectedFaces), highlighted as
    /// selected on the shown bodies. Not while picking on an original body.
    std::vector<SelectedFace> selectedFaces;
    void ShowSelected() {
        context->ClearSelected(false);
        dirty = true;
        if (original.active) return;
        for (const SelectedFace& f : selectedFaces)
            for (const auto& s : shown) {
                if (s.body != f.body) continue;
                const std::optional<TopoDS_Face> face = kernel::occt::ResolveAnyFace(s.shape->Shape(), f.face);
                if (!face) break;
                Handle(SelectMgr_EntityOwner) owner = FaceOwner(s.shape, *face);
                if (const auto it = textured.find(s.shape.get()); owner.IsNull() && it != textured.end())
                    for (const auto& obj : it->second)   // a face with a picture: on its skin
                        if (owner.IsNull()) owner = FaceOwner(obj, *face);
                if (!owner.IsNull() && !owner->IsSelected()) context->AddOrRemoveSelected(owner, false);
                break;
            }
    }

    Handle(Graphic3d_ClipPlane) section;        ///< null: no section
    /// The cut of "Разрез вида" in hatching, as in Inventor: the faces where the
    /// plane cuts the material, one set a body, built once the plane has
    /// stood still a moment (while it moves, OCCT fills the cut plainly).
    struct SectionCaps {
        Handle(Graphic3d_Texture2D)                 hatch;
        double                                      tile = 0.0;   ///< mm a tile of `hatch` now
        std::vector<TopoDS_Shape>                   of;           ///< the bodies they were made for
        std::vector<std::vector<TopoDS_Face>>       faces;        ///< a body's cut faces
        std::vector<Quantity_Color>                 colors;       ///< a body's colour
        std::vector<Handle(AIS_InteractiveObject)>  shown;
        bool                                        stale = true;
        std::chrono::steady_clock::time_point       askedAt{};
    } caps;
    std::optional<Frame>        sectionFrame;   ///< as last set
    Handle(Graphic3d_Texture2D) backgroundPicture;   ///< as last set (Preview takes it away for a moment)

    std::vector<PlaneQuad>         planes;        ///< as last set
    std::vector<Handle(AIS_Shape)> planeShapes;   ///< their presentations
    std::vector<Handle(AIS_Shape)> overlapShapes;           ///< interferences shown
    std::uint64_t                  overlapRevision = 0;     ///< of the model they were taken from
    /// The faded surroundings (Viewport::SetContext).
    struct Context {
        const kernel::Model*           model = nullptr;
        std::uint64_t                  revision = 0;
        std::vector<Handle(AIS_Shape)> shapes;
        std::vector<ObjectId>          ids;
        std::vector<TopoDS_Shape>      bodies;
        bool                           picking = false;
        bool                           facePicking = false;
    } surroundings;
    bool IsContextShape(const Handle(SelectMgr_SelectableObject)& obj) const {
        for (const auto& s : surroundings.shapes)
            if (obj == s) return true;
        return false;
    }
    std::vector<Handle(AIS_Shape)> copyShapes;              ///< pattern/mirror preview shown
    std::uint64_t                  copyRevision = 0;
    ObjectId                       copyFeature;
    /// The open operation's tool ghost (ShowToolPreview): each shape twice,
    /// depth-tested and, fainter, over everything.
    std::vector<Handle(AIS_Shape)> ghostShapes;
    std::uint64_t                  ghostRevision = 0;
    ObjectId                       ghostFeature;
    Color                          ghostAdd, ghostCut;   ///< the colours they were drawn in
    ViewportBodies                 bodyView;   ///< ShowBodiesBefore
    std::uint64_t      syncedRevision = static_cast<std::uint64_t>(-1);
    const kernel::Model* syncedModel = nullptr;
    std::optional<Vec2>  hoverPixel;
    std::optional<kernel::Bounds> bounds;

    /// "Живой вид" (SetLive): the key light casts shadows, bodies get a
    /// silhouette outline and stand on a floor that takes their shadow.
    bool                         live = false;
    bool                         crispEdges = true;   ///< SetCrispEdges
    Handle(V3d_DirectionalLight) keyLight;
    Handle(AIS_InteractiveObject) floor;
    bool                         floorShown = false;
    bool                         noFloor = false;   ///< for a moment: thumbnails
    std::optional<kernel::Bounds> floorFor;   ///< the bounds the floor was made for

    Aspect_RenderingContext renderingContext = nullptr;   ///< the window's OpenGL context (for the picture's view)
    struct PhotoJob;
    std::optional<PhotoOptions>  cinematicPreview;
    std::unique_ptr<PhotoJob> photo;   ///< «Кадр» being made (BeginPhoto)
    PhotoState                photoState = PhotoState::None;   ///< once it is no more
    std::optional<Image>      photoDone;
    bool                      photoEndLive = false;
    void EndPhoto();
    void StepPhoto(double budgetMs);

    static constexpr double kSilhouetteWidth = 2.0;
    /// OCCT sizes the outline by the drawn area's shorter side: a tile of a
    /// picture would get a thicker one (by the picture's side over the
    /// tile's). Each tile sets the width it needs, then puts it back.
    void SetSilhouetteWidth(double width) {
        const auto set = [&](const Handle(Prs3d_Drawer)& d) {
            if (!d.IsNull() && d->HasOwnShadingAspect()) d->ShadingAspect()->Aspect()->SetEdgeWidth(width);
        };
        for (const auto& s : shown) {
            set(s.shape->Attributes());
            for (NCollection_DataMap<TopoDS_Shape, Handle(AIS_ColoredDrawer), TopTools_ShapeMapHasher>::Iterator it(s.shape->CustomAspectsMap()); it.More(); it.Next())
                set(it.Value());
            s.shape->SynchronizeAspects();
        }
    }

    /// See-through bodies in the live view are sorted (blended OIT): the
    /// inner walls of plastic read in the right order. It costs float
    /// buffers and a pass over the see-through things, so only while one is
    /// shown; otherwise (and in the plain view) the cheap unordered blending.
    /// The «Прозрачный» style stays unordered too: there everything is
    /// see-through and speed matters more.
    void UpdateTransparency() {
        bool seeThrough = false;
        if (live && style != DisplayStyle::Transparent && style != DisplayStyle::Wireframe && style != DisplayStyle::HiddenLines)
            for (const auto& s : shown) {
                if (const doc::Appearance* a = look.OfBody(s.body); a && a->face.a < 0.999f) seeThrough = true;
                for (const doc::Look::FaceLook& f : look.faces)
                    if (f.body == s.body)
                        if (const doc::Appearance* a = look.Find(f.appearance); a && a->face.a < 0.999f) seeThrough = true;
                if (seeThrough) break;
            }
        Graphic3d_RenderingParams& params = view->ChangeRenderingParams();
        const auto method = seeThrough ? Graphic3d_RTM_BLEND_OIT : Graphic3d_RTM_BLEND_UNORDERED;
        if (params.TransparencyMethod != method) {
            params.TransparencyMethod = method;
            dirty = true;
        }
    }

    std::vector<const void*>      floorShapes;    ///< the bodies it was made for (their TShapes)
    std::vector<float>            floorOpacity;   ///< and how opaque their faces were

    /// The floor under the bodies: a square around them, a hair below the
    /// lowest point, carrying their soft shadow (FloorShadow). Counted again
    /// when the bodies or their place change, not when the view turns.
    /// Left out of "fit all".
    void UpdateFloor() {
        UpdateTransparency();
        // Not with a section (the floor would be cut too), nor around a part
        // edited in its assembly (the faded parts below would sink under it),
        // nor with every body hidden.
        const bool want = live && bounds && !shown.empty() && style != DisplayStyle::Wireframe && style != DisplayStyle::HiddenLines &&
                          section.IsNull() && surroundings.model == nullptr && !noFloor;
        if (!want) {
            if (!floor.IsNull()) context->Remove(floor, false);
            floor.Nullify();
            floorShown = false;
            floorFor.reset();
            floorShapes.clear();
            return;
        }
        std::vector<const void*> shapes;
        for (const auto& s : shown) shapes.push_back(s.shape->Shape().TShape().get());
        // A see-through face casts a lighter shadow: as opaque as it is drawn.
        const auto opacityOf = [](const Handle(Prs3d_Drawer)& d) {
            return d.IsNull() || d->ShadingAspect().IsNull() ? 1.0f : static_cast<float>(1.0 - d->ShadingAspect()->Transparency());
        };
        std::vector<float> faceOpacity;
        for (const auto& s : shown)
            for (TopExp_Explorer e(s.shape->Shape(), TopAbs_FACE); e.More(); e.Next()) {
                const Handle(AIS_ColoredDrawer)* own = s.shape->CustomAspectsMap().Seek(e.Current());
                faceOpacity.push_back(own ? opacityOf(*own) : opacityOf(s.shape->Attributes()));
            }
        const bool same = floorFor && floorFor->min == bounds->min && floorFor->max == bounds->max && shapes == floorShapes &&
                          faceOpacity == floorOpacity;
        if (same && !floor.IsNull()) return;
        if (!floor.IsNull()) context->Remove(floor, false);
        floor.Nullify();
        floorShown = false;

        const auto started = std::chrono::steady_clock::now();
        std::vector<std::array<Vec3, 3>> triangles;
        std::vector<float>               opacity;
        std::size_t                      faceIndex = 0;
        for (const auto& s : shown) {
            const gp_Trsf place = s.shape->LocalTransformation();
            for (TopExp_Explorer e(s.shape->Shape(), TopAbs_FACE); e.More(); e.Next()) {
                const float faceOpaque = faceOpacity[faceIndex++];
                TopLoc_Location loc;
                const Handle(Poly_Triangulation) mesh = BRep_Tool::Triangulation(TopoDS::Face(e.Current()), loc);
                if (mesh.IsNull()) continue;
                const gp_Trsf t = place * loc.Transformation();
                for (int k = 1; k <= mesh->NbTriangles(); ++k) {
                    int n[3];
                    mesh->Triangle(k).Get(n[0], n[1], n[2]);
                    std::array<Vec3, 3> tri;
                    for (int c = 0; c < 3; ++c) {
                        const gp_Pnt p = mesh->Node(n[c]).Transformed(t);
                        tri[static_cast<std::size_t>(c)] = {p.X(), p.Y(), p.Z()};
                    }
                    triangles.push_back(tri);
                    opacity.push_back(faceOpaque);
                }
            }
        }
        const Vec3 size = bounds->max - bounds->min;
        render::FloorShadowSpec spec;
        spec.centre = {(bounds->min.x + bounds->max.x) / 2, (bounds->min.y + bounds->max.y) / 2};
        // Wide enough for a shadow cast aside by a tall body, with its soft rim.
        spec.half = std::max(1.0, size.Length()) * 1.0;
        spec.z = bounds->min.z - std::max(0.01, size.Length() * 1e-4);
        // A lamp behind-left of the usual view (from the front, right,
        // above): the shadow falls to the right and toward the viewer, as on
        // the mock-up; standing still, it never swims as the view turns.
        // Plus the sky: a faint shade all around the foot.
        spec.light = Vec3{1.3, -0.5, -1};
        spec.spread = 0.2;
        spec.sky = 0.55;
        spec.skySpread = 1.0;
        spec.samples = render::FloorShadowSamples(triangles.size());
        render::FloorShadowMap map = render::ComputeFloorShadow(triangles, spec, opacity);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        log::Debug("Viewport: floor shadow {} triangles × {} directions, {:.1f} ms", triangles.size(), spec.samples, ms);
        floor = new FloorShape(spec, std::move(map), colors.floorShadow);
        if (cinematicPreview) context->SetViewAffinity(floor, view, cinematicPreview->floor &&
                                                     cinematicPreview->background != PhotoOptions::Background::Transparent);
        floorFor = bounds;
        floorShapes = std::move(shapes);
        floorOpacity = std::move(faceOpacity);
        ShowFloorForCamera();
    }

    /// Seen from below, the floor would hide the body: shown only from above.
    void ShowFloorForCamera() {
        if (floor.IsNull()) return;
        const bool above = view->Camera()->Direction().Z() < -0.05;
        if (above == floorShown) return;
        if (above) context->Display(floor, 0, -1, false);
        else context->Erase(floor, false);
        floorShown = above;
        dirty = true;
    }

    ViewportColors colors;
    DisplayStyle   style = DisplayStyle::ShadedWithEdges;
    ObjectId       hovered;
    doc::Look      look;                ///< colours of bodies and faces (Viewport::SetLook)
    std::uint64_t  lookRevision = ~std::uint64_t{0};
    const void*    lookOwner = nullptr;
    bool           dirty = true;

    /// Picking on the body as it was before an operation (fillet, shell;
    /// see BeginPickingOriginal).
    struct OriginalPicking {
        bool                            active = false;
        bool                            requested = false;   ///< Begin called since the last ExpirePickingOriginal
        PickTarget                      target = PickTarget::Edges;
        const kernel::Model*            model = nullptr;
        std::uint64_t                   revision = 0;
        std::size_t                     featureIndex = 0;
        std::vector<TopoDS_Shape>       bodies;    ///< the bodies before the operation
        std::vector<Handle(AIS_Shape)>  targets;   ///< their edges as lines, selectable
        std::vector<doc::EdgeReference> markedEdges;
        std::vector<doc::FaceReference> markedFaces;
        std::vector<Handle(AIS_Shape)>  marked;    ///< chosen edges (thick) and faces (tinted)
        std::uint64_t                   markedRevision = static_cast<std::uint64_t>(-1);
        std::uint64_t                   shownRevision = static_cast<std::uint64_t>(-1);
    } original;

    /// Shows the chosen edges and faces on the most recent original body.
    void ShowMarked() {
        OriginalPicking& o = original;
        for (const auto& h : o.marked) context->Remove(h, false);
        o.marked.clear();
        o.markedRevision = o.active ? o.revision : 0;
        dirty = true;
        if (!o.active || o.bodies.empty()) return;
        const TopoDS_Shape& body = o.bodies.back();   // where the operation applies
        for (const auto& edge : kernel::occt::ResolveEdges(o.markedEdges, body)) {
            if (!edge) continue;
            Handle(AIS_Shape) ais = new AIS_Shape(*edge);
            ais->SetColor(ToQuantity(colors.selection));
            ais->SetWidth(3.5);
            ais->SetZLayer(Graphic3d_ZLayerId_Topmost);
            context->Display(ais, AIS_WireFrame, -1, false);
            o.marked.push_back(ais);
        }
        for (const doc::FaceReference& ref : o.markedFaces) {
            const std::optional<TopoDS_Face> face = kernel::occt::ResolveFace(body, ref);
            if (!face) continue;
            Handle(AIS_Shape) ais = new AIS_Shape(*face);
            ais->SetColor(ToQuantity(colors.selection));
            ais->SetTransparency(0.75);   // a tint: the preview behind stays readable
            ais->Attributes()->SetFaceBoundaryDraw(false);
            ais->SetZLayer(Graphic3d_ZLayerId_Topmost);
            context->Display(ais, AIS_Shaded, -1, false);
            o.marked.push_back(ais);
        }
    }

    bool        animating = false;
    CameraState animFrom, animTo;
    double      animStart = 0, animDuration = 0;

    Handle(Graphic3d_Camera) Camera() const { return view->Camera(); }

    Handle(OpenGl_Context) GlContext() const { return driver->GetSharedContext(); }

    bool SupportsGlassShader() const {
        const Handle(OpenGl_Context) gl = GlContext();
        return !gl.IsNull() && gl->GraphicsLibrary() == Aspect_GraphicsLibrary_OpenGL && gl->IsGlGreaterEqual(3, 2);
    }

    mutable Handle(Graphic3d_ShaderProgram) glass;   ///< see kGlassFragment; made once
    mutable bool                    glassFailed = false;

    /// The plastic's program for a look, in the live view (else none: OCCT's own).
    Handle(Graphic3d_ShaderProgram) GlassFor(const doc::Appearance* a) const {
        if (!live || style == DisplayStyle::Transparent || a == nullptr || a->finish != doc::Finish::Glass || a->face.a >= 0.999f)
            return {};
        if (glass.IsNull() && !glassFailed) {
            // Desktop OpenGL 3.2+ (GLSL 1.50); the live view is off on phones (OpenGL ES).
            if (!SupportsGlassShader()) {
                glassFailed = true;
                return {};
            }
            glass = new Graphic3d_ShaderProgram();
            glass->SetId("bz_glass_oit");
            glass->SetHeader("#version 150");
            glass->SetNbLightsMax(Graphic3d_ShaderProgram::THE_MAX_LIGHTS_DEFAULT);
            glass->SetNbClipPlanesMax(Graphic3d_ShaderProgram::THE_MAX_CLIP_PLANES_DEFAULT);
            glass->SetNbFragmentOutputs(2);
            glass->SetOitOutput(Graphic3d_RTM_BLEND_OIT);
            glass->AttachShader(Graphic3d_ShaderObject::CreateFromSource(Graphic3d_TOS_VERTEX, kGlassVertex));
            glass->AttachShader(Graphic3d_ShaderObject::CreateFromSource(Graphic3d_TOS_FRAGMENT, kGlassFragment));
        }
        return glass;
    }

    /// Material for a colour and a finish: matte with a faint highlight,
    /// metal with a bright one, glass glossy. The ambient part is the colour
    /// itself, so faces turned away from the lights stay readable.
    static Graphic3d_MaterialAspect MaterialOf(const Color& colour, doc::Finish finish) {
        Graphic3d_MaterialAspect material(Graphic3d_NameOfMaterial_Plastified);
        material.SetColor(ToQuantity(colour));
        const double ambient = finish == doc::Finish::Metal ? 0.75 : 1.0;
        material.SetAmbientColor(Quantity_Color(colour.r * ambient, colour.g * ambient, colour.b * ambient, Quantity_TOC_RGB));
        const double shine = finish == doc::Finish::Metal ? 0.55 : finish == doc::Finish::Glass ? 0.45 : 0.12;
        material.SetSpecularColor(Quantity_Color(shine, shine, shine, Quantity_TOC_RGB));
        material.SetShininess(finish == doc::Finish::Matte ? 0.1f : 0.6f);
        return material;
    }

    void ApplyStyle(const Handle(AIS_Shape)& ais, bool hoveredBody, const doc::Appearance* appearance = nullptr) const {
        Handle(Prs3d_Drawer) drawer = ais->Attributes();
        const Color body = hoveredBody ? colors.hover : appearance ? appearance->face.WithAlpha(1.0f) : colors.body;
        ais->SetColor(ToQuantity(body));
        ais->SetMaterial(MaterialOf(body, appearance ? appearance->finish : doc::Finish::Matte));
        const Color edgeColour = appearance ? appearance->edges : colors.edges;

        // «Чёткие грани»: in the live view the plain shaded style draws its
        // edges too (otherwise only the outline shows there).
        const bool edges = style == DisplayStyle::ShadedWithEdges || style == DisplayStyle::Transparent ||
                           (live && crispEdges && style == DisplayStyle::Shaded);
        drawer->SetFaceBoundaryDraw(edges);
        // Sharp edges and the tangent edges where a fillet starts and ends
        // (they show its size); not the seam along a cylinder, which is
        // smooth beyond tangency.
        drawer->SetFaceBoundaryUpperContinuity(GeomAbs_C1);
        // Finer tessellation than OCCT's default (20°): round faces look
        // round; coarser on the lower quality levels.
        SetMeshPrecision(drawer, quality);
        // «Чёткие грани» in the live view: thicker, so they hold against shadows.
        drawer->SetFaceBoundaryAspect(new Prs3d_LineAspect(ToQuantity(edgeColour), Aspect_TOL_SOLID, live && crispEdges ? 1.6 : 1.0));
        // "Живой вид": the outline of the body, thicker than the edges inside.
        if (!drawer->HasOwnShadingAspect()) drawer->SetupOwnShadingAspect();
        const Handle(Graphic3d_AspectFillArea3d)& fill = drawer->ShadingAspect()->Aspect();
        fill->SetDrawSilhouette(live && style != DisplayStyle::Transparent);
        fill->SetShaderProgram(GlassFor(appearance));
        fill->SetEdgeColor(ToQuantity(edgeColour));
        fill->SetEdgeWidth(kSilhouetteWidth);
        // Wireframe and hidden-line styles draw edges in the edge colour (not
        // the body colour SetColor gave them) and no isolines.
        const Quantity_Color ink = ToQuantity(edgeColour);
        drawer->SetWireAspect(new Prs3d_LineAspect(ink, Aspect_TOL_SOLID, 1.2));
        drawer->SetLineAspect(new Prs3d_LineAspect(ink, Aspect_TOL_SOLID, 1.2));
        drawer->SetFreeBoundaryAspect(new Prs3d_LineAspect(ink, Aspect_TOL_SOLID, 1.2));
        drawer->SetUnFreeBoundaryAspect(new Prs3d_LineAspect(ink, Aspect_TOL_SOLID, 1.2));
        drawer->SetUIsoAspect(new Prs3d_IsoAspect(ink, Aspect_TOL_SOLID, 1.0, 0));
        drawer->SetVIsoAspect(new Prs3d_IsoAspect(ink, Aspect_TOL_SOLID, 1.0, 0));
        // "Скрытые линии": only the visible edges, in the edge colour.
        drawer->SetSeenLineAspect(new Prs3d_LineAspect(ink, Aspect_TOL_SOLID, 1.2));
        ais->SetTransparency(style == DisplayStyle::Transparent ? 0.55 : appearance ? 1.0 - appearance->face.a : 0.0);

        const bool wire = style == DisplayStyle::Wireframe || style == DisplayStyle::HiddenLines;
        context->SetDisplayMode(ais, wire ? AIS_WireFrame : AIS_Shaded, false);
    }

    int quality = 0;   ///< see Viewport::SetQuality

    /// A face decal can have a different substrate on each assembly instance.
    struct Picture {
        Handle(Graphic3d_Texture2D) original;
        std::map<std::string, Handle(Graphic3d_Texture2D)> decals;
        bool opaque = false;
        bool missing = false;
    };
    std::map<std::string, Picture> textures;
    bool UsesDecals() const;
    /// Faces covered with pictures, by the body presentation they belong to.
    std::map<const AIS_ColoredShape*, std::vector<Handle(AIS_InteractiveObject)>> textured;

    int textureLimit = 0;   ///< see Viewport::SetTextureLimit

    Handle(Graphic3d_Texture2D) TextureFor(const std::string& picture, std::optional<Color> substrate) {
        Picture& cached = textures[picture];
        if (cached.missing) return {};
        if (cached.opaque || (!substrate && !cached.original.IsNull())) return cached.original;
        const std::string key = substrate ? doc::ColorToHex(*substrate) : std::string{};
        if (const auto it = cached.decals.find(key); it != cached.decals.end()) return it->second;
        const auto bytes = look.pictures.find(picture);
        if (bytes == look.pictures.end()) return {};
        auto image = DecodeImage(bytes->second);
        if (!image) {
            cached.missing = true;
            return {};
        }
        cached.opaque = true;
        for (std::size_t i = 3; i < image->rgba.size(); i += 4)
            if (image->rgba[i] != 255) {
                cached.opaque = false;
                break;
            }
        const bool decal = substrate && !cached.opaque;
        if (decal) CompositeDecal(image->rgba, *substrate);
        const Image fitted = FitWithin(*image, textureLimit);
        auto& texture = decal ? cached.decals[key] : cached.original;
        texture = MakePictureTexture(fitted.width, fitted.height, fitted.rgba);
        return texture;
    }

    void ClearTextured(const AIS_ColoredShape* ais) {
        const auto it = textured.find(ais);
        if (it == textured.end()) return;
        for (const auto& obj : it->second) context->Remove(obj, false);
        textured.erase(it);
    }

    /// The shown body a picked object belongs to: the body itself or the
    /// skin over its faces with a picture. None for anything else.
    ObjectId BodyOf(const Handle(SelectMgr_SelectableObject)& picked) const {
        for (const auto& s : shown) {
            if (picked.get() == s.shape.get()) return s.body;
            if (const auto it = textured.find(s.shape.get()); it != textured.end())
                for (const auto& obj : it->second)
                    if (picked.get() == obj.get()) return s.body;
        }
        return {};
    }

    /// A body's style with its look: the body's appearance, then the faces
    /// that have their own; faces with a picture are hidden on the body and
    /// drawn textured over it (TexturedFaces), with their edges.
    void ApplyLook(const Shown& s) {
        ClearTextured(s.shape.get());
        const doc::Appearance* bodyLook = look.OfBody(s.body);
        ApplyStyle(s.shape, s.body == hovered, bodyLook);
        s.shape->ClearCustomAspects();
        // Before the faces' own looks: they copy the body's aspect.
        s.shape->Attributes()->ShadingAspect()->Aspect()->SetPolygonOffset(DepthBias(s.depthBias));
        if (style == DisplayStyle::Wireframe || style == DisplayStyle::HiddenLines) return;
        const TopoDS_Shape& shape = s.shape->Shape();

        std::map<std::string, std::vector<TopoDS_Face>> pictured;   // appearance id -> faces
        TopTools_IndexedMapOfShape ownLook;
        for (const doc::Look::FaceLook& f : look.faces) {
            if (f.body != s.body) continue;
            const doc::Appearance* a = look.Find(f.appearance);
            const std::optional<TopoDS_Face> face = a ? kernel::occt::ResolveAnyFace(shape, f.face) : std::nullopt;
            if (!face) continue;
            ownLook.Add(*face);
            if (a->HasPicture()) {
                pictured[a->id].push_back(*face);
                continue;
            }
            Handle(AIS_ColoredDrawer) aspects = s.shape->CustomAspects(*face);
            const Color colour = a->face.WithAlpha(1.0f);
            aspects->SetupOwnShadingAspect();
            aspects->ShadingAspect()->SetMaterial(MaterialOf(colour, a->finish));
            aspects->ShadingAspect()->SetColor(ToQuantity(colour));
            aspects->ShadingAspect()->Aspect()->SetPolygonOffset(DepthBias(s.depthBias));
            aspects->ShadingAspect()->Aspect()->SetShaderProgram(GlassFor(a));   // not the body's, copied
            if (style != DisplayStyle::Transparent) aspects->ShadingAspect()->SetTransparency(1.0 - a->face.a);
        }
        if (bodyLook && bodyLook->HasPicture())
            for (TopExp_Explorer e(shape, TopAbs_FACE); e.More(); e.Next())
                if (!ownLook.Contains(e.Current())) pictured[bodyLook->id].push_back(TopoDS::Face(e.Current()));

        for (const auto& [id, faces] : pictured) {
            const doc::Appearance* a = look.Find(id);
            if (!a) continue;
            std::optional<Color> substrate;
            if (UsesDecals() && a != bodyLook && a->face.a >= 0.999f &&
                (!bodyLook || (!bodyLook->HasPicture() && bodyLook->face.a >= 0.999f)))
                substrate = bodyLook ? bodyLook->face : colors.body;
            const Handle(Graphic3d_Texture2D) texture = TextureFor(a->picture, substrate);
            if (texture.IsNull()) continue;   // picture missing: the body's colour stays
            // A transparent substrate cannot be baked into an RGB texture.
            // Leave its original face in place, including selection and edges.
            const bool overlay = UsesDecals() && !substrate && bodyLook && !bodyLook->HasPicture() &&
                                 bodyLook->face.a < 0.999f && !textures.at(a->picture).opaque;
            if (!overlay)
                for (const TopoDS_Face& face : faces) s.shape->CustomAspects(face)->SetHidden(true);
            const double transparency = style == DisplayStyle::Transparent ? 0.55 : 1.0 - a->face.a;
            auto bias = DepthBias(s.depthBias);
            if (overlay) bias.Units -= 1.0f;
            Handle(TexturedFaces) skin = new TexturedFaces(faces, texture, a->pictureSize, MaterialOf(Color::Hex(0xFFFFFF), a->finish),
                                                           transparency, bias);
            if (overlay) skin->SetOverlay();
            // Picked as the faces it covers (hidden on the body), unless the
            // original body before an operation is what is picked now.
            context->Display(skin, 0, original.active || overlay ? -1 : AIS_Shape::SelectionMode(TopAbs_FACE), false);
            textured[s.shape.get()].push_back(skin);
            // Their edges: the sharp ones (not seams, not between tangent faces).
            if (overlay || (style != DisplayStyle::ShadedWithEdges && style != DisplayStyle::Transparent)) continue;
            BRepLib::EncodeRegularity(shape);
            TopoDS_Compound edges;
            BRep_Builder builder;
            builder.MakeCompound(edges);
            TopTools_IndexedMapOfShape seen;
            for (const TopoDS_Face& face : faces)
                for (TopExp_Explorer e(face, TopAbs_EDGE); e.More(); e.Next()) {
                    const TopoDS_Edge& edge = TopoDS::Edge(e.Current());
                    if (seen.Contains(edge) || BRep_Tool::IsClosed(edge, face) || BRep_Tool::MaxContinuity(edge) >= GeomAbs_G1) continue;
                    seen.Add(edge);
                    builder.Add(edges, edge);
                }
            Handle(AIS_Shape) lines = new AIS_Shape(edges);
            lines->SetColor(ToQuantity(a->edges));
            lines->SetWidth(1.0);
            context->Display(lines, AIS_WireFrame, -1, false);
            textured[s.shape.get()].push_back(lines);
        }
    }

    void ClearCaps() {
        for (const auto& obj : caps.shown) context->Remove(obj, false);
        caps.shown.clear();
        caps.of.clear();
        caps.faces.clear();
        caps.colors.clear();
        caps.stale = true;
        caps.askedAt = std::chrono::steady_clock::now();
        if (!section.IsNull()) section->SetCapping(true);   // the plain fill until the hatching is there
    }

    /// Shows the hatched cut once the plane has stood still; keeps the hatching's
    /// density on screen when zooming. True when what is drawn changed.
    bool UpdateCaps() {
        if (section.IsNull() || height <= 0) return false;
        // The bodies changed under the plane (an edit, another document): again.
        bool same = caps.of.size() == shown.size();
        for (std::size_t i = 0; same && i < shown.size(); ++i) same = caps.of[i].IsEqual(shown[i].shape->Shape());
        if (!same && !caps.stale) ClearCaps();
        if (!same) {
            caps.of.clear();
            for (const auto& s : shown) caps.of.push_back(s.shape->Shape());
        }
        const auto now = std::chrono::steady_clock::now();
        bool changed = false;
        if (caps.stale) {
            if (now - caps.askedAt < kCapsDelay) return false;   // the plane is still moving
            caps.stale = false;
            caps.faces.clear();
            caps.colors.clear();
            bool failed = false;
            for (const auto& s : shown) {
                Bnd_Box box;
                BRepBndLib::Add(s.shape->Shape(), box);
                double deflection = 0.05;
                if (!box.IsVoid()) deflection = std::clamp(std::sqrt(box.SquareExtent()) * 0.001, 0.005, 1.0);
                const auto cut = kernel::occt::CutFaces(s.shape->Shape(), *sectionFrame, deflection);
                if (!cut) {
                    log::Warn("Section: the cut of a body is not built: {}", cut.GetError().message);
                    failed = true;
                    break;
                }
                Quantity_Color color;
                s.shape->Color(color);
                caps.faces.push_back(*cut);
                caps.colors.push_back(color);
            }
            if (failed) {
                caps.faces.clear();   // the plain fill stays: better than a cut half hatched
                return false;
            }
            caps.tile = 0.0;   // shown below
            changed = true;
        }
        if (caps.faces.empty()) return changed;
        // A tile of `kHatchTilePixels` on screen, in steps of two so it does not swim when zooming.
        const double mmPerPixel = view->Camera()->Scale() / height;
        const double tile = std::pow(2.0, std::round(std::log2(std::max(mmPerPixel * kHatchTilePixels, 1e-9))));
        if (std::abs(tile - caps.tile) < 1e-12 && !changed) return false;
        caps.tile = tile;
        for (const auto& obj : caps.shown) context->Remove(obj, false);
        caps.shown.clear();
        // Drawn on the cutting plane itself: the plane must not clip them away.
        Handle(Graphic3d_SequenceOfHClipPlane) noPlanes = new Graphic3d_SequenceOfHClipPlane();
        noPlanes->SetOverrideGlobal(true);
        for (std::size_t i = 0; i < caps.faces.size(); ++i) {
            if (caps.faces[i].empty()) continue;
            Graphic3d_MaterialAspect material(Graphic3d_NameOfMaterial_UserDefined);
            Handle(TexturedFaces) cut = new TexturedFaces(caps.faces[i], caps.hatch, tile, material, 0.0, Graphic3d_PolygonOffset{}, caps.colors[i]);
            cut->SetClipPlanes(noPlanes);
            context->Display(cut, 0, -1, false);   // never picked: the body under it is
            caps.shown.push_back(cut);
        }
        section->SetCapping(caps.shown.empty());   // one fill, not two fighting
        return true;
    }

    void ApplyStyleAll() {
        for (const Shown& s : shown) {
            ApplyLook(s);
            context->Redisplay(s.shape, false);
        }
        if (!selectedFaces.empty()) ShowSelected();   // redisplayed shapes come back unselected
        view->SetComputedMode(style == DisplayStyle::HiddenLines);
        dirty = true;
    }

    /// Point on the plane through the camera centre, under a screen pixel.
    Vec3 FocalPoint(Vec2 pixel) const {
        const Handle(Graphic3d_Camera) cam = Camera();
        const Vec3 center = ToVec(cam->Center().XYZ());
        const Vec3 up = ToVec(cam->Up().XYZ());
        const Vec3 dir = ToVec(cam->Direction().XYZ());
        const Vec3 right = dir.Cross(up).Normalized();
        const double mmpp = cam->Scale() / height;
        return center + right * ((pixel.x - width / 2) * mmpp) + up * ((height / 2 - pixel.y) * mmpp);
    }
};

// --- Viewport ---------------------------------------------------------------

namespace {
/// The clock StepAnimation's `now` comes from: glfwGetTime on the desktop;
/// on phones and tablets (no GLFW) a steady clock from its epoch — platform::Window::Time
/// there is the same (Application passes it to StepAnimation).
double AnimationClock() {
#if defined(BZ_MOBILE)
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
#else
    return glfwGetTime();
#endif
}
} // namespace

// «Кадр» in tiles. The picture is drawn by a view of its own on the same
// scene (camera, background, smoothing are a view's), into an off-screen
// buffer tile by tile, a few tiles per frame. What a view does not own — the
// bodies' style and «Живой вид» — is set for the whole picture and shows in
// the window too while it is made, and is put back after.
struct Viewport::Impl::PhotoJob {
    PhotoOptions                    options;
    Handle(V3d_View)                view;
    Handle(Aspect_NeutralWindow)    window;
    Handle(Standard_Transient)      fbo;
    std::vector<std::uint8_t>       whiteTile;   ///< only the second pass needs scratch space
    int                             passes = 1, pass = 0;
    int                             tile = 0, tilesX = 1, tilesY = 1, tileSize = 512;
    PhotoState                      state = PhotoState::Running;
    std::optional<Image>            result;
    // Put back afterwards.
    DisplayStyle                    style = DisplayStyle::ShadedWithEdges;
    bool                            live = false;
    bool                            crispEdges = true;
};

bool Viewport::Impl::UsesDecals() const {
    return photo ? photo->options.look != PhotoOptions::Look::Default : cinematicPreview.has_value();
}

Viewport::Viewport() : myImpl(std::make_unique<Impl>()) {}

Viewport::~Viewport() {
    if (myImpl->photo) myImpl->EndPhoto();
    Impl& m = *myImpl;
    if (!m.fbo.IsNull() && !m.driver.IsNull()) m.fbo->Release(m.GlContext().get());
}

bool Viewport::Init(const NativeGlSurface& surface) {
    Impl& m = *myImpl;

#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__ANDROID__)
    // The window's own X connection, not a second one. OCCT asks "is my
    // context current?" by comparing its connection with the current one;
    // with a connection of its own the answer was always no, and it bound the
    // context to that connection before every 3D render. Under XWayland with
    // the NVIDIA driver the window then kept showing the last picture: the
    // program worked on, the screen froze once a document was open
    // (Hyprland, 2026-10).
    Handle(Aspect_DisplayConnection) display =
        surface.display ? new Aspect_DisplayConnection(static_cast<Aspect_XDisplay*>(surface.display)) : new Aspect_DisplayConnection();
#else
    Handle(Aspect_DisplayConnection) display = new Aspect_DisplayConnection();
#endif
    m.driver = new OpenGl_GraphicDriver(display, false);
#if defined(__ANDROID__)
    // EGL: OCCT must be told the display, context and configuration of the
    // app's context itself, or it refuses the window ("EGL does not provide
    // compatible configurations").
    if (!m.driver->InitEglContext(surface.display, surface.glContext, surface.eglConfig)) {
        log::Error("Viewport: OCCT did not take the EGL context");
        return false;
    }
#endif
    m.driver->ChangeOptions().buffersNoSwap = true;
    // Render plain sRGB colours into our RGBA8 texture. OCCT's linear-light
    // pipeline relies on an sRGB-capable output, which the window may not
    // have (often on Windows); the result would differ per platform.
    m.driver->ChangeOptions().sRGBDisable = true;

    m.viewer = new V3d_Viewer(m.driver);
    m.keyLight = SetUpLights(m.viewer);
    m.context = new AIS_InteractiveContext(m.viewer);
    m.context->SetPixelTolerance(7);   // edges are thin: give the cursor a few pixels

    // Pre-highlight (hover) and selection styles: a light-blue tint.
    for (auto type : {Prs3d_TypeOfHighlight_LocalDynamic, Prs3d_TypeOfHighlight_Dynamic}) {
        Handle(Prs3d_Drawer) s = m.context->HighlightStyle(type);
        s->SetColor(ToQuantity(m.colors.hover));
        s->SetDisplayMode(AIS_Shaded);
        s->SetTransparency(0.6f);   // a soft tint: the body colour shows through
        // In the body's own layer: the part of a face hidden behind a wall
        // stays hidden (the default overlay layer shows it through the wall).
        s->SetZLayer(Graphic3d_ZLayerId_UNKNOWN);
        // A hovered edge (fillet, chamfer) is drawn thick enough to see.
        const Handle(Prs3d_LineAspect) thick = new Prs3d_LineAspect(ToQuantity(m.colors.hover), Aspect_TOL_SOLID, 3.5);
        s->SetWireAspect(thick);
        s->SetLineAspect(thick);
        s->SetUnFreeBoundaryAspect(thick);
        s->SetFreeBoundaryAspect(thick);
    }
    for (auto type : {Prs3d_TypeOfHighlight_LocalSelected, Prs3d_TypeOfHighlight_Selected}) {
        Handle(Prs3d_Drawer) s = m.context->HighlightStyle(type);
        s->SetColor(ToQuantity(m.colors.selection));
        s->SetDisplayMode(AIS_Shaded);
        s->SetTransparency(0.25f);
    }

    m.view = m.viewer->CreateView();
    m.view->SetImmediateUpdate(false);
    m.view->Camera()->SetProjectionType(Graphic3d_Camera::Projection_Orthographic);
    if (m.view->ShadingModel() != Graphic3d_TypeOfShadingModel_Phong) m.view->SetShadingModel(Graphic3d_TypeOfShadingModel_Phong);
    Graphic3d_RenderingParams& params = m.view->ChangeRenderingParams();
    params.NbMsaaSamples = 4;
    // Plain blending: the tints here are light, and order-independent
    // transparency costs several passes over the whole scene every frame.
    params.TransparencyMethod = Graphic3d_RTM_BLEND_UNORDERED;
    params.IsAntialiasingEnabled = true;

    m.occtWindow = new Aspect_NeutralWindow();
    m.occtWindow->SetVirtual(true);
    m.occtWindow->SetSize(m.fbWidth, m.fbHeight);
    m.occtWindow->SetNativeHandle(HandleAs<Aspect_Drawable>(surface.window));
    const auto glContext = static_cast<Aspect_RenderingContext>(surface.glContext);
    if (!glContext) {
        log::Error("Viewport: no native OpenGL context");
        return false;
    }
    m.view->SetWindow(m.occtWindow, glContext);
    m.renderingContext = glContext;
    SetColors(m.colors);
    SetCamera({});
    log::Info("Viewport: OpenGL ready");
    return true;
}

void Viewport::SetSize(double width, double height, double pixelScale) {
    Impl& m = *myImpl;
    width = std::max(width, 1.0);
    height = std::max(height, 1.0);
    if (width == m.width && height == m.height && pixelScale == m.pixelScale) return;
    m.width = width;
    m.height = height;
    m.pixelScale = pixelScale;
    m.fbWidth = std::max(1, static_cast<int>(std::lround(width * pixelScale)));
    m.fbHeight = std::max(1, static_cast<int>(std::lround(height * pixelScale)));
    m.occtWindow->SetSize(m.fbWidth, m.fbHeight);
    m.view->MustBeResized();
    m.dirty = true;
}

void Viewport::PrepareMeshes(const kernel::Model& model, int quality) {
    for (const kernel::Body& body : model.GetImpl().bodies) MeshForDisplay(body.shape, quality);
}

void Viewport::Sync(const kernel::Model& model) {
    Impl& m = *myImpl;
    if (&model == m.syncedModel && model.Revision() == m.syncedRevision) return;
    m.syncedModel = &model;
    m.syncedRevision = model.Revision();

    // A body whose shape did not change keeps its presentation: meshing and
    // the selection structures are the costly part, and most edits (a
    // sketch, a later operation) leave most bodies as they were.
    std::vector<Impl::Shown> previous = std::move(m.shown);
    m.shown.clear();
    for (const kernel::Body& body : m.bodyView.Source(model)) {
        if (std::find(m.hiddenBodies.begin(), m.hiddenBodies.end(), body.id) != m.hiddenBodies.end()) continue;
        const auto same = std::find_if(previous.begin(), previous.end(), [&](const Impl::Shown& s) {
            return !s.shape.IsNull() && s.body == body.id && s.shape->Shape().IsEqual(body.shape);
        });
        if (same != previous.end()) {
            m.shown.push_back(*same);
            same->shape.Nullify();   // taken: not removed below
            continue;
        }
        const auto kept = std::find_if(m.spare.begin(), m.spare.end(), [&](const Impl::Shown& s) {
            return s.body == body.id && s.shape->Shape().IsEqual(body.shape);
        });
        if (kept != m.spare.end()) {
            m.ApplyLook(*kept);
            m.context->Display(kept->shape, AIS_Shaded, AIS_Shape::SelectionMode(TopAbs_FACE), false);
            m.shown.push_back(*kept);
            m.spare.erase(kept);
            continue;
        }
        const Meshed meshed = MeshForDisplay(body.shape, m.quality);
        if (meshed == Meshed::Failed) log::Error("Body {} could not be meshed: shown as edges", body.name);
        else if (meshed != Meshed::AsAsked) log::Warn("Body {} meshed coarser than asked: finer meshing failed", body.name);
        Handle(AIS_ColoredShape) ais = new BodyShape(body.shape);
        const Impl::Shown fresh{body.id, ais, m.nextDepthBias};
        m.nextDepthBias = (m.nextDepthBias + 1) % Impl::kDepthBiasClasses;
        m.ApplyLook(fresh);
        if (meshed == Meshed::Coarser || meshed == Meshed::Coarsest) SetMeshPrecisionFor(ais->Attributes(), m.quality, meshed);
        m.context->Display(ais, meshed == Meshed::Failed ? AIS_WireFrame : AIS_Shaded, AIS_Shape::SelectionMode(TopAbs_FACE), false);
        m.shown.push_back(fresh);
    }
    for (const auto& s : previous) {
        if (s.shape.IsNull()) continue;
        m.ClearTextured(s.shape.get());
        m.context->Erase(s.shape, false);
        m.spare.push_back(s);
    }
    while (m.spare.size() > Impl::kSpare) {
        m.context->Remove(m.spare.front().shape, false);
        m.spare.erase(m.spare.begin());
    }
    // Decorations (cosmetic threads) that did not change keep theirs.
    std::vector<Handle(AIS_Shape)> oldDecorations = std::move(m.decorations);
    m.decorations.clear();
    for (const auto& [id, shape] : model.GetImpl().decorations) {
        if (!m.bodyView.IncludesDecoration(model, id)) continue;
        const auto kept = std::find_if(oldDecorations.begin(), oldDecorations.end(),
                                       [&](const Handle(AIS_Shape)& d) { return !d.IsNull() && d->Shape().IsEqual(shape); });
        if (kept != oldDecorations.end()) {
            Quantity_Color colour;
            (*kept)->Color(colour);
            if (!colour.IsEqual(ToQuantity(m.colors.edges))) (*kept)->SetColor(ToQuantity(m.colors.edges));   // the theme changed
            m.decorations.push_back(*kept);
            kept->Nullify();
            continue;
        }
        Handle(AIS_Shape) ais = new AIS_Shape(shape);
        ais->SetColor(ToQuantity(m.colors.edges));
        ais->SetWidth(1.4);
        SetMeshPrecision(ais->Attributes(), m.quality);
        m.context->Display(ais, AIS_WireFrame, -1, false);
        m.decorations.push_back(ais);
    }
    for (const auto& d : oldDecorations)
        if (!d.IsNull()) m.context->Remove(d, false);
    m.ActivateShown();
    // Picked entities belonged to the old shapes.
    if (!m.measuring.picked[0].IsNull() || !m.measuring.picked[1].IsNull()) ClearMeasure();
    m.bounds = model.BoundingBox();
    m.view->SetComputedMode(m.style == DisplayStyle::HiddenLines);
    m.UpdateFloor();
    m.dirty = true;
}

void Viewport::ForgetSynced() {
    Impl& m = *myImpl;
    // From scratch indeed: Sync keeps a presentation whose shape did not
    // change, so after a crash in drawing or meshing the same (possibly
    // broken) presentation and triangles were drawn again and crashed again —
    // the recovery loop of BZ-HANG-766282 («Кубик монолит», 12.11.2026).
    // Each step guarded on its own: the context may be what is broken.
    const auto drop = [&](std::vector<Impl::Shown>& list) {
        for (const Impl::Shown& s : list) {
            if (s.shape.IsNull()) continue;
            guard::RunGuarded([&] {
                try {
                    m.ClearTextured(s.shape.get());
                    m.context->Remove(s.shape, false);
                } catch (...) {
                }
            });
            guard::RunGuarded([&] {
                try {
                    BRepTools::Clean(s.shape->Shape());   // its triangles too: meshed again
                } catch (...) {
                }
            });
        }
        list.clear();
    };
    drop(m.shown);
    drop(m.spare);
    m.syncedModel = nullptr;
    m.syncedRevision = static_cast<std::uint64_t>(-1);
    m.surroundings.model = nullptr;
    m.surroundings.revision = 0;
    m.dirty = true;
}

void Viewport::Hover(std::optional<Vec2> pixel) {
    prof::Scope profile("hover");
    Impl& m = *myImpl;
    if (pixel == m.hoverPixel) return;
    m.hoverPixel = pixel;
    if (!pixel) {
        if (m.context->HasDetected()) {
            m.context->ClearDetected(false);
            m.dirty = true;
        }
        return;
    }
    const auto px = static_cast<int>(std::lround(pixel->x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel->y * m.pixelScale));
    // Redraw only when what is under the cursor changed: moving across one
    // face must not repaint the whole model on every mouse event.
    const Handle(SelectMgr_EntityOwner) before = m.context->HasDetected() ? m.context->DetectedOwner() : nullptr;
    m.context->MoveTo(px, py, m.view, false);
    const Handle(SelectMgr_EntityOwner) after = m.context->HasDetected() ? m.context->DetectedOwner() : nullptr;
    if (before != after) m.dirty = true;
}

void Viewport::SetColors(const ViewportColors& colors) {
    Impl& m = *myImpl;
    m.colors = colors;
    if (!m.cinematicPreview) m.view->SetBgGradientColors(ToQuantity(colors.backgroundTop), ToQuantity(colors.backgroundBottom),
                                colors.radialBackground ? Aspect_GradientFillMethod_Elliptical : Aspect_GradientFillMethod_Vertical, false);
    for (auto type : {Prs3d_TypeOfHighlight_LocalDynamic, Prs3d_TypeOfHighlight_Dynamic})
        m.context->HighlightStyle(type)->SetColor(ToQuantity(colors.hover));
    for (auto type : {Prs3d_TypeOfHighlight_LocalSelected, Prs3d_TypeOfHighlight_Selected})
        m.context->HighlightStyle(type)->SetColor(ToQuantity(colors.selection));
    m.ApplyStyleAll();
    m.floorFor.reset();   // the floor takes the background's colour
    m.UpdateFloor();
}

void Viewport::SetDisplayStyle(DisplayStyle style) {
    if (myImpl->style == style) return;
    myImpl->style = style;
    myImpl->ApplyStyleAll();
    myImpl->UpdateFloor();
}

void Viewport::SetLive(bool on) {
    Impl& m = *myImpl;
    if (m.live == on) return;
    m.live = on;
    // No shadow map: OCCT's has a hard edge at any resolution (see
    // FloorShadow.h). The floor carries a soft shadow of its own.
    m.ApplyStyleAll();
    m.UpdateFloor();
    m.dirty = true;
}

bool Viewport::IsLive() const { return myImpl->live; }

void Viewport::SetCrispEdges(bool on) {
    Impl& m = *myImpl;
    if (m.crispEdges == on) return;
    m.crispEdges = on;
    m.ApplyStyleAll();
    m.dirty = true;
}

void Viewport::SetQuality(int level) {
    Impl& m = *myImpl;
    level = std::clamp(level, 0, 2);
    if (m.quality == level) return;
    m.quality = level;
    static constexpr int kSamples[] = {4, 2, 0};
    m.view->ChangeRenderingParams().NbMsaaSamples = kSamples[level];
    // New tessellation: the old triangles stay on the shape until cleaned.
    for (const auto& s : m.spare) m.context->Remove(s.shape, false);
    m.spare.clear();
    for (const auto& s : m.shown) {
        BRepTools::Clean(s.shape->Shape());
        s.shape->SetToUpdate();
    }
    m.ApplyStyleAll();
}

bool Viewport::SameFace(ObjectId body, const doc::FaceReference& a, const doc::FaceReference& b) const {
    for (const auto& s : myImpl->shown) {
        if (s.body != body) continue;
        const auto fa = kernel::occt::ResolveAnyFace(s.shape->Shape(), a);
        const auto fb = kernel::occt::ResolveAnyFace(s.shape->Shape(), b);
        return fa && fb && fa->IsSame(*fb);
    }
    return false;
}

std::optional<Frame> Viewport::PlaneOfFace(const SelectedFace& chosen) const {
    for (const auto& s : myImpl->shown) {
        if (s.body != chosen.body) continue;
        const auto face = kernel::occt::ResolveAnyFace(s.shape->Shape(), chosen.face);
        if (!face) return std::nullopt;
        std::optional<Frame> frame = PlanarFaceFrame(*face);
        // The side the face was chosen from (the same rule as a click in PickPlane).
        if (frame && chosen.face.IsSet() && frame->normal.Dot(chosen.face.normal) < 0) frame->normal = -frame->normal;
        return frame;
    }
    return std::nullopt;
}

void Viewport::SetBackgroundPicture(int width, int height, std::span<const std::uint8_t> rgba) {
    Impl& m = *myImpl;
    Handle(Graphic3d_Texture2D) texture;
    if (width > 0 && height > 0) texture = MakePictureTexture(width, height, rgba);
    m.backgroundPicture = texture;
    if (!m.cinematicPreview) m.view->SetBackgroundImage(texture, Aspect_FM_STRETCH, false);
    m.dirty = true;
}

void Viewport::SetTextureLimit(int maxSide) {
    Impl& m = *myImpl;
    maxSide = std::max(0, maxSide);
    if (maxSide == m.textureLimit) return;
    m.textureLimit = maxSide;
    m.textures.clear();   // made again at the new size
    m.ApplyStyleAll();
}

void Viewport::SetLook(const doc::Look& look, const void* owner, std::uint64_t revision) {
    Impl& m = *myImpl;
    if (revision == m.lookRevision && owner == m.lookOwner) return;
    m.lookRevision = revision;
    m.lookOwner = owner;
    m.look = look;
    m.textures.clear();   // made again from this look's pictures
    m.ApplyStyleAll();
    m.UpdateFloor();   // a see-through body casts a lighter shadow
}

void Viewport::SetHiddenBodies(std::vector<ObjectId> bodies) {
    Impl& m = *myImpl;
    if (bodies == m.hiddenBodies) return;
    m.hiddenBodies = std::move(bodies);
    m.syncedRevision = static_cast<std::uint64_t>(-1);   // the next Sync shows or leaves them out
}

void Viewport::SetHoveredBody(ObjectId body) {
    if (myImpl->hovered == body) return;
    myImpl->hovered = body;
    myImpl->ApplyStyleAll();
}

void Viewport::Render() {
    Impl& m = *myImpl;
    const Handle(OpenGl_Context) gl = m.GlContext();
    if (gl.IsNull()) {
        // The OpenGL context is created lazily by the first redraw.
        m.view->Redraw();
    }
    const Handle(OpenGl_Context) ctx = m.GlContext();
    if (ctx.IsNull()) return;

    if (m.fbo.IsNull() || m.fbo->GetVPSizeX() != m.fbWidth || m.fbo->GetVPSizeY() != m.fbHeight) {
        if (m.fbo.IsNull()) m.fbo = new OpenGl_FrameBuffer();
        m.fbo->Release(ctx.get());
        if (!m.fbo->Init(ctx, Graphic3d_Vec2i(m.fbWidth, m.fbHeight), kGlRgba8, kGlDepth24Stencil8)) {
            log::Error("Viewport: cannot create a {}x{} framebuffer", m.fbWidth, m.fbHeight);
            return;
        }
        m.view->View()->SetFBO(m.fbo);
        m.view->MustBeResized();
    }
    const bool hatchChanged = m.UpdateCaps();
    m.ShowFloorForCamera();
    // While a picture is made, frames come for it: the window's own view is
    // drawn only when something changed in it.
    if (m.dirty || !m.photo || m.animating || hatchChanged) m.view->Redraw();
    m.fbo->UnbindBuffer(ctx);
    m.dirty = hatchChanged;   // the cut's look changes: OCCT shows it a frame later
    if (m.photo) {
        m.StepPhoto(12.0);
        if (m.photo->state != PhotoState::Running) FinishPhoto();
        m.fbo->BindBuffer(ctx);   // the picture's buffer was the last bound
        m.fbo->UnbindBuffer(ctx);
    }
}

std::string Viewport::HandBackToWindow() {
    const Handle(OpenGl_Context) ctx = myImpl->GlContext();
    if (ctx.IsNull() || ctx->core11fwd == nullptr) return {};
    OpenGl_GlCore11Fwd& gl = *ctx->core11fwd;
    // What OCCT left: on Hyprland with an NVIDIA card the window froze on its
    // last picture once a document was open (2026-10), as if the interface
    // went to a framebuffer or buffer nobody shows. Logged when it changes.
    GLint drawFbo = 0, readFbo = 0, drawBuffer = 0;
    GLboolean mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
    gl.glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
    gl.glGetIntegerv(GL_DRAW_BUFFER, &drawBuffer);
    gl.glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    const bool scissor = gl.glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE;
    const GLenum error = gl.glGetError();
    std::string state = std::format("draw framebuffer {}, read framebuffer {}, draw buffer 0x{:x}, colour writes {}{}{}{}, scissor {}, "
                                    "OpenGL error 0x{:x}",
                                    drawFbo, readFbo, drawBuffer, mask[0] ? 'r' : '-', mask[1] ? 'g' : '-', mask[2] ? 'b' : '-',
                                    mask[3] ? 'a' : '-', scissor ? "on" : "off", error);
    // The window's own framebuffer and its back buffer, everything written.
    if (ctx->arbFBO != nullptr) ctx->arbFBO->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    ctx->SetDrawBuffer(GL_BACK);   // OCCT's own call: OCCT 7.6 has no glDrawBuffer in core11fwd
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.glDisable(GL_SCISSOR_TEST);
    return state;
}

unsigned Viewport::TextureId() const {
    const Impl& m = *myImpl;
    if (m.fbo.IsNull() || m.fbo->ColorTexture().IsNull()) return 0;
    return m.fbo->ColorTexture()->TextureId();
}

bool Viewport::NeedsRender() const {
    // A cut waiting for its hatching: frames until it is built (kCapsDelay).
    return myImpl->dirty || myImpl->animating || myImpl->photo || (!myImpl->section.IsNull() && myImpl->caps.stale);
}

ViewProjection Viewport::Projection() const {
    const Impl& m = *myImpl;
    const Handle(Graphic3d_Camera) cam = m.Camera();
    cam->SetAspect(m.width / m.height);
    const Graphic3d_Mat4d vp = cam->ProjectionMatrix() * cam->OrientationMatrix();
    ViewProjection out;
    for (std::size_t r = 0; r < 4; ++r)
        for (std::size_t c = 0; c < 4; ++c)
            out.matrix[r * 4 + c] = vp.GetValue(static_cast<unsigned>(r), static_cast<unsigned>(c));
    out.width = m.width;
    out.height = m.height;
    out.direction = ToVec(cam->Direction().XYZ());
    out.up = ToVec(cam->Up().XYZ());
    out.mmPerPixel = cam->Scale() / m.height;
    return out;
}

CameraState Viewport::Camera() const {
    const Handle(Graphic3d_Camera) cam = myImpl->Camera();
    return {ToVec(cam->Eye().XYZ()), ToVec(cam->Center().XYZ()), ToVec(cam->Up().XYZ()), cam->Scale()};
}

void Viewport::SetCamera(const CameraState& state) {
    const Handle(Graphic3d_Camera) cam = myImpl->Camera();
    cam->SetEyeAndCenter(ToPnt(state.eye), ToPnt(state.center));
    cam->SetUp(ToDir(state.up));
    cam->OrthogonalizeUp();   // an up leaning toward the line of sight would tilt the next turns
    cam->SetScale(std::max(state.scale, 1e-3));
    myImpl->dirty = true;
}

std::optional<Image> Viewport::Snapshot(const CameraState& camera, int width, int height) {
    Impl& m = *myImpl;
    if (m.GlContext().IsNull()) m.view->Redraw();   // the context comes with the first redraw
    if (m.GlContext().IsNull() || width < 16 || height < 16) return std::nullopt;
    const CameraState before = Camera();
    SetCamera(camera);
    m.ShowFloorForCamera();   // from below the picture shows no floor, whatever the window does
    Image_AlienPixMap pixels;
    V3d_ImageDumpOptions options;
    options.Width      = width;
    options.Height     = height;
    options.BufferType = Graphic3d_BT_RGBA;
    bool done = false;
    try {
        done = m.view->ToPixMap(pixels, options);
    } catch (const Standard_Failure& e) {
        log::Error("Viewport: snapshot failed: {}", e.GetMessageString());
    }
    SetCamera(before);
    m.ShowFloorForCamera();
    if (!done || pixels.IsEmpty()) return std::nullopt;
    Image out;
    out.width  = static_cast<int>(pixels.SizeX());
    out.height = static_cast<int>(pixels.SizeY());
    out.rgba.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4);
    // The bytes as drawn (the window shows the same), rows top to bottom.
    const bool rgba = pixels.Format() == Image_Format_RGBA;
    const bool bgra = pixels.Format() == Image_Format_BGRA;
    if (!rgba && !bgra) return std::nullopt;
    for (int y = 0; y < out.height; ++y) {
        // Row(0) is the top row whichever way the bytes lie (Image_PixMap
        // applies its own top-down order).
        const std::uint8_t* from = pixels.Row(static_cast<std::size_t>(y));
        std::uint8_t* to = &out.rgba[static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width) * 4];
        for (int x = 0; x < out.width; ++x, from += 4, to += 4) {
            to[0] = bgra ? from[2] : from[0];
            to[1] = from[1];
            to[2] = bgra ? from[0] : from[2];
            to[3] = 255;
        }
    }
    return out;
}

std::array<double, 4> Viewport::PhotoFrame(double aspect) const {
    const Impl& m = *myImpl;
    aspect = std::max(aspect, 0.05);
    const double w = m.width, h = m.height;
    // The widest box of that shape the window holds, centred.
    const double fw = std::min(w, h * aspect), fh = fw / aspect;
    return {(w - fw) / 2, (h - fh) / 2, fw, fh};
}

namespace {
// Use a view-local set. Adding two lamps on top of the viewer's global
// lights clips neutral faces and turns multi-wall glass white. Key and fill
// are off-axis to avoid reflecting both lamps straight into the camera.
Handle(Graphic3d_LightSet) CinematicLights() {
    Handle(Graphic3d_LightSet) lights = new Graphic3d_LightSet();
    lights->Add(new V3d_AmbientLight(Quantity_Color(0.61, 0.61, 0.61, Quantity_TOC_RGB)));
    const auto add = [&](gp_Dir direction, Quantity_Color color) {
        Handle(V3d_DirectionalLight) lamp = new V3d_DirectionalLight(direction, color, true);
        // OCCT defaults directional lights to 20. Phong ignores intensity,
        // but the glass shader multiplies by it, bleaching the transmitted tint.
        lamp->SetIntensity(1.0f);
        lights->Add(lamp);
    };
    add(gp_Dir(0.45, -0.9, -0.6), Quantity_Color(0.44, 0.42, 0.40, Quantity_TOC_RGB));
    add(gp_Dir(-0.9, 0.15, -0.45), Quantity_Color(0.19, 0.22, 0.25, Quantity_TOC_RGB));
    return lights;
}
void PhotoBackground(const Handle(V3d_View)& view, Viewport::PhotoOptions::Background background, bool whitePass = false) {
    using Bg = Viewport::PhotoOptions::Background;
    const Color plain = Color::Hex(whitePass ? 0xFFFFFF : 0x000000);
    const Color top = background == Bg::Transparent ? plain : Color::Hex(background == Bg::Dark ? 0x3A3F47 : 0xF8F9FB);
    const Color bottom = background == Bg::Transparent ? plain : Color::Hex(background == Bg::Dark ? 0x15171B : 0xD3DBE5);
    view->SetBgGradientColors(ToQuantity(top), ToQuantity(bottom), Aspect_GradientFillMethod_Vertical, false);
}

constexpr int kPhotoTile = 512;   ///< a tile's side: a few milliseconds each on a weak laptop
}

void Viewport::SetCinematicPreview(std::optional<PhotoOptions> options) {
    Impl& m = *myImpl;
    const auto& previous = m.cinematicPreview;
    if (!previous && !options) return;
    if (previous && options && previous->look == options->look && previous->background == options->background &&
        previous->floor == options->floor) return;
    // Both looks use the same exposure. Glass Lite keeps OCCT's simple
    // material shader, which otherwise washes out on the studio gradient.
    if (options) m.view->View()->SetLights(CinematicLights());
    else m.view->UpdateLights();
    if (options) {
        if (!m.backgroundPicture.IsNull()) m.view->SetBackgroundImage(Handle(Graphic3d_Texture2D)(), Aspect_FM_STRETCH, false);
        // A neutral matte shows transparent areas in the interactive viewport.
        if (options->background == PhotoOptions::Background::Transparent) {
            const auto matte = ToQuantity(Color::Hex(0x89939E));
            m.view->SetBgGradientColors(matte, matte, Aspect_GradientFillMethod_Vertical, false);
        } else PhotoBackground(m.view, options->background);
    } else {
        m.view->SetBgGradientColors(ToQuantity(m.colors.backgroundTop), ToQuantity(m.colors.backgroundBottom),
                                    m.colors.radialBackground ? Aspect_GradientFillMethod_Elliptical : Aspect_GradientFillMethod_Vertical, false);
        if (!m.backgroundPicture.IsNull()) m.view->SetBackgroundImage(m.backgroundPicture, Aspect_FM_STRETCH, false);
    }
    if (!m.floor.IsNull()) m.context->SetViewAffinity(m.floor, m.view, !options ||
        (options->floor && options->background != PhotoOptions::Background::Transparent));
    const bool decalsChanged = options.has_value() != previous.has_value();
    m.cinematicPreview = options;
    if (decalsChanged && !m.look.pictures.empty()) m.ApplyStyleAll();
    m.dirty = true;
}

bool Viewport::BeginPhoto(const PhotoOptions& o) {
    Impl& m = *myImpl;
    using Look = PhotoOptions::Look;
    if (!FitsPhotoMemory(o)) return false;
    const bool explicitLook = o.look != Look::Default;
    if (explicitLook && (m.photo || m.photoState == PhotoState::Done)) return false;
    CancelPhoto();
    if (m.GlContext().IsNull()) m.view->Redraw();
    if (m.GlContext().IsNull() || o.width < 16 || o.height < 16) return false;
    using Bg = PhotoOptions::Background;
    if (o.look == Look::Cinematic && !m.SupportsGlassShader()) return false;
    auto job = std::make_unique<Impl::PhotoJob>();
    job->options = o;
    job->style = m.style;
    job->live = m.live;
    job->crispEdges = m.crispEdges;
    job->passes = o.background == Bg::Transparent ? 2 : 1;
    // Allocate before OCCT retains the photo view. The black pass writes
    // directly to the result. Only one white tile is ever kept alongside it.
    try {
        Image& out = job->result.emplace();
        out.width = o.width;
        out.height = o.height;
        out.rgba.resize(static_cast<std::size_t>(o.width) * static_cast<std::size_t>(o.height) * 4);
        if (job->passes == 2) job->whiteTile.resize(kPhotoTile * kPhotoTile * 4);
    } catch (const std::bad_alloc&) {
        return false;
    }
    job->tileSize = kPhotoTile;
    job->tilesX = (o.width + kPhotoTile - 1) / kPhotoTile;
    job->tilesY = (o.height + kPhotoTile - 1) / kPhotoTile;

    // The picture's own view: the window's camera, scaled so the picture
    // holds what the frame outlines (OCCT keeps the shorter side's extent:
    // the scale is that side in millimetres).
    job->window = new Aspect_NeutralWindow();
    job->window->SetVirtual(true);
    job->window->SetSize(std::min(o.width, kPhotoTile), std::min(o.height, kPhotoTile));
    job->window->SetNativeHandle(m.occtWindow->NativeHandle());
    Impl::PhotoJob& capture = *job;
    capture.view = m.viewer->CreateView();
    // The viewer retains the view after CreateView, even if setup fails.
    m.photo = std::move(job);
    try {
        capture.view->SetImmediateUpdate(false);
        capture.view->SetWindow(capture.window, m.renderingContext);
        // Work planes belong to the modelling view, including when a module
        // starts capture without opening the panel. OCCT can reuse view IDs.
        for (const auto& plane : m.planeShapes) m.context->SetViewAffinity(plane, capture.view, !explicitLook);
        capture.view->Camera()->Copy(m.view->Camera());
        const double aspect = static_cast<double>(o.width) / o.height;
        const auto frame = PhotoFrame(aspect);
        const double mmPerPixel = m.view->Camera()->Scale() / (m.width >= m.height ? m.height : m.width);
        capture.view->Camera()->SetScale(std::max(1e-3, (aspect >= 1.0 ? frame[3] : frame[2]) * mmPerPixel));
        capture.view->Camera()->SetAspect(aspect);
        // As the window draws it, with smoother edges: a picture is looked at closely.
        Graphic3d_RenderingParams& params = capture.view->ChangeRenderingParams();
        params = m.view->RenderingParams();
        params.NbMsaaSamples = 8;
        // The standard capture inherits the all-transparent display style.
        // The explicit looks both use the document's own opacity and materials.
        const bool inheritTransparent = o.look == Look::Default && m.style == DisplayStyle::Transparent;
        const DisplayStyle shot = inheritTransparent ? m.style : o.edges ? DisplayStyle::ShadedWithEdges : DisplayStyle::Shaded;
        if (explicitLook) {
            // Camera-relative studio lights belong to the capture view. The
            // interactive view keeps its lights and the scene keeps its materials.
            capture.view->View()->SetLights(CinematicLights());
        }
        if (shot != m.style || (!m.look.pictures.empty() && explicitLook != m.cinematicPreview.has_value())) {
            m.style = shot;
            m.ApplyStyleAll();
        }
        if (explicitLook && !o.edges) SetCrispEdges(false);
        SetLive(o.look != Look::GlassLite);
        m.floorFor.reset();
        m.UpdateFloor();
        m.dirty = true;
        return true;
    } catch (const Standard_Failure& error) {
        log::Error("Viewport: cannot prepare photo: {}", error.GetMessageString());
        CancelPhoto();
        return false;
    }
}

void Viewport::Impl::EndPhoto() {
    if (!photo) return;
    std::unique_ptr<PhotoJob> job = std::move(photo);
    if (!job->fbo.IsNull()) job->view->View()->FBORelease(job->fbo);
    job->view->Remove();
    // Removing the photo view can leave OCCT's shared shader manager
    // without a context. Redisplay below must use the surviving window.
    if (const Handle(OpenGl_Context) gl = GlContext(); !gl.IsNull()) gl->MakeCurrent();
    const bool decalsChanged = (job->options.look != PhotoOptions::Look::Default) != cinematicPreview.has_value();
    if (job->style != style || job->crispEdges != crispEdges || (decalsChanged && !look.pictures.empty())) {
        style = job->style;
        crispEdges = job->crispEdges;
        ApplyStyleAll();
    }
    photoEndLive = job->live;
    if (job->state == PhotoState::Done) photoDone = std::move(job->result);
    photoState = job->state;
    dirty = true;
}

void Viewport::Impl::StepPhoto(double budgetMs) {
    PhotoJob& job = *photo;
    const auto started = std::chrono::steady_clock::now();
    using Bg = PhotoOptions::Background;
    const PhotoOptions& o = job.options;
    const Handle(Graphic3d_CView)& cview = job.view->View();
    if (job.fbo.IsNull()) {
        job.fbo = cview->FBOCreate(std::min(o.width, job.tileSize), std::min(o.height, job.tileSize));
        if (job.fbo.IsNull()) {
            job.state = PhotoState::Failed;
            return;
        }
        cview->SetFBO(job.fbo);
    }
    // See-through bodies sorted as in the window (it may have just turned live).
    job.view->ChangeRenderingParams().TransparencyMethod = view->RenderingParams().TransparencyMethod;
    // The floor: in the picture when asked and the background is not clear.
    if (!floor.IsNull()) context->SetViewAffinity(floor, job.view, o.floor && o.background != Bg::Transparent);
    const int tiles = job.tilesX * job.tilesY;
    try {
        do {
            // Over black, then over white: what changes is the background,
            // by how much tells how see-through a pixel is (exact at smoothed
            // edges too).
            PhotoBackground(job.view, o.background, job.pass == 1);

            const int tx = job.tile % job.tilesX, ty = job.tile / job.tilesX;
            Graphic3d_CameraTile tile;
            tile.TotalSize = Graphic3d_Vec2i(o.width, o.height);
            tile.TileSize = Graphic3d_Vec2i(job.tileSize, job.tileSize);
            tile.Offset = Graphic3d_Vec2i(tx * job.tileSize, ty * job.tileSize);
            const Graphic3d_CameraTile cropped = tile.Cropped();
            const auto width = static_cast<std::size_t>(cropped.TileSize.x());
            const auto height = static_cast<std::size_t>(cropped.TileSize.y());
            const auto stride = static_cast<std::size_t>(o.width) * 4;
            const auto top = static_cast<std::size_t>(o.height - cropped.Offset.y() - cropped.TileSize.y());
            auto* output = job.result->rgba.data() + top * stride + static_cast<std::size_t>(cropped.Offset.x()) * 4;
            Image_PixMap part;
            part.SetTopDown(true);
            if (!part.InitWrapper(Image_Format_RGBA, job.pass == 0 ? output : job.whiteTile.data(),
                                  width, height, job.pass == 0 ? stride : width * 4)) {
                job.state = PhotoState::Failed;
                return;
            }
            job.view->Camera()->SetTile(cropped);
            cview->FBOChangeViewport(job.fbo, cropped.TileSize.x(), cropped.TileSize.y());
            SetSilhouetteWidth(kSilhouetteWidth * std::min(cropped.TileSize.x(), cropped.TileSize.y()) / std::min(o.width, o.height));
            job.view->Redraw();
            SetSilhouetteWidth(kSilhouetteWidth);
            if (!cview->BufferDump(part, Graphic3d_BT_RGBA)) {
                job.state = PhotoState::Failed;
                return;
            }
            if (++job.pass == job.passes) {
                for (std::size_t row = 0; row < height; ++row) {
                    const auto* white = job.passes == 2 ? job.whiteTile.data() + row * width * 4 : nullptr;
                    FinishPhotoRow(output + row * stride, white, width);
                }
                job.pass = 0;
                if (++job.tile == tiles) break;
            }
        } while (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() < budgetMs);
    } catch (const Standard_Failure& e) {
        log::Error("Viewport: photo failed: {}", e.GetMessageString());
        SetSilhouetteWidth(kSilhouetteWidth);
        job.state = PhotoState::Failed;
        return;
    }
    if (job.tile == tiles) job.state = PhotoState::Done;
}

Viewport::PhotoState Viewport::PhotoStatus() const {
    return myImpl->photo ? PhotoState::Running : myImpl->photoState;
}

double Viewport::PhotoProgress() const {
    const auto& job = myImpl->photo;
    if (!job) return myImpl->photoState == PhotoState::Done ? 1.0 : 0.0;
    const double tiles = job->tilesX * job->tilesY;
    return std::clamp((job->tile * job->passes + job->pass) / (job->passes * tiles), 0.0, 1.0);
}

std::optional<Image> Viewport::TakePhoto() {
    Impl& m = *myImpl;
    if (m.photo || m.photoState != PhotoState::Done) return std::nullopt;
    m.photoState = PhotoState::None;
    return std::exchange(m.photoDone, std::nullopt);
}

void Viewport::CancelPhoto() {
    Impl& m = *myImpl;
    if (m.photo) {
        m.photo->state = PhotoState::None;
        m.photo->result.reset();
        FinishPhoto();
    }
    m.photoState = PhotoState::None;
    m.photoDone.reset();
}

void Viewport::FinishPhoto() {
    Impl& m = *myImpl;
    m.EndPhoto();
    SetLive(m.photoEndLive);
    m.floorFor.reset();
    m.UpdateFloor();
}

std::optional<Image> Viewport::Photo(const PhotoOptions& o) {
    Impl& m = *myImpl;
    try {
        if (!BeginPhoto(o)) return std::nullopt;
        while (m.photo && m.photo->state == PhotoState::Running) m.StepPhoto(1e9);
    } catch (...) {
        if (o.look != PhotoOptions::Look::Default && m.photo) CancelPhoto();
        throw;
    }
    FinishPhoto();
    return TakePhoto();
}

std::optional<Image> Viewport::Preview(Vec3 direction, Vec3 up, int size) {
    Impl& m = *myImpl;
    if (!m.bodyView.CanPreview() || m.shown.empty() || size < 16) return std::nullopt;
    // Only the model: no planes, sketch marks, section or background picture.
    std::vector<Handle(AIS_InteractiveObject)> hidden;
    for (const auto& list : {std::cref(m.planeShapes), std::cref(m.decorations), std::cref(m.overlapShapes)})
        for (const Handle(AIS_Shape)& s : list.get())
            if (!s.IsNull() && m.context->IsDisplayed(s)) {
                m.context->Erase(s, false);
                hidden.push_back(s);
            }
    if (!m.section.IsNull()) m.view->RemoveClipPlane(m.section);
    if (!m.backgroundPicture.IsNull()) m.view->SetBackgroundImage(Handle(Graphic3d_Texture2D)(), Aspect_FM_STRETCH, false);
    m.noFloor = true;   // a file's thumbnail: the part alone, on transparency
    m.UpdateFloor();

    // The same picture on black and on white: where they differ is how much
    // of the background shows through, so the preview has real transparency
    // (soft edges included) whatever the theme.
    const CameraState camera = FitCamera(direction, up, {}, 1.06, 1.0);
    const auto onBackground = [&](const Quantity_Color& colour) {
        m.view->SetBgGradientColors(colour, colour, Aspect_GradientFillMethod_Vertical, false);
        return Snapshot(camera, size, size);
    };
    const std::optional<Image> dark = onBackground(Quantity_Color(Quantity_NOC_BLACK));
    const std::optional<Image> light = onBackground(Quantity_Color(Quantity_NOC_WHITE));

    m.view->SetBgGradientColors(ToQuantity(m.colors.backgroundTop), ToQuantity(m.colors.backgroundBottom),
                                m.colors.radialBackground ? Aspect_GradientFillMethod_Elliptical : Aspect_GradientFillMethod_Vertical, false);
    if (!m.backgroundPicture.IsNull()) m.view->SetBackgroundImage(m.backgroundPicture, Aspect_FM_STRETCH, false);
    if (!m.section.IsNull()) m.view->AddClipPlane(m.section);
    for (const Handle(AIS_InteractiveObject)& s : hidden) m.context->Display(s, false);
    m.noFloor = false;
    m.UpdateFloor();
    m.dirty = true;

    if (!dark || !light || dark->width != light->width || dark->height != light->height) return std::nullopt;
    Image out = *dark;
    bool any = false;
    for (std::size_t i = 0; i + 3 < out.rgba.size(); i += 4) {
        // light - dark = 255 * (1 - alpha) in each channel; the mean is the steadiest.
        const int through = (int(light->rgba[i]) - dark->rgba[i] + int(light->rgba[i + 1]) - dark->rgba[i + 1] +
                             int(light->rgba[i + 2]) - dark->rgba[i + 2]) / 3;
        const int alpha = std::clamp(255 - through, 0, 255);
        out.rgba[i + 3] = static_cast<std::uint8_t>(alpha);
        if (alpha > 0) {
            any = true;
            for (int c = 0; c < 3; ++c)   // on black the colour is premultiplied: undo it
                out.rgba[i + c] = static_cast<std::uint8_t>(std::min(255, dark->rgba[i + c] * 255 / alpha));
        } else {
            out.rgba[i] = out.rgba[i + 1] = out.rgba[i + 2] = 0;
        }
    }
    if (!any) return std::nullopt;
    return out;
}

void Viewport::Orbit(double yaw, double pitch, Vec3 pivot, bool turntable) {
    CameraState c = Camera();
    const Vec3 dir = (c.center - c.eye).Normalized();
    const Vec3 right = dir.Cross(c.up).Normalized();

    gp_Trsf pitchRot, yawRot;
    pitchRot.SetRotation(gp_Ax1(ToPnt(pivot), ToDir(right)), -pitch);
    // Free: sideways drag turns about the screen's vertical, whatever the
    // view (a model seen from the top no longer spins in its own plane).
    yawRot.SetRotation(gp_Ax1(ToPnt(pivot), turntable ? gp::DZ() : ToDir(c.up)), -yaw);
    const gp_Trsf t = yawRot.Multiplied(pitchRot);

    const gp_Pnt eye = ToPnt(c.eye).Transformed(t);
    const gp_Pnt center = ToPnt(c.center).Transformed(t);
    const gp_Dir up = ToDir(c.up).Transformed(t);
    SetCamera({ToVec(eye.XYZ()), ToVec(center.XYZ()), ToVec(up.XYZ()), c.scale});
}

void Viewport::Roll(double angle, Vec3 pivot) {
    CameraState c = Camera();
    const Vec3 dir = (c.center - c.eye).Normalized();
    // The camera turns about its own line of sight (away from the viewer):
    // a positive turn of the camera is a counter-clockwise turn of the model.
    gp_Trsf t;
    t.SetRotation(gp_Ax1(ToPnt(pivot), ToDir(dir)), angle);
    const gp_Pnt eye = ToPnt(c.eye).Transformed(t);
    const gp_Pnt center = ToPnt(c.center).Transformed(t);
    const gp_Dir up = ToDir(c.up).Transformed(t);
    SetCamera({ToVec(eye.XYZ()), ToVec(center.XYZ()), ToVec(up.XYZ()), c.scale});
}

void Viewport::Pan(double dx, double dy) {
    CameraState c = Camera();
    const Vec3 dir = (c.center - c.eye).Normalized();
    const Vec3 right = dir.Cross(c.up).Normalized();
    const double mmpp = c.scale / myImpl->height;
    const Vec3 shift = right * (-dx * mmpp) + c.up * (dy * mmpp);
    SetCamera({c.eye + shift, c.center + shift, c.up, c.scale});
}

void Viewport::ZoomAt(double factor, Vec2 pixel) {
    Impl& m = *myImpl;
    const Vec3 before = m.FocalPoint(pixel);
    CameraState c = Camera();
    c.scale = std::clamp(c.scale / factor, 1e-3, 1e7);
    SetCamera(c);
    const Vec3 after = m.FocalPoint(pixel);
    const Vec3 shift = before - after;
    SetCamera({c.eye + shift, c.center + shift, c.up, c.scale});
}

CameraState Viewport::FitCamera(Vec3 direction, Vec3 up, const Box3& extra, double margin, double aspect) const {
    const Impl& m = *myImpl;
    Box3 box = extra;
    if (m.bounds) {
        box.Include(m.bounds->min);
        box.Include(m.bounds->max);
    }
    // Empty part: frame the origin planes the UI draws (40 mm half-size at
    // least, see PlaneHalfSize in the viewport panel) with a little air.
    if (box.IsEmpty()) box = {{-45, -45, -45}, {45, 45, 45}};
    const Vec3 lo = box.min, hi = box.max;
    const Vec3 center = (lo + hi) * 0.5;
    const Vec3 dir = direction.Normalized();
    const Vec3 right = dir.Cross(up).Normalized();
    const Vec3 trueUp = right.Cross(dir).Normalized();

    double w = 0, h = 0;
    for (int i = 0; i < 8; ++i) {
        const Vec3 corner{(i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z};
        const Vec3 d = corner - center;
        w = std::max(w, std::abs(d.Dot(right)) * 2);
        h = std::max(h, std::abs(d.Dot(trueUp)) * 2);
    }
    if (aspect <= 0) aspect = m.width / m.height;
    const double scale = std::max({h, w / aspect, 1.0}) * margin;
    const double distance = (hi - lo).Length() * 2 + 100;
    return {center - dir * distance, center, trueUp, scale};
}

Box3 Viewport::ModelBounds() const {
    Box3 box;
    if (myImpl->bounds) {
        box.Include(myImpl->bounds->min);
        box.Include(myImpl->bounds->max);
    }
    return box;
}

Vec3 Viewport::ModelCenter() const {
    const Impl& m = *myImpl;
    if (!m.bounds) return {};
    return (m.bounds->min + m.bounds->max) * 0.5;
}

void Viewport::AnimateTo(const CameraState& target, double seconds) {
    Impl& m = *myImpl;
    if (seconds <= 0) {
        m.animating = false;
        SetCamera(target);
        return;
    }
    m.animFrom = Camera();
    m.animTo = target;
    m.animStart = AnimationClock();
    m.animDuration = seconds;
    m.animating = true;
}

bool Viewport::StepAnimation(double now) {
    Impl& m = *myImpl;
    if (!m.animating) return false;
    double t = std::clamp((now - m.animStart) / m.animDuration, 0.0, 1.0);
    // A clock that does not match the animation's start: finish at once
    // rather than hold the camera at the start for ever.
    if (now + 1.0 < m.animStart) t = 1.0;
    const double s = SmoothStep(t);

    const Orientation from = Orientation::FromView(m.animFrom.center - m.animFrom.eye, m.animFrom.up);
    const Orientation to = Orientation::FromView(m.animTo.center - m.animTo.eye, m.animTo.up);
    const Orientation turned = Orientation::Slerp(from, to, s);
    const double fromDist = (m.animFrom.center - m.animFrom.eye).Length();
    const double toDist = (m.animTo.center - m.animTo.eye).Length();
    const Vec3 dir = turned.Direction();
    const Vec3 center = m.animFrom.center + (m.animTo.center - m.animFrom.center) * s;
    const Vec3 up = turned.Up();
    const double dist = fromDist + (toDist - fromDist) * s;
    const double scale = m.animFrom.scale * std::pow(m.animTo.scale / m.animFrom.scale, s);
    SetCamera({center - dir * dist, center, up, scale});

    if (t >= 1.0) {
        m.animating = false;
        SetCamera(m.animTo);
    }
    return m.animating;
}

std::optional<PickResult> Viewport::Pick(Vec2 pixel) {
    Impl& m = *myImpl;
    if (m.shown.empty()) return std::nullopt;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    if (selector->NbPicked() < 1) return std::nullopt;

    PickResult result;
    result.point = ToVec(selector->PickedPoint(1).XYZ());
    const Handle(SelectMgr_EntityOwner) owner = selector->Picked(1);
    result.body = m.BodyOf(owner->Selectable());

    if (const Handle(StdSelect_BRepOwner) brep = Handle(StdSelect_BRepOwner)::DownCast(owner);
        !brep.IsNull() && brep->Shape().ShapeType() == TopAbs_FACE) {
        result.plane = PlanarFaceFrame(TopoDS::Face(brep->Shape()));
        if (const auto normal = kernel::occt::NormalAt(TopoDS::Face(brep->Shape()), result.point))
            result.face = doc::FaceReference{*normal, result.point, true};
    }
    // The face was clicked from where the camera is: its normal points
    // that way (a face's stored orientation is not reliable for this), so
    // a sketch on it is seen from the front, never from behind the part.
    if (result.plane) {
        double ex = 0, ey = 0, ez = 0;
        m.view->Proj(ex, ey, ez);   // towards the eye
        if (result.plane->normal.Dot(Vec3{ex, ey, ez}) < 0) result.plane->normal = -result.plane->normal;
    }
    return result;
}

// --- faces chosen by the user ----------------------------------------------------

void Viewport::SetSelectedFaces(const std::vector<SelectedFace>& faces) {
    Impl& m = *myImpl;
    if (faces == m.selectedFaces) return;
    m.selectedFaces = faces;
    m.ShowSelected();
}

std::vector<SelectedFace> Viewport::FacesInRect(Vec2 a, Vec2 b, bool crossing) {
    Impl& m = *myImpl;
    std::vector<SelectedFace> found;
    if (m.shown.empty() || m.original.active) return found;
    const auto px = [&](double v) { return static_cast<int>(std::lround(v * m.pixelScale)); };
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->AllowOverlapDetection(crossing);
    selector->Pick(px(std::min(a.x, b.x)), px(std::min(a.y, b.y)), px(std::max(a.x, b.x)), px(std::max(a.y, b.y)), m.view);
    selector->AllowOverlapDetection(false);
    for (int i = 1; i <= selector->NbPicked(); ++i) {
        const Handle(StdSelect_BRepOwner) brep = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(i));
        if (brep.IsNull() || brep->Shape().ShapeType() != TopAbs_FACE) continue;
        const ObjectId body = m.BodyOf(brep->Selectable());
        if (!body) continue;
        if (const auto ref = FaceReferenceOf(TopoDS::Face(brep->Shape()))) found.push_back({body, *ref});
    }
    return found;
}

// --- measuring ------------------------------------------------------------------

void Viewport::SetMeasuring(bool on) {
    Impl& m = *myImpl;
    if (m.measuring.on == on) return;
    m.measuring.on = on;
    if (!on) ClearMeasure();
    m.ActivateShown();
    m.hoverPixel.reset();
    m.dirty = true;
}

bool Viewport::MeasurePick(Vec2 pixel, int slot) {
    Impl& m = *myImpl;
    Impl::Measuring& ms = m.measuring;
    if (!ms.on) return false;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    if (selector->NbPicked() < 1) return false;
    const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(1));
    if (owner.IsNull()) return false;
    const auto s = static_cast<std::size_t>(std::clamp(slot, 0, 1));
    ClearMeasure(static_cast<int>(s));

    TopoDS_Shape entity = owner->Shape();
    // A mesh (STL) is measured point by point: the picked point on its triangles.
    if (entity.ShapeType() == TopAbs_FACE && kernel::occt::IsMesh(entity)) entity = BRepBuilderAPI_MakeVertex(selector->PickedPoint(1)).Vertex();
    const kernel::EntityInfo info = kernel::occt::Describe(entity, ToVec(selector->PickedPoint(1).XYZ()));
    ms.picked[s] = entity;
    (s == 0 ? ms.result.first : ms.result.second) = info;
    if (!ms.picked[0].IsNull() && !ms.picked[1].IsNull()) ms.result.between = kernel::occt::Measure(ms.picked[0], ms.picked[1]);

    Handle(AIS_Shape) mark = new AIS_Shape(entity);
    mark->SetColor(ToQuantity(m.colors.selection));
    mark->SetWidth(3.5);
    mark->SetTransparency(entity.ShapeType() == TopAbs_FACE ? 0.6 : 0.0);
    mark->Attributes()->SetFaceBoundaryDraw(false);
    mark->SetZLayer(Graphic3d_ZLayerId_Topmost);
    m.context->Display(mark, entity.ShapeType() == TopAbs_FACE ? AIS_Shaded : AIS_WireFrame, -1, false);
    ms.marks[s] = mark;
    m.dirty = true;
    return true;
}

void Viewport::ClearMeasure(int slot) {
    Impl& m = *myImpl;
    Impl::Measuring& ms = m.measuring;
    const auto s = static_cast<std::size_t>(std::clamp(slot, 0, 1));
    if (!ms.marks[s].IsNull()) m.context->Remove(ms.marks[s], false);
    ms.marks[s].Nullify();
    ms.picked[s].Nullify();
    (s == 0 ? ms.result.first : ms.result.second).reset();
    ms.result.between.reset();
    m.dirty = true;
}

void Viewport::ClearMeasure() {
    ClearMeasure(0);
    ClearMeasure(1);
}

const Viewport::Measured& Viewport::Measurement() const { return myImpl->measuring.result; }

// --- section --------------------------------------------------------------------

void Viewport::ShowInterferences(const kernel::Model* model) {
    Impl& m = *myImpl;
    const std::uint64_t revision = model ? model->Revision() + 1 : 0;   // 0: hidden
    if (revision == m.overlapRevision) return;
    m.overlapRevision = revision;
    for (const auto& s : m.overlapShapes) m.context->Remove(s, false);
    m.overlapShapes.clear();
    m.dirty = true;
    if (!model) return;
    model->Interferences();
    for (const TopoDS_Shape& overlap : model->GetImpl().overlaps) {
        Handle(AIS_Shape) ais = new AIS_Shape(overlap);
        ais->SetColor(ToQuantity(m.colors.interference));
        ais->SetTransparency(0.25);
        ais->SetZLayer(Graphic3d_ZLayerId_Topmost);   // seen through the bodies around it
        m.context->Display(ais, AIS_Shaded, -1, false);
        m.overlapShapes.push_back(ais);
    }
}

void Viewport::SetContext(const kernel::Model* model) {
    Impl& m = *myImpl;
    Impl::Context& c = m.surroundings;
    const std::uint64_t revision = model ? model->Revision() + 1 : 0;
    if (model == c.model && revision == c.revision) return;
    c.model = model;
    c.revision = revision;
    for (const auto& s : c.shapes) m.context->Remove(s, false);
    c.shapes.clear();
    c.ids.clear();
    c.bodies.clear();
    m.UpdateFloor();
    m.dirty = true;
    if (!model) return;
    // Faded and a little lighter than the part itself, outlined: enough to
    // see where things are without hiding the part being edited.
    const Color body = m.colors.body;
    const Color faded{body.r * 0.6f + 0.4f, body.g * 0.6f + 0.4f, body.b * 0.6f + 0.4f, 1.0f};
    for (const kernel::Body& b : model->GetImpl().bodies) {
        Handle(AIS_Shape) ais = new AIS_Shape(b.shape);
        ais->SetColor(ToQuantity(faded));
        ais->SetMaterial(Graphic3d_MaterialAspect(Graphic3d_NameOfMaterial_UserDefined));
        Handle(Prs3d_Drawer) drawer = ais->Attributes();
        SetMeshPrecision(drawer, m.quality);
        drawer->SetFaceBoundaryDraw(true);
        drawer->SetFaceBoundaryUpperContinuity(GeomAbs_C1);
        drawer->SetFaceBoundaryAspect(new Prs3d_LineAspect(ToQuantity(m.colors.edges), Aspect_TOL_SOLID, 0.8));
        ais->SetTransparency(0.7);
        // Behind every body: where the edited part touches a faded one, the
        // edited part's face is the one seen.
        drawer->ShadingAspect()->Aspect()->SetPolygonOffset(Impl::DepthBias(Impl::kDepthBiasClasses + 1));
        // Displayed with its edges selectable, then switched off unless an
        // edge of it is being picked: shown with no selection mode (-1), it
        // is never loaded into the selector, and a later Activate is ignored
        // (the faded parts' edges could not be clicked to project them).
        m.context->Display(ais, AIS_Shaded, AIS_Shape::SelectionMode(TopAbs_EDGE), false);
        if (c.facePicking) m.context->Activate(ais, AIS_Shape::SelectionMode(TopAbs_FACE));
        if (!c.picking) m.context->Deactivate(ais, AIS_Shape::SelectionMode(TopAbs_EDGE));
        c.shapes.push_back(ais);
        c.ids.push_back(b.id);
        c.bodies.push_back(b.shape);
    }
}

namespace {
/// The selection modes of the context's shapes as asked (edges, faces).
void ActivateContext(AIS_InteractiveContext& ctx, const Handle(AIS_Shape)& s, bool edges, bool faces) {
    ctx.Deactivate(s);
    if (edges) ctx.Activate(s, AIS_Shape::SelectionMode(TopAbs_EDGE));
    if (faces) ctx.Activate(s, AIS_Shape::SelectionMode(TopAbs_FACE));
}
} // namespace

void Viewport::SetContextPicking(bool on) {
    Impl& m = *myImpl;
    Impl::Context& c = m.surroundings;
    if (c.picking == on) return;
    c.picking = on;
    for (const auto& s : c.shapes) ActivateContext(*m.context, s, c.picking, c.facePicking);
    m.dirty = true;
}

void Viewport::SetContextFacePicking(bool on) {
    Impl& m = *myImpl;
    Impl::Context& c = m.surroundings;
    if (c.facePicking == on) return;
    c.facePicking = on;
    for (const auto& s : c.shapes) ActivateContext(*m.context, s, c.picking, c.facePicking);
    m.dirty = true;
}

std::optional<Viewport::ContextFace> Viewport::PickContextFace(Vec2 pixel) {
    Impl& m = *myImpl;
    const Impl::Context& c = m.surroundings;
    if (!c.facePicking || c.shapes.empty()) return std::nullopt;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    for (int i = 1; i <= selector->NbPicked(); ++i) {
        const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(i));
        if (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_FACE) continue;
        for (std::size_t b = 0; b < c.shapes.size(); ++b) {
            if (owner->Selectable() != c.shapes[b]) continue;
            const std::optional<Vec3> normal = kernel::occt::PlanarNormal(TopoDS::Face(owner->Shape()));
            if (!normal) return std::nullopt;   // the nearest face is curved
            return ContextFace{c.ids[b], doc::FaceReference{*normal, ToVec(selector->PickedPoint(i).XYZ())}};
        }
        return std::nullopt;   // the edited part's own face is nearer
    }
    return std::nullopt;
}

std::optional<Viewport::ContextEdge> Viewport::PickContextEdge(Vec2 pixel) {
    Impl& m = *myImpl;
    const Impl::Context& c = m.surroundings;
    if (!c.picking || c.shapes.empty()) return std::nullopt;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    for (int i = 1; i <= selector->NbPicked(); ++i) {
        const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(i));
        if (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_EDGE) continue;
        for (std::size_t b = 0; b < c.shapes.size(); ++b)
            if (owner->Selectable() == c.shapes[b])
                return ContextEdge{c.ids[b], kernel::occt::DescribeEdge(TopoDS::Edge(owner->Shape()), c.bodies[b])};
    }
    return std::nullopt;
}

std::vector<Viewport::ContextEdge> Viewport::PickContextFaceEdges(Vec2 pixel) {
    Impl& m = *myImpl;
    const Impl::Context& c = m.surroundings;
    std::vector<ContextEdge> out;
    if (!c.facePicking || c.shapes.empty()) return out;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    if (selector->NbPicked() < 1) return out;
    // Only when the nearest thing is a face of another part (an edge nearby,
    // or the edited part's own face in front, wins).
    const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(1));
    if (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_FACE) return out;
    for (std::size_t b = 0; b < c.shapes.size(); ++b) {
        if (owner->Selectable() != c.shapes[b]) continue;
        TopTools_IndexedMapOfShape edges;
        TopExp::MapShapes(owner->Shape(), TopAbs_EDGE, edges);
        for (int i = 1; i <= edges.Extent(); ++i)
            out.push_back(ContextEdge{c.ids[b], kernel::occt::DescribeEdge(TopoDS::Edge(edges(i)), c.bodies[b])});
    }
    return out;
}

void Viewport::ShowCopyPreview(const kernel::Model* model, ObjectId feature) {
    Impl& m = *myImpl;
    const std::uint64_t revision = model ? model->Revision() + 1 : 0;
    if (revision == m.copyRevision && feature == m.copyFeature) return;
    m.copyRevision = revision;
    m.copyFeature = feature;
    for (const auto& s : m.copyShapes) m.context->Remove(s, false);
    m.copyShapes.clear();
    m.dirty = true;
    if (!model) return;
    const auto& previews = model->GetImpl().copyPreviews;
    const auto it = previews.find(feature);
    if (it == previews.end()) return;
    const auto show = [&](const TopoDS_Shape& shape, const Color& color, double width) {
        Handle(AIS_Shape) ais = new AIS_Shape(shape);
        ais->SetColor(ToQuantity(color));
        ais->SetWidth(width);
        ais->SetZLayer(Graphic3d_ZLayerId_Topmost);   // seen through the body
        m.context->Display(ais, AIS_WireFrame, -1, false);
        m.copyShapes.push_back(ais);
    };
    // The copies themselves show as the operation's ghost (ShowToolPreview).
    for (const TopoDS_Shape& s : it->second.sources) show(s, m.colors.selection, 2.5);
}

void Viewport::ShowBodiesBefore(std::optional<std::size_t> featureIndex) {
    Impl& m = *myImpl;
    if (featureIndex == m.bodyView.before) return;
    m.bodyView.before = featureIndex;
    m.syncedRevision = static_cast<std::uint64_t>(-1);   // the next Sync shows the other bodies
}

void Viewport::ShowToolPreview(const kernel::Model* model, ObjectId feature) {
    Impl& m = *myImpl;
    const std::uint64_t revision = model ? model->Revision() + 1 : 0;
    if (revision == m.ghostRevision && feature == m.ghostFeature && m.ghostAdd == m.colors.previewAdd && m.ghostCut == m.colors.previewCut)
        return;
    m.ghostRevision = revision;
    m.ghostFeature = feature;
    m.ghostAdd = m.colors.previewAdd;
    m.ghostCut = m.colors.previewCut;
    for (const auto& s : m.ghostShapes) m.context->Remove(s, false);
    m.ghostShapes.clear();
    m.dirty = true;
    if (!model) return;

    // A cut ghost is cut short a little beyond the bodies (clip planes, not a
    // boolean): «Насквозь» makes tools far longer than the part.
    Handle(Graphic3d_SequenceOfHClipPlane) cutClip;
    if (const std::optional<kernel::Bounds> box = model->BoundingBox()) {
        const Vec3 lo = box->min, hi = box->max;
        const double pad = (hi - lo).Length() * 0.08 + 1.0;
        cutClip = new Graphic3d_SequenceOfHClipPlane();
        // OCCT keeps the side each plane's equation is positive on.
        const auto keep = [&](double a, double b, double c, double d) { cutClip->Append(new Graphic3d_ClipPlane(gp_Pln(a, b, c, d))); };
        keep(1, 0, 0, -(lo.x - pad));
        keep(-1, 0, 0, hi.x + pad);
        keep(0, 1, 0, -(lo.y - pad));
        keep(0, -1, 0, hi.y + pad);
        keep(0, 0, 1, -(lo.z - pad));
        keep(0, 0, -1, hi.z + pad);
    }
    const auto show = [&](const TopoDS_Shape& shape, bool cut) {
        if (shape.IsNull()) return;
        const Color& color = cut ? m.colors.previewCut : m.colors.previewAdd;
        // Seen: in front of the bodies, a little ahead of faces it shares
        // with them (a join's ghost lies on the new material). Hidden:
        // the same shape over everything, fainter. Never picked.
        for (const bool hidden : {false, true}) {
            Handle(AIS_Shape) ais = new AIS_Shape(shape);
            Handle(Prs3d_Drawer) drawer = ais->Attributes();
            SetMeshPrecision(drawer, m.quality);
            ais->SetColor(ToQuantity(color));
            ais->SetMaterial(Impl::MaterialOf(color, doc::Finish::Matte));
            ais->SetTransparency(hidden ? 0.85 : 0.55);
            drawer->SetFaceBoundaryDraw(!hidden);
            drawer->SetFaceBoundaryUpperContinuity(GeomAbs_C1);
            drawer->SetFaceBoundaryAspect(new Prs3d_LineAspect(ToQuantity(color), Aspect_TOL_SOLID, 1.2));
            if (cut && !cutClip.IsNull()) ais->SetClipPlanes(cutClip);
            if (hidden) ais->SetZLayer(Graphic3d_ZLayerId_Topmost);
            else ais->SetPolygonOffsets(Aspect_POM_Fill, -1.0f, -2.0f);
            m.context->Display(ais, AIS_Shaded, -1, false);
            m.ghostShapes.push_back(ais);
        }
    };
    const auto& impl = model->GetImpl();
    if (const auto it = impl.tools.find(feature); it != impl.tools.end()) {
        show(it->second.shape, it->second.op == doc::BooleanOp::Cut);
        show(it->second.cuts, true);
    }
    if (const auto it = impl.intersections.find(feature); it != impl.intersections.end()) show(it->second, false);
}

void Viewport::SetSection(const std::optional<Frame>& plane) {
    Impl& m = *myImpl;
    const bool same = plane.has_value() == m.sectionFrame.has_value() &&
                      (!plane || ((plane->origin - m.sectionFrame->origin).Length() < 1e-9 &&
                                  (plane->normal - m.sectionFrame->normal).Length() < 1e-9));
    if (same) return;
    m.sectionFrame = plane;
    if (!plane) {
        if (!m.section.IsNull()) m.view->RemoveClipPlane(m.section);
        m.section.Nullify();
        m.ClearCaps();
        m.UpdateFloor();
        m.dirty = true;
        return;
    }
    if (m.section.IsNull()) {
        m.section = new Graphic3d_ClipPlane();
        // Filled cut faces, so the cut reads as solid material: each body's cut
        // in that body's own colour (an assembly shows which part is which) under
        // the hatching of cut material, as in Inventor's section views.
        m.section->SetCapping(true);
        Graphic3d_MaterialAspect material(Graphic3d_NameOfMaterial_UserDefined);
        const Color body = m.colors.body;
        material.SetColor(Quantity_Color(body.r * 0.82, body.g * 0.82, body.b * 0.82, Quantity_TOC_sRGB));
        m.section->SetCappingMaterial(material);
        m.section->SetUseObjectMaterial(true);
        if (m.caps.hatch.IsNull()) m.caps.hatch = MakeHatchTexture();
        m.view->AddClipPlane(m.section);
        m.UpdateFloor();
    }
    // OCCT keeps the side the equation is positive on: flip the normal so
    // what lies ahead of `normal` is cut away.
    const Vec3 n = -plane->normal;
    m.section->SetEquation(gp_Pln(gp_Pnt(plane->origin.x, plane->origin.y, plane->origin.z), gp_Dir(n.x, n.y, n.z)));
    m.ClearCaps();
    m.dirty = true;
}

// --- planes -------------------------------------------------------------------

void Viewport::SetPlanes(const std::vector<PlaneQuad>& planes) {
    Impl& m = *myImpl;
    if (planes == m.planes) return;
    m.planes = planes;
    for (const auto& p : m.planeShapes) m.context->Remove(p, false);
    m.planeShapes.clear();
    for (const PlaneQuad& q : planes) {
        BRepBuilderAPI_MakePolygon polygon;
        for (const Vec3& c : q.corners) polygon.Add(gp_Pnt(c.x, c.y, c.z));
        polygon.Close();
        const BRepBuilderAPI_MakeFace face(polygon.Wire(), true);
        if (!face.IsDone()) continue;
        Handle(AIS_Shape) ais = new AIS_Shape(face.Face());
        ais->SetColor(ToQuantity(q.fill));
        ais->SetMaterial(Graphic3d_MaterialAspect(Graphic3d_NameOfMaterial_UserDefined));
        ais->SetTransparency(1.0 - q.fill.a);
        Handle(Prs3d_Drawer) drawer = ais->Attributes();
        drawer->SetFaceBoundaryDraw(q.edgeWidth > 0);   // 0: the outline is drawn by the UI instead
        if (q.edgeWidth > 0) drawer->SetFaceBoundaryAspect(new Prs3d_LineAspect(ToQuantity(q.edge), Aspect_TOL_SOLID, q.edgeWidth));
        m.context->Display(ais, AIS_Shaded, -1, false);
        m.planeShapes.push_back(ais);
    }
    m.dirty = true;
}

// --- picking on the original body -----------------------------------------

void Viewport::BeginPickingOriginal(const kernel::Model& model, std::size_t featureIndex, PickTarget target) {
    prof::Scope profile("pick-setup");
    Impl& m = *myImpl;
    Impl::OriginalPicking& o = m.original;
    o.requested = true;

    // The result stays on screen as a live preview, but only the body as it
    // was is pickable: its edges are drawn as lines over the preview, so an
    // edge already rounded off or a face already opened is still there to
    // click (again to drop it).
    if (!o.active || o.shownRevision != m.syncedRevision) {
        for (const auto& s : m.shown) m.context->Deactivate(s.shape);
        o.shownRevision = m.syncedRevision;
    }
    if (o.active && o.model == &model && o.revision == model.Revision() && o.featureIndex == featureIndex && o.target == target)
        return;

    for (const auto& t : o.targets) m.context->Remove(t, false);
    o.targets.clear();
    o.bodies.clear();
    const auto& after = model.GetImpl().bodiesAfter;
    if (featureIndex > 0 && featureIndex <= after.size())
        for (const kernel::Body& body : after[featureIndex - 1]) o.bodies.push_back(body.shape);
    const int mode = AIS_Shape::SelectionMode(target == PickTarget::Faces      ? TopAbs_FACE
                                              : target == PickTarget::Vertices ? TopAbs_VERTEX
                                                                               : TopAbs_EDGE);
    for (const TopoDS_Shape& body : o.bodies) {
        // Shaded (a wireframe presentation is never found by the selector),
        // but with fully transparent faces: only its edges show, over the
        // preview, in the edge colour.
        Handle(AIS_Shape) ais = new PickShape(body);
        m.ApplyStyle(ais, false);
        Handle(Prs3d_Drawer) drawer = ais->Attributes();
        drawer->SetFaceBoundaryDraw(true);
        drawer->SetFaceBoundaryAspect(new Prs3d_LineAspect(ToQuantity(m.colors.edges), Aspect_TOL_SOLID, 1.2));
        ais->SetTransparency(1.0);
        m.context->Display(ais, AIS_Shaded, mode, false);
        if (target == PickTarget::EdgesAndFaces || target == PickTarget::All) m.context->Activate(ais, AIS_Shape::SelectionMode(TopAbs_FACE));
        if (target == PickTarget::All || target == PickTarget::VerticesAndEdges)
            m.context->Activate(ais, AIS_Shape::SelectionMode(TopAbs_VERTEX));
        // A mesh (STL) has no vertices or edges to pick: any point on its
        // triangles is one (a work plane through three points of a scan).
        if (target != PickTarget::Faces && target != PickTarget::EdgesAndFaces && kernel::occt::IsMesh(body))
            m.context->Activate(ais, AIS_Shape::SelectionMode(TopAbs_FACE));
        o.targets.push_back(ais);
    }
    o.active = true;
    o.target = target;
    o.model = &model;
    o.revision = model.Revision();
    o.featureIndex = featureIndex;
    m.ShowMarked();   // re-resolve against the new bodies
}

void Viewport::ExpirePickingOriginal() {
    Impl::OriginalPicking& o = myImpl->original;
    if (o.active && !o.requested) EndPickingOriginal();
    o.requested = false;
}

void Viewport::EndPickingOriginal() {
    Impl& m = *myImpl;
    Impl::OriginalPicking& o = m.original;
    if (!o.active) return;
    for (const auto& t : o.targets) m.context->Remove(t, false);
    for (const auto& h : o.marked) m.context->Remove(h, false);
    o = {};
    m.ActivateShown();
    m.hoverPixel.reset();
    m.dirty = true;
}

std::optional<doc::EdgeReference> Viewport::PickEdge(Vec2 pixel) {
    Impl& m = *myImpl;
    if (!m.original.active) return std::nullopt;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    for (int i = 1; i <= selector->NbPicked(); ++i) {
        const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(i));
        // With faces pickable too, a face in front hides the edges behind it.
        if (!owner.IsNull() && owner->Shape().ShapeType() == TopAbs_FACE &&
            (m.original.target == PickTarget::EdgesAndFaces || m.original.target == PickTarget::All))
            return std::nullopt;
        if (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_EDGE) continue;
        for (std::size_t b = 0; b < m.original.targets.size(); ++b)
            if (owner->Selectable() == m.original.targets[b])
                return kernel::occt::DescribeEdge(TopoDS::Edge(owner->Shape()), m.original.bodies[b]);
    }
    return std::nullopt;
}

std::vector<doc::EdgeReference> Viewport::PickFaceEdges(Vec2 pixel) {
    Impl& m = *myImpl;
    std::vector<doc::EdgeReference> out;
    if (!m.original.active) return out;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    if (selector->NbPicked() < 1) return out;
    // Only when the nearest thing is a face (an edge nearby wins).
    const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(1));
    if (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_FACE) return out;
    for (std::size_t b = 0; b < m.original.targets.size(); ++b) {
        if (owner->Selectable() != m.original.targets[b]) continue;
        TopTools_IndexedMapOfShape edges;
        TopExp::MapShapes(owner->Shape(), TopAbs_EDGE, edges);
        for (int i = 1; i <= edges.Extent(); ++i)
            out.push_back(kernel::occt::DescribeEdge(TopoDS::Edge(edges(i)), m.original.bodies[b]));
    }
    return out;
}

std::optional<Viewport::CylinderPick> Viewport::PickCylinder(Vec2 pixel) {
    Impl& m = *myImpl;
    if (!m.original.active || (m.original.target != PickTarget::Faces && m.original.target != PickTarget::EdgesAndFaces &&
                                   m.original.target != PickTarget::All))
        return std::nullopt;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    for (int i = 1; i <= selector->NbPicked(); ++i) {
        const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(i));
        if (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_FACE) continue;
        const BRepAdaptor_Surface surface(TopoDS::Face(owner->Shape()));
        if (surface.GetType() != GeomAbs_Cylinder) return std::nullopt;   // the nearest face is not a cylinder
        const gp_Cylinder cyl = surface.Cylinder();
        const gp_Ax1 axis = cyl.Axis();
        const gp_Pnt hit = selector->PickedPoint(i);
        const Vec3 base = ToVec(axis.Location().XYZ()), dir = ToVec(axis.Direction().XYZ()), p = ToVec(hit.XYZ());
        Vec3 radial = (p - base) - dir * (p - base).Dot(dir);
        if (radial.Length() < 1e-9) return std::nullopt;
        return CylinderPick{base, dir, radial.Normalized(), cyl.Radius()};
    }
    return std::nullopt;
}

std::optional<Viewport::VertexPick> Viewport::PickVertex(Vec2 pixel) {
    Impl& m = *myImpl;
    if (!m.original.active || (m.original.target != PickTarget::Vertices && m.original.target != PickTarget::All &&
                                   m.original.target != PickTarget::VerticesAndEdges))
        return std::nullopt;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    for (int i = 1; i <= selector->NbPicked(); ++i) {
        const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(i));
        if (!owner.IsNull() && owner->Shape().ShapeType() == TopAbs_FACE && kernel::occt::IsMesh(owner->Shape()))
            return VertexPick{ToVec(selector->PickedPoint(i).XYZ()), std::nullopt};   // a point on a mesh
        // With edges and faces pickable too, the nearest thing has to be the vertex.
        if ((m.original.target == PickTarget::All || m.original.target == PickTarget::VerticesAndEdges) && (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_VERTEX)) return std::nullopt;
        if (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_VERTEX) continue;
        const TopoDS_Vertex& vertex = TopoDS::Vertex(owner->Shape());
        VertexPick pick{ToVec(BRep_Tool::Pnt(vertex).XYZ()), std::nullopt};
        for (auto body = m.original.bodies.rbegin(); body != m.original.bodies.rend() && !pick.edge; ++body)
            pick.edge = kernel::occt::DescribeVertexEdge(vertex, *body);
        return pick;
    }
    return std::nullopt;
}

bool Viewport::OriginalUnder(Vec2 pixel) {
    Impl& m = *myImpl;
    if (!m.original.active) return false;
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(static_cast<int>(std::lround(pixel.x * m.pixelScale)), static_cast<int>(std::lround(pixel.y * m.pixelScale)), m.view);
    // The faded parts around a part edited in place are not its own body.
    for (int i = 1; i <= selector->NbPicked(); ++i) {
        const Handle(SelectMgr_EntityOwner) owner = selector->Picked(i);
        if (owner.IsNull() || !m.IsContextShape(owner->Selectable())) return true;
    }
    return false;
}

std::optional<doc::FaceReference> Viewport::PickFace(Vec2 pixel, bool curvedToo) {
    Impl& m = *myImpl;
    if (!m.original.active) return std::nullopt;
    const auto px = static_cast<int>(std::lround(pixel.x * m.pixelScale));
    const auto py = static_cast<int>(std::lround(pixel.y * m.pixelScale));
    const Handle(StdSelect_ViewerSelector3d)& selector = m.context->MainSelector();
    selector->Pick(px, py, m.view);
    for (int i = 1; i <= selector->NbPicked(); ++i) {
        const Handle(StdSelect_BRepOwner) owner = Handle(StdSelect_BRepOwner)::DownCast(selector->Picked(i));
        if (owner.IsNull() || owner->Shape().ShapeType() != TopAbs_FACE) continue;
        if (m.IsContextShape(owner->Selectable())) continue;   // another part's face (PickContextFace)
        const TopoDS_Face& face = TopoDS::Face(owner->Shape());
        const Vec3 point = ToVec(selector->PickedPoint(i).XYZ());
        if (const std::optional<Vec3> normal = kernel::occt::PlanarNormal(face)) return doc::FaceReference{*normal, point};
        if (!curvedToo) return std::nullopt;   // the nearest face is curved
        const std::optional<Vec3> normal = kernel::occt::NormalAt(face, point);
        if (!normal) return std::nullopt;
        return doc::FaceReference{*normal, point, true};
    }
    return std::nullopt;
}

bool Viewport::SameOriginalFace(const doc::FaceReference& a, const doc::FaceReference& b) const {
    const Impl::OriginalPicking& o = myImpl->original;
    if (o.bodies.empty()) return false;
    const auto fa = kernel::occt::ResolveFace(o.bodies.back(), a);
    const auto fb = kernel::occt::ResolveFace(o.bodies.back(), b);
    return fa && fb && fa->IsSame(*fb);
}

void Viewport::SetMarkedEdges(const std::vector<doc::EdgeReference>& edges) {
    Impl& m = *myImpl;
    Impl::OriginalPicking& o = m.original;
    if (edges == o.markedEdges && (o.active ? o.revision : 0) == o.markedRevision) return;
    o.markedEdges = edges;
    m.ShowMarked();
}

void Viewport::SetMarkedFaces(const std::vector<doc::FaceReference>& faces) {
    Impl& m = *myImpl;
    Impl::OriginalPicking& o = m.original;
    if (faces == o.markedFaces && (o.active ? o.revision : 0) == o.markedRevision) return;
    o.markedFaces = faces;
    m.ShowMarked();
}

} // namespace bz::render
