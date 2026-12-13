"""Compare a cosmetic M8 in a part, at identity, and twice at distinct poses."""
import math
import struct
from pathlib import Path
from tempfile import TemporaryDirectory
from xml.etree import ElementTree
from zipfile import ZipFile

from _asm import check


def volume(triangles):
    # Signed tetrahedra in world coordinates, independent of the CAD mass code.
    total = 0
    for (a, b, c), (d, e, f), (g, h, i) in triangles:
        total += a * (e*i - f*h) + b * (f*g - d*i) + c * (d*h - e*g)
    return abs(total / 6)


def export(b, folder, name):
    base = folder / name
    for ext in ("step", "stl", "3mf"):
        b.run("doc.export", path=str(base.with_suffix("." + ext)))
    step = base.with_suffix(".step").read_bytes()
    check(b"B_SPLINE_SURFACE" in step, f"{name}: STEP has no swept groove surface")
    data = base.with_suffix(".stl").read_bytes()
    count, = struct.unpack_from("<I", data, 80)
    check(count and len(data) == 84 + count * 50, "invalid STL triangle count")
    triangles = [tuple(pts[k:k + 3] for k in (0, 3, 6))
                 for pts in struct.iter_unpack("<12x9f2x", data[84:])]
    with ZipFile(base.with_suffix(".3mf")) as archive:
        model = ElementTree.fromstring(archive.read("3D/3dmodel.model"))
    objects = []
    for obj in model.findall(".//{*}object"):
        points = [tuple(float(p.get(k)) for k in "xyz") for p in obj.findall(".//{*}vertex")]
        facets = [tuple(points[int(t.get(k))] for k in ("v1", "v2", "v3"))
                  for t in obj.findall(".//{*}triangle")]
        objects.append((volume(facets), min(x for x, y, z in points), max(x for x, y, z in points)))
    check(abs(volume(triangles) - sum(v for v, lo, hi in objects)) < 0.01, f"{name}: STL/3MF mismatch")
    return objects


def run(new):
    with TemporaryDirectory(prefix="asm-thread-") as root:
        folder = Path(root)
        path = folder / "M8.bzc"
        b = new()
        b.run("app.new_part")
        sk = b.run("sketch.create", plane="XY")["id"]
        b.run("sketch.add", sketch=sk, items=[{"type": "circle", "center": [0, 0], "diameter": 8}])
        b.run("feature.extrude", sketch=sk, distance=10)
        b.run("feature.thread", axis_point=[0, 0, 0], diameter=8, pitch="1.25", cosmetic=True)
        b.settle()
        b.run("doc.save", path=str(path))
        saved = path.read_bytes()
        part, = export(b, folder, "part")
        check(400 < part[0] < 480, f"missing or excessive thread cut: {part}")
        check(abs(b.run("part.properties")["volume_mm3"] - 160 * math.pi) < 1e-6,
              "export changed the displayed part")
        b.run("doc.close", discard_changes=True)
        b.run("assembly.new")
        b.run("assembly.place", file=str(path), at=[0, 0, 0])
        b.settle()
        instance, = export(b, folder, "single")
        check(abs(instance[0] - part[0]) < 0.01, "assembly lost the thread")
        b.run("assembly.place", file=str(path), at=[20, 0, 0], rotate={"axis": [0, 1, 0], "angle": 90})
        b.settle()
        before = b.run("assembly.components")["components"]
        pair = export(b, folder, "pair")
        check(len(pair) == 2 and all(abs(v - part[0]) < 0.01 for v, lo, hi in pair), "bad repeated cut")
        check(any(abs(lo - 20) < 0.01 and abs(hi - 30) < 0.01 for v, lo, hi in pair),
              f"wrong rotation or translation: {pair}")
        check(before == b.run("assembly.components")["components"], "export changed the assembly")
        check(saved == path.read_bytes(), "export rewrote the source part")
        b.run("doc.close", discard_changes=True)
