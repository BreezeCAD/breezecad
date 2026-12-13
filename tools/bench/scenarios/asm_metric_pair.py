"""Real M8 threads mate at matching phase. Misalignment must still collide."""
from pathlib import Path
from tempfile import TemporaryDirectory

from _asm import check


def make_thread(b, folder, name, female, left=False, pitch="1.25"):
    diameters = [14, 6.8] if female else [8]
    b.run("app.new_part")
    sk = b.run("sketch.create", plane="XY")["id"]
    b.run("sketch.add", sketch=sk,
          items=[dict(type="circle", center=[0, 0], diameter=d) for d in diameters])
    b.run("feature.extrude", sketch=sk, distance=5)
    result = b.run("feature.thread", axis_point=[0, 0, 0], diameter=diameters[-1],
                   pitch=pitch, left_handed=left, cosmetic=False)
    check(result["thread"]["external"] == (not female), f"wrong surface: {result}")
    path = str(folder / (name + ".bzc"))
    b.run("doc.save", path=path)
    b.run("doc.close", discard_changes=True)
    return path


def run(new):
    with TemporaryDirectory(prefix="asm-m8-") as root:
        b = new()
        shaft = make_thread(b, Path(root), "shaft", False)
        for name, left, pitch in [("nut", False, "1.25"), ("wrong-hand", True, "1.25"), ("wrong-pitch", False, "1")]:
            nut = make_thread(b, Path(root), name, True, left, pitch)
            b.run("assembly.new")
            b.run("assembly.place", file=shaft, at=[0, 0, 0])
            cid = b.run("assembly.place", file=nut, at=[0, 0, 0])["id"]

            def overlap():
                b.settle()
                return sum(c["volume_mm3"] for c in b.run("assembly.clashes")["clashes"])

            if name == "nut":
                check(overlap() < 1e-4, "matched threads interfere")
                b.run("assembly.move", component=cid, rotate={"axis": [0, 0, 1], "angle": 90}, to=[0, 0, 1.25/4])
                check(overlap() < 1e-4, "quarter turn plus quarter pitch interferes")
                b.run("assembly.move", component=cid, to=[0, 0, 0])
                check(overlap() > 1, "wrong phase went undetected")
                b.run("assembly.move", component=cid, to=[1, 0, 0])
                check(overlap() > 1, "misaligned axes went undetected")
            else:
                check(overlap() > 1, f"{name} went undetected")
            b.run("doc.close", discard_changes=True)
