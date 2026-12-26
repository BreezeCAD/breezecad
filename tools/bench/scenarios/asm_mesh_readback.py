"""Mesh export must preserve the displayed assembly and the geometry of its instances."""
import cmath
import math
import struct
import time
from pathlib import Path
from tempfile import TemporaryDirectory
from xml.etree import ElementTree
from zipfile import ZipFile

from bench import check


def imported(new, file):
    b = new(file=str(file))
    deadline = time.monotonic() + 60
    while "error" in (props := b.try_run("part.properties")) and time.monotonic() < deadline:
        time.sleep(0.25)
    check("error" not in props, f"failed to import {file.name}: {props}")
    return b, props


def meshes(path, count_parts):
    if path.suffix == ".stl":
        data = path.read_bytes()
        count, = struct.unpack_from("<I", data, 80)
        check(count and len(data) == 84 + 50 * count, "invalid STL size")
        groups = [[] for _ in range(count_parts)]
        for p in struct.iter_unpack("<12x9f2x", data[84:]):
            groups[0 if p[0] < 10 else 1 if p[0] < 35 else 2].append((p[:3], p[3:6], p[6:]))
        return groups

    with ZipFile(path) as archive:
        model = ElementTree.fromstring(archive.read("3D/3dmodel.model"))
    check(model.get('unit') == 'millimeter', 'unexpected length unit')
    result = {}
    for obj in model.findall(".//{*}object"):
        pts = [tuple(float(v.get(k)) for k in "xyz") for v in obj.findall(".//{*}vertex")]
        result[obj.get("id")] = [tuple(pts[int(t.get(k))] for k in ("v1", "v2", "v3"))
                                 for t in obj.findall(".//{*}triangle")]
    items = model.findall(".//{*}build/{*}item")
    check(len(items) == len(result) == 3 and all("transform" not in t.attrib for t in items), "expected three placed meshes")
    return sorted([result[t.get("objectid")] for t in items], key=lambda tris: tris[0][0][0])


def verify(path, count_parts, volume):
    ext = path.name
    for i, triangles in enumerate(meshes(path, count_parts)):
        check(triangles, f"{ext} lost component {i}")
        # Invert the placement and integrate z over projected triangle area.
        points = {(-z, y, x - 20) if i == 1 else (x - 20*i, y, z) for t in triangles for x, y, z in t}
        box = [fn(axis) for fn in (min, max) for axis in zip(*points)]
        v = sum(((a-x)*(e-y) - (b-y)*(d-x))*(z+c+f)/6
                for (x, y, z), (a, b, c), (d, e, f) in triangles)
        print(ext, i, "local bounds", box, "volume", v, "source", volume, flush=True)
        check(all(abs(a-b) < 0.06 for a, b in zip(box, [-4, -4, 0, 4, 4, 10])), "wrong pose")
        check(abs(v/volume - 1) < 0.02, "wrong volume or orientation")
        roots = [(z, math.tau*z/1.25 - math.atan2(y, x)) for x, y, z in points
                 if 0.1 < z < 9.9 and abs(math.hypot(x, y) - (4 - 0.6134*1.25)) < 0.03]
        phase = abs(sum(cmath.exp(1j*a) for z, a in roots)) / max(1, len(roots))
        print("root samples", len(roots), "pitch coherence", phase, flush=True)
        check(len(roots) > 20 and max(roots)[0] - min(roots)[0] > 8 and phase > 0.7,
              "wrong pitch or handedness")


def run(new):
    with TemporaryDirectory(prefix="mesh-readback-") as folder:
        root = Path(folder)
        shaft, mesh = root / "shaft.bzc", root / "mesh.bzc"
        b = new()
        b.run("app.new_part")
        sk = b.run("sketch.create", plane="XY")["id"]
        b.run("sketch.add", sketch=sk, items=[{"type": "circle", "center": [0, 0], "diameter": 8}])
        b.run("feature.extrude", sketch=sk, distance=10)
        thread = b.run("feature.thread", axis_point=[0, 0, 0], diameter=8, pitch="1.25", cosmetic=False)["thread"]
        check(thread["external"] and thread["nominal_mm"] == 8 and thread["pitch_mm"] == 1.25, "wrong thread")
        b.settle()
        volume = b.run("part.properties")["volume_mm3"]
        check(0 < volume < 150 * math.pi, "no thread cut")
        b.run("doc.save", path=str(shaft))
        b.run("doc.export", path=str(root / "input.stl"))
        b.run("doc.close")
        b, _ = imported(new, root / "input.stl")
        b.run("doc.save", path=str(mesh))
        b.run("doc.close")
        original = shaft.read_bytes(), mesh.read_bytes()

        b.run("assembly.new")
        b.run("assembly.place", file=str(shaft), at=[0, 0, 0])
        b.run("assembly.place", file=str(shaft), at=[20, 0, 0], rotate={"axis": [0, 1, 0], "angle": 90})
        b.settle()
        before = b.run("assembly.components")["components"]
        b.run("doc.export", path=str(root / "pair.step"))
        check(before == b.run("assembly.components")["components"], "STEP changed the assembly")
        b.run("assembly.place", file=str(mesh), at=[40, 0, 0])
        b.settle()
        before = b.run("assembly.components")["components"]
        for ext in ("stl", "3mf"):
            path = root / ("group." + ext)
            b.run("doc.export", path=str(path))
            after = b.run("assembly.components")["components"]
            print(ext, "before/after Xmax", before[1]["box"]["max"][0], after[1]["box"]["max"][0], flush=True)
            check(after == before, f"{ext} changed the assembly: {before} -> {after}")
            verify(path, 3, volume)
        check(original == (shaft.read_bytes(), mesh.read_bytes()), "changed source files")
        b.run("doc.close", discard_changes=True)
        b, props = imported(new, root / "pair.step")
        print("STEP reimport", props, flush=True)
        check(props["bodies"] == 2 and abs(props["volume_mm3"]/(2*volume)-1) < 0.005, "wrong STEP bodies")
        back = root / "step-roundtrip.stl"
        b.run("doc.export", path=str(back))
        verify(back, 2, volume)
        b.run("doc.close", discard_changes=True)
