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
    check(result["state"] == "ok", f"failed thread: {result}")
    fields = b.run("part.feature", id=result["id"])["fields"]
    check(fields.get("profile") == "metric60", "new thread retained a legacy V groove")
    check(fields["leftHanded"] == left and result["thread"]["pitch_mm"] == float(pitch),
          "thread hand or pitch changed")
    path = str(folder / (name + ".bzc"))
    b.run("doc.save", path=path)
    b.run("doc.close", discard_changes=True)
    b.run("app.open", path=path)
    b.settle()
    restored = b.run("part.feature", id=result["id"])["fields"]
    check(restored["profile"] == "metric60" and restored["leftHanded"] == left, "saved profile changed")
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
                report = b.run("assembly.clashes")
                check(report["unchecked_pairs"] == 0 and not report["cosmetic_threads"], "incomplete pair check")
                return sum(c["volume_mm3"] for c in report["clashes"])

            if name == "nut":
                check(overlap() < 1e-4, "matched threads interfere")
                pose = b.run("assembly.move", component=cid, rotate={"axis": [0, 0, 1], "angle": 90},
                             to=[0, 0, 1.25 / 4])["placement"]
                check(abs(pose["origin"][2] - 1.25 / 4) < 1e-7 and abs(pose["x_axis"][1] - 1) < 1e-7,
                      f"move did not apply translation and rotation: {pose}")
                check(overlap() < 1e-4, "quarter turn plus quarter pitch interferes")
                b.run("assembly.move", component=cid, to=[0, 0, 0])
                check(overlap() > 1, "wrong phase went undetected")
                b.run("assembly.move", component=cid, to=[1, 0, 0])
                check(overlap() > 1, "misaligned axes went undetected")
            else:
                check(overlap() > 1, f"{name} went undetected")
            b.run("doc.close", discard_changes=True)
