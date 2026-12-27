# BC-K3 — first guided-loft kernel slice

Base `next` d0220b54c4e84ba9059c951231adf3a3fbf84e54. Separate local
branch, no format change in the kernel-only checkpoint, no publication.

## Why a separate algorithm

The existing `BRepOffsetAPI_ThruSections(AddWire)` is intentionally unchanged.
It matches section profiles but has no arbitrary guide curve input. A foreign
sweep/auxiliary spine is not equivalent to multiple bounded profile guides.
OCCT `GeomFill_BSplineCurves` accepts four actual contiguous boundary curves.
Native spike on OCCT8.0.1: `GeomFill_StretchStyle` accepted all four boundaries,
while `GeomFill_CoonsStyle` returned "invalid filling style". The admitted
algorithm uses tested StretchStyle patches, never silently falls back to
ordinary section-only loft when a selected guide cannot be honored.

## Exact scope and mathematical construction

- 2–8 ordered parallel convex polygon sections with identical count of 3–16
  straight edges. Minimum edge length 0.001 mm; reject degenerate,
  concave/self-crossing, nonparallel and out-of-order sections. Section
  geometry (not world XY) determines plane normal and axial order.
- One or more separate open guide wires, one bounded curve per wire, at most
  one guide per corresponding vertex; maximum BSpline degree 8 and 64 poles.
  The actual first/last endpoints meet vertices of first/last section and
  the actual curve meets one vertex of every intermediate section within
  1e-7 mm. Strict monotone axial pole heights and finite positive weights
  conservatively exclude return crossings, horizontal control tangencies
  and ambiguous nonmonotone curves; reverse guide orientation is normalized.
  The first guide anchors the correspondence, all other guides must agree.
  Different vertex positions, guide contact on an edge away from a vertex,
  holes/curved section edges, more general arbitrary lofts remain unsupported.
- For every consecutive section pair, exact trimmed guide BSplines form the
  longitudinal boundary at selected vertices; other boundaries are straight
  lines between corresponding section vertices. Each lateral patch has four
  actual boundaries (both section edges plus two longitudinal rails).
  `GeomFill_BSplineCurves(..., GeomFill_StretchStyle)` creates the surface.
  These piecewise patches preserve section seams with C0, not claimed G1/G2
  across intermediate sections. Not arbitrary NURBS/Gordon loft.
- Sew actual patches plus endpoint planar faces with 1e-6 mm tolerance;
  require single closed shell, zero free/multiple edges, oriented positive
  volume solid, BRepCheck_Analyzer valid and BRepAlgoAPI_Check valid (including
  self-interference). Independently sample original rail at 9 points per
  section interval and section vertices/midpoints against **BRep edges**,
  not volume or tessellation (<=1e-5 mm). Fail explicitly on any check.

## Native test-first results

Synthetic equal 4×4 squares, z=0 and 10 mm: plain loft volume160 mm³;
curve on one corner has displacement δ(t)=9t(1−t), independent integral
A=16+2δ → 190 mm³; two curved rails on right side give A=16+4δ → 220 mm³.
The direct spike measured maximum rail-to-result-edge deviation 1.99e-15 mm
and correct solids (BRep validity and SI, free/multiple edges 0). Production
kernel tests check those volumes, BRep validity/SI and <=1e-5 mm edge distance.
Middle z5 section at exact guide excursion2.25 mm passes, volume190; missed
or unordered middle section refuses. Reverse guide orientation accepted.
Incompatible correspondence/duplicate/off-vertex/nonmonotone/crossing
rail/over-complex guide/nonplanar section refuse. TDD stub RED 3 cases,
1 pass/2 fail; production native focused 3/3,33/33 assertions.

Test cases are shared in `tests/kernel/GuidedLoftCases.h`, included by
normal `LoftTests.cpp`; lightweight independent native harness includes
that same header and actual `Loft.cpp`. Repro (SDK as documented):

```sh
printf '#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN\n#include "GuidedLoftCases.h"\n' >/tmp/k3-test.cpp
g++ -std=c++20 -O1 -I src -I tests/kernel -I third_party/doctest \
 -I "$BZ_SDK/occt/include/opencascade" /tmp/k3-test.cpp src/kernel/occt/Loft.cpp \
 -L "$BZ_SDK/occt/lib" -lTKOffset -lTKShHealing -lTKBO -lTKBool -lTKGeomAlgo \
 -lTKTopAlgo -lTKBRep -lTKGeomBase -lTKG3d -lTKG2d -lTKMath -lTKernel -o /tmp/k3-test
/tmp/k3-test --success=true
```

SDK is official current OCCT8.0.1 linux Release archive SHA
cbea0636a3ce16186f9de6967ef7412f83402103ecf083baf4b1c4066fbd7a22,
main recipe06aff05 rather than exact next's additional STEP parse-error
cleanup. Local functional geometry/ABI verification only; not release
or malformed STEP sanitizer verdict. See shared SDK manifest.

Kernel checkpoint only, no document dependencies/serialization/editor or
live UI acceptance yet. Those will be subsequent tested steps.

## Document, native editor and scripting (stage 2)

`LoftFeature.guides` is an optional ordered list of guide sketch object IDs.
It is included in feature dependencies, so a change to an earlier guide
rebuilds the loft. A BZC without guides serializes exactly as before; BZC
container/format version is unchanged. Current readers preserve guide IDs
when reopening. The persisted type is now `guided_loft` whenever guides are present, so
older executables preserve an unsupported operation rather than silently
rebuilding an ordinary section-only loft. The normal `loft` type remains
unchanged, and the current reader migrates an experimental earlier
loft+guides record when saved. An empty guided_loft record is invalid.
The normal section-only implementation remains untouched.

Model dispatch builds the actual guide paths through the existing sketch
geometry builder, rejects missing/suppressed/erroneous/future/duplicated
guides, guide/section overlap, ruled guided mode, and sections with internal
contours. Invalid guided input is an operation error, not a plain loft.
Guide wires are kernel-valid before curve extraction.

The native loft editor uses the existing section checklist plus an optional
guide checklist, separate widget ID scope, and passive viewport sketch
overlays. A sketch cannot normally be picked simultaneously as both section
and guide. Guided mode requires smooth transition and displays scope help.
The existing scripting command `feature.loft` accepts optional `guides`
array of sketch IDs, e.g. `{"sections":[16,24],"guides":[32]}`. Both paths
create the same LoftFeature. Native GUI interaction and full executable
link have **not** yet been accepted; the affected four application
translation units compile natively. No mobile acceptance or CI claimed.

### Stage 2 native evidence

Actual document tests RED: 0/2, 12/29 assertions, 17 failed (stub field only,
dependencies/geometry/save missing). GREEN: 9/9, 76/76 assertions including
three pre-existing regular loft tests. The document's plain 4×4×10 mm
loft measures 160 mm³; adding one rail gives 190; editing two control
poles through the normal undo-command API gives 200; undo 190, redo 200.
Real SaveBzc to a temporary file, LoadBzc and fresh Model rebuild preserves
the exact guide ID and 200 mm³. Adding a second rail produces 230 mm³.
Missing, repeated-role, suppressed and ruled guide configurations fail
closed, malformed JSON guide list rejected. Old no-guide JSON round-trips
without the optional key. Physical curve reversal after rotation around
(1,2,3) by 0.91 rad and translation (10,-20,30) also passes BRep/volume
190 mm³ and sampled edge-distance test.

Native verification reused the immutable *base* core library set to avoid
duplicating concurrent builds. All 11 archive digests were verified before
each test; the four changed/dependent core TUs (LoftFeature.cpp,
FeatureRegistry.cpp, Model.cpp, Loft.cpp) were independently compiled using
original CMake commands for this checkout, then replaced in local archive
copies, and tests linked against them plus unchanged verified baseline
archives. Focused executable contained actual LoftTests.cpp and doctest.
This is native functional delta-link evidence, not a full-suite result.
All four affected application TUs (LoftEditor, FeatureOperationEditor,
FeatureCommands, TreePanel) compiled with native release flags, using the
app build's actual compilation database mapped to this checkout.
English catalog check: 2958/3110 translated, 0 structural problems with
allow-missing for baseline unfinished entries.

The numerical rail check is sampled boundary distance, not a claim of
continuous Hausdorff bound. The complete feature remains limited to
convex equal-count polygonal sections and vertex contacts, with C0
between intervals. Curved profiles, arbitrary contact on a section edge,
general Gordon surface and tangent continuity are outside this checkpoint.

## Review fixes: fail-closed input and downgrade protection

Actual regression RED for three review cases: 0/3, 12/21 assertions
(9 failing). Guided-only section checking now rejects suppressed, future
or non-OK sections even when the kernel profile cache retains an earlier
valid profile. Suppression after valid build refuses; unsuppress rebuilds
190 mm³; moving the section after loft refuses. Normal loft rule unchanged.
A guide sketch must contain exactly one nonconstruction line, arc or spline,
and no nonconstruction circle, ellipse or text. This prevents the general
BuildPath helper's intentional skipping of degenerate curves/text from
silently changing the selected guide. Actual valid→degenerate second line
and valid→empty active text are refused. Auxiliary construction geometry
does not participate. Distinct type serialization is registered without
changing the container or BzcFile loader. A guided type with missing guide
list becomes the existing UnknownFeature error and is retained.

Native focused GREEN 12/12, 97/97. Actual old-reader downgrade test
compiled against unchanged, digest-verified base libraries: current writer
made 190 mm³ BZC; old reader loaded as UnknownFeature, one explicit warning,
retained guide ID [38], zero bodies; old reader saved the archive; current
reader reopened that saved archive and recovered 190 mm³ and ID 38.
This demonstrates actual old document/kernel behavior, not a simulation of
the JSON reader or a guarantee of how every historical release behaves.

## Stage 3 — exact contacts on straight section edges

An additional verified class permits the guide to contact *the interior of
a straight edge* instead of an existing polygon vertex. Existing polygon
validation precedes splitting: original sections must still be strictly
convex, ordered, parallel and equal in original vertex count. Strictly
monotone guide BSpline axial control coordinates establish a single axial
crossing. At each section plane a bounded 80-iteration bisection locates
that crossing; the contact must match an existing vertex or exactly one
original straight segment within 1e-7 mm. The split point lies on that
actual segment, not a resampled or faceted approximation of the section.
Split points are ordered by edge parameter; minimum subedge length
0.001 mm, no duplicate/ambiguous contacts, maximum 16 expanded vertices,
equal expanded counts and consistent relative guide order across sections.
The original sections, actual trimmed rails and independently checked
resulting BRep boundary remain the same geometrical objects. Incompatible
vertex/interior transitions, crossing guide order, off-edge and very close
contacts are refused; no silent fallback. Curved/circular sections remain
unsupported, so no artificial faceted circular loft is offered.

Actual native RED 0/1 on added midpoint-guide test before code. The final
focused native result is 14/14, 130/130. Single central edge contact on
4×4×10 mm squares gives 190 mm³ independent A=16+2δ. Two edge contacts at
y±1 mm give 205 mm³ (central 2-mm strip and triangular sides: A=16+3δ)
in both guide-list orders. A third, intermediate section follows the real
guide contact; BRep valid and sampled original rail-to-result-edge error
<=1e-5 mm. Off-edge 0.001 mm, too-near corner, swapped/crossing contact order
and mismatched vertex-to-edge contact are rejected. A document work plane
edit from y=-2 to y=0 allows the exact middle-edge contact; actual SaveBzc
and LoadBzc with fresh rebuild preserve volume190. All safety and legacy
tests remain green. The stage modifies only Loft.cpp geometry, focused
tests, editor/script help and localization; no schema/format changes.

## Stage 4 — exact full circular sections

A separate native spike established that a true circle divided into exact
rational BSpline arcs works with the same four-boundary StretchStyle
surfaces (no polygon approximation). For a straight cylinder r=2,h=10:
125.663706142423 mm³ versus analytic125.663706143592 (absolute difference
1.17e-9 mm³). One curved radial rail (Bezier radial poles at r=2.75)
on the same sections yields136.578759424847 mm³; four equally spaced curved
rails yield170.607704619901. Original circular section edge samples
<=5.36e-15 mm, guide edge samples<=8.96e-16 mm, closed/valid/SI-valid.
These are boundary-constrained C0 patches, not a promise of a circle at
every intermediate height: the analytic all-circular radial-bulge integral
178.089033550371 is *not* this four-patch result. CoonsStyle again refused.

The admitted circular mode requires 2–8 entire analytic circular wires,
each a single complete circular edge, ordered, parallel and coaxial
(center-line distance <=1e-7 mm; normal tilt bounded by radius-scaled
1e-7 mm). Each guide must stay in one radial half-plane (all rational
BSpline poles tested for angular coplanarity and positive radial
coordinate) and precisely meet every original given circle at a constant
azimuth within1e-7 mm. Guide endpoints must meet first/last circles;
intermediate crossings use the monotone axial bisection. Sort guides by
azimuth, then divide gaps into rational circle arcs of at most90°.
Minimum between guide contacts0.001 mm; maximum16 total arc intervals.
The algorithm constructs exact analytic circle arcs converted to rational
BSplines, not tessellated chords. Each original section circle is checked
at64 independent analytic angles against the resulting BRep edges, plus
shared sampled checks over the actual guide, solid orientation, validity
and self-interference. Mixed circle/polygon, partial circles, arbitrary
ellipses/spline sections, tilted/noncoaxial sections and twisting guides
are refused. No changes to feature type, file format or ordinary loft.

Test-first RED 0/1 before circle dispatch. Native focused GREEN 16/16,
367/367, including previous safety, edge contact and ordinary cases. The
cylinder and r2→r3,h10 conical frustum satisfy independent analytic
volume (40π and190π/3 respectively) and analytic cross-section/surface
distance <=1e-5 mm: 96 forward samples (three heights,32 angles), at least
36 reverse lateral-surface parametric samples. Actual curved rail changes
volume versus no bend while preserving original circle and guide
boundaries. Multiple radial rails and swapped list order produce same
volume, and an exact intermediate circle is honored. Offset/tilted,
off-contact, duplicated/twisted guides and mixed profiles refuse.
Document-level real circle sketches plus radial guide rebuild, save and
reopen with preserved circle entity and unchanged volume. This is native
functional delta-link verification, not general freeform/continuous
Hausdorff/G1 validation or live GUI acceptance.
