"""#25: saved M8 x 1.25 / ISO 4032 pair, real cuts, screw motion and exports."""
import math
import struct
from pathlib import Path
from tempfile import TemporaryDirectory
from xml.etree import ElementTree
from zipfile import ZipFile

from _asm import check, comp, comps, fid, new_assembly
from asm_mesh_readback import imported

P = 1.25
Z = [0, 0, 1]
FEED = P / 4
R = 13 / math.sqrt(3)
BOX = [-6.5, -R, 0, 6.5, R, 6.8 + FEED]
# Integrate pi*r^2 over a pitch, subtract the bore from a 13 AF hexagon.
# Shaft crest P/8, root P/6. Bore root P/8 at R4.0008, clipped by the
# catalogue's 6.65 mm hole. These values are independent of the live model.
SHAFT, NUT = 204.860899, 713.839175


def verify(volume, box, expected, bounds, tol):
    print("volume", volume, "bounds", box, flush=True)
    check(abs(volume / expected - 1) < tol, f"wrong volume: {volume}, expected {expected}")
    check(math.dist(box, bounds) < 0.06, f"wrong bounds: {box}, expected {bounds}")


def mesh(tris, expected, bounds):
    points = {p for t in tris for p in t}
    box = [fn(axis) for fn in (min, max) for axis in zip(*points)]
    v = sum(((a-x)*(e-y) - (b-y)*(d-x))*(z+c+f)/6
            for (x, y, z), (a, b, c), (d, e, f) in tris)
    verify(v, box, expected, bounds, 0.02)


def read_mesh(path, expected=SHAFT + NUT, bounds=BOX, parts=None):
    if path.suffix == ".stl":
        data = path.read_bytes()
        count, = struct.unpack_from("<I", data, 80)
        check(count and len(data) == 84 + 50 * count, "invalid binary STL")
        tris = [(t[:3], t[3:6], t[6:]) for t in struct.iter_unpack("<12x9f2x", data[84:])]
        mesh(tris, expected, bounds)
        return

    with ZipFile(path) as archive:
        model = ElementTree.fromstring(archive.read("3D/3dmodel.model"))
    check(model.get("unit") == "millimeter", "wrong 3MF units")
    objects = {obj.get("id"): obj for obj in model.findall(".//{*}object")}
    items = model.findall(".//{*}build/{*}item")
    check(len(items) == len(objects) == 2 and {i.get("objectid") for i in items} == set(objects),
          "expected two 3MF instances")
    groups = []
    for item in items:
        check("transform" not in item.attrib, "expected world coordinates")
        obj = objects[item.get("objectid")]
        pts = [tuple(float(v.get(k)) for k in "xyz") for v in obj.findall(".//{*}vertex")]
        tris = [tuple(pts[int(t.get(k))] for k in ("v1", "v2", "v3")) for t in obj.findall(".//{*}triangle")]
        groups.append(tris)
    groups.sort(key=lambda ts: max(p[2] for tri in ts for p in tri))
    if parts is None:
        parts = [(SHAFT, [-4, -4, 0, 4, 4, 5]), (NUT, [-6.5, -R, FEED, 6.5, R, 6.8 + FEED])]
    for group, (volume, box) in zip(groups, parts, strict=True):
        mesh(group, volume, box)


def run(new, migrate=None):
    with TemporaryDirectory(prefix="asm-iso4032-") as folder:
        root = Path(folder)
        shaft, nut, pair = (root / f"{name}.bzc" for name in ("shaft", "nut", "pair"))
        b = new()
        b.run("app.new_part")
        sk = b.run("sketch.create", plane="XY")["id"]
        b.run("sketch.add", sketch=sk, items=[{"type": "circle", "center": [0, 0], "diameter": 8}])
        b.run("feature.extrude", sketch=sk, distance=5)
        b.run("feature.thread", axis_point=[0, 0, 0], diameter=8, size=8, pitch="1.25", cosmetic=False)
        volume_errors = []
        for path, expected in ((shaft, SHAFT), (nut, NUT)):
            if path == nut:
                b.run("library.make_part", standard="iso4032", size="M8", real_thread=True)
            b.settle()
            v = b.run("part.properties")["volume_mm3"]
            print("part report", path.name, v, "analytic", expected, flush=True)
            # Keep the existing cutoff, but collect the pose and export
            # evidence even when the app's volume report disagrees.
            if abs(v - expected) >= 0.05:
                volume_errors.append(f"{path.name}: wrong thread cut {v}, expected {expected}")
            b.run("doc.save", path=str(path))
            b.run("doc.close", discard_changes=True)

        new_assembly(b)
        sid = b.run("assembly.place", file=str(shaft), at=[0, 0, 0])["id"]
        nid = b.run("assembly.place", file=str(nut), at=[0, 0, 0])["id"]
        b.settle()
        check(b.state()["header_objects"] == 2, "header count omitted assembly components")
        check(not b.run("assembly.clashes")["clashes"], "aligned pair clashes")
        b.run("assembly.move", component=nid, rotate={"axis": Z, "angle": 90}, to=[0, 0, FEED])
        b.settle()
        flat = fid(b, nid, "plane", [-6.5, 0, 3.4 + FEED], [-1, 0, 0])
        b.run("doc.save", path=str(pair))
        b.run("doc.close", discard_changes=True)
        if migrate:
            shaft, nut, pair = migrate(new, shaft, nut, pair)
        saved = [p.read_bytes() for p in (shaft, nut, pair)]
        b = new(file=str(pair))
        b.settle()
        check(b.state()["header_objects"] == 2, "header count changed after reopening")
        pose = comp(b, nid)["placement"]
        check(math.dist(pose["origin"], [0, 0, FEED]) < 1e-7 and math.dist(pose["x_axis"], [0, 1, 0]) < 1e-7,
              "reopened nut lost the screw motion")
        check(fid(b, nid, "plane", [-6.5, 0, 3.4 + FEED], [-1, 0, 0]) == flat, "nut flat changed")
        check(not b.run("assembly.clashes")["clashes"], "matched pair clashes after reopening")
        if migrate:
            b.run("assembly.move", component=nid, rotate={"axis": Z, "angle": -90}, to=[0, 0, 0])
            b.settle()
            zero = comp(b, nid)["placement"]
            check(math.dist(zero["origin"], [0, 0, 0]) < 1e-7 and math.dist(zero["x_axis"], [1, 0, 0]) < 1e-7,
                  "nut did not move to zero pose")
            check(not b.run("assembly.clashes")["clashes"], "migrated aligned pair clashes")
            b.run("assembly.move", component=nid, rotate={"axis": Z, "angle": 90}, to=[0, 0, FEED])
            b.settle()
        before = comps(b)["components"]
        for ext in ("step", "stl", "3mf"):
            path = root / f"pair.{ext}"
            b.run("doc.export", path=str(path))
            check(comps(b)["components"] == before, f"{ext} changed the live assembly")
            if ext != "step":
                read_mesh(path)
        check(saved == [p.read_bytes() for p in (shaft, nut, pair)], "changed source files")
        b.run("assembly.move", component=nid, to=[0, 0, 0])
        b.settle()
        hits = b.run("assembly.clashes")["clashes"]
        check(len(hits) == 1 and set(hits[0]["components"]) == {sid, nid} and hits[0]["volume_mm3"] > 1,
              f"missing actual interference: {hits}")
        b.run("doc.close", discard_changes=True)
        b, props = imported(new, root / "pair.step")
        check(props["bodies"] == 2, "lost STEP component")
        box = props["bounds_mm"]
        verify(props["volume_mm3"], box["min"] + box["max"], SHAFT + NUT, BOX, 0.005)
        b.run("doc.close", discard_changes=True)
        check(not volume_errors, "; ".join(volume_errors))
