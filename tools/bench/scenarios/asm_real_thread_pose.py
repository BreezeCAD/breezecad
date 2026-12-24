"""Check both instances of an actual M8x1.25 in world coordinates, including STEP reimport."""
import cmath
import math
import shutil
import struct
import time
from pathlib import Path
from tempfile import TemporaryDirectory
from xml.etree import ElementTree
from zipfile import ZipFile

from asm_export_threads import volume
from bench import BenchError, check

# Integrate the square of the radius over one pitch, with P/8 crest and P/6 root.
PITCH = 1.25
DEPTH = 17 * math.sqrt(3) * PITCH / 48
EXPECTED = math.pi * 10 * (16 - 4 * DEPTH * (7/8 + 1/6) + DEPTH**2 * (7/8 + 2/6) / 3)


def stl(path):
    data = path.read_bytes()
    count, = struct.unpack_from("<I", data, 80)
    check(count and len(data) == 84 + 50 * count, "invalid STL size")
    groups = [[], []]
    for v in struct.iter_unpack("<12x9f2x", data[84:]):
        tri = (v[:3], v[3:6], v[6:])
        check(all((p[0] > 10) == (v[0] > 10) for p in tri), "triangle bridges the two instances")
        groups[v[0] > 10].append(tri)
    return groups


def three_mf(path):
    with ZipFile(path) as archive:
        model = ElementTree.fromstring(archive.read("3D/3dmodel.model"))
    check(model.get("unit") == "millimeter", "unexpected length unit")
    objects = {}
    for obj in model.findall(".//{*}object"):
        pts = [tuple(float(p.get(k)) for k in "xyz") for p in obj.findall(".//{*}vertex")]
        objects[obj.get("id")] = [tuple(pts[int(t.get(k))] for k in ("v1", "v2", "v3"))
                                  for t in obj.findall(".//{*}triangle")]
    items = model.findall(".//{*}build/{*}item")
    check(len(items) == len(objects) == 2 and all("transform" not in i.attrib for i in items),
          "expected two placed meshes")
    return sorted([objects[i.get("objectid")] for i in items], key=lambda mesh: mesh[0][0][0])


def verify(label, meshes):
    for index, triangles in enumerate(meshes):
        check(triangles, f"{label}: missing instance {index}")
        # Invert the second pose: world (20+z,y,-x) for a +90 degree rotation about Y.
        pts = {(-z, y, x-20) if index else (x, y, z) for tri in triangles for x, y, z in tri}
        box = [fn(axis) for fn in (min, max) for axis in zip(*pts)]
        v = volume(triangles)
        # Root vertices follow the same phase on a right-hand helix, even after re-meshing.
        roots = [(z, math.tau*z/PITCH - math.atan2(y, x)) for x, y, z in pts
                 if 0.1 < z < 9.9 and abs(math.hypot(x, y) - (4-DEPTH)) < 0.03]
        coherence = abs(sum(cmath.exp(1j*a) for z, a in roots)) / max(1, len(roots))
        print(label, index, "volume", v, "local bounds", box, "roots", len(roots),
              "pitch coherence", coherence, flush=True)
        check(all(abs(a-b) < 0.06 for a, b in zip(box, [-4, -4, 0, 4, 4, 10])), "wrong pose")
        check(abs(v / EXPECTED - 1) < 0.02, f"{label}: wrong cut, expected {EXPECTED}")
        check(len(roots) > 20 and max(roots)[0] - min(roots)[0] > 8 and coherence > 0.7,
              f"{label}: M8x1.25 helix missing or wrong handedness")


def run(new):
    with TemporaryDirectory(prefix="m8-pose-") as work:
        part, step, mesh, model = (Path(work) / ("shaft." + ext) for ext in ("bzc", "step", "stl", "3mf"))
        b = new()
        b.run("app.new_part")
        sk = b.run("sketch.create", plane="XY")["id"]
        b.run("sketch.add", sketch=sk, items=[{"type": "circle", "center": [0, 0], "diameter": 8}])
        b.run("feature.extrude", sketch=sk, distance=10)
        t = b.run("feature.thread", axis_point=[0, 0, 0], diameter=8, pitch="1.25", cosmetic=False)["thread"]
        b.settle()
        v = b.run("part.properties")["volume_mm3"]
        print("part", t, "volume", v, "expected", EXPECTED, flush=True)
        check(t["external"] and t["nominal_mm"] == 8 and t["pitch_mm"] == PITCH, "wrong thread")
        check(abs(v / EXPECTED - 1) < 0.005, "not a real thread in the part")
        b.run("doc.save", path=str(part))
        saved = part.read_bytes()
        b.run("doc.close", discard_changes=True)
        b.run("assembly.new")
        b.run("assembly.place", file=str(part), at=[0, 0, 0])
        b.run("assembly.place", file=str(part), at=[20, 0, 0], rotate={"axis": [0, 1, 0], "angle": 90})
        b.settle()
        before = b.run("assembly.components")["components"]
        print("before export", before, flush=True)
        failures = []
        for path in (step, mesh, model):
            b.run("doc.export", path=str(path))
            shutil.copyfile(path, b.work / path.name)
            after = b.run("assembly.components")["components"]
            print("after", path.suffix, after, flush=True)
            if before != after:
                failures.append(f"changed assembly.components after {path.suffix}")
        if saved != part.read_bytes():
            failures.append("changed the source")

        # Retain every failure, but inspect independent output files even if
        # the component snapshot or a different format failed its checks.
        def inspect(label, reader, path):
            try:
                verify(label, reader(path))
            except BenchError as exc:
                print(label, exc, flush=True)
                failures.append(f"{label}: {exc}")

        inspect("STL", stl, mesh)
        inspect("3MF", three_mf, model)
        check(b"B_SPLINE_SURFACE" in step.read_bytes(), "no swept surface in STEP")
        b.run("doc.close", discard_changes=True)
        b = new(file=str(step))
        deadline = time.monotonic() + 60
        while "error" in (props := b.try_run("part.properties")) and time.monotonic() < deadline:
            time.sleep(0.25)
        print("STEP reimport", props, flush=True)
        check(props.get("bodies") == 2 and abs(props["volume_mm3"] / (2 * EXPECTED) - 1) < 0.005,
              "wrong STEP bodies or total volume")
        back = Path(work) / "step-roundtrip.stl"
        b.run("doc.export", path=str(back))
        shutil.copyfile(back, b.work / back.name)
        inspect("STEP reimport", stl, back)
        b.run("doc.close", discard_changes=True)
        check(not failures, " | ".join(failures))
