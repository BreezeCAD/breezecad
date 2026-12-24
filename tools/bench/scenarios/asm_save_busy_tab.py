"""Another tab must not replace an assembly's busy part or change its history."""
import math
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from _asm import check, make_plate


def run(new):
    with TemporaryDirectory(prefix="busy-save-") as root:
        folder = Path(root)
        part = Path(make_plate(new(), folder, t=13))
        assembly, alias, free = (folder / name for name in ("unit.bzc", "alias.bzc", "free.bzc"))
        b = new()
        b.run("assembly.new")
        cid = b.run("assembly.place", file=str(part), at=[0, 0, 0])["id"]
        b.run("doc.save", path=str(assembly))
        os.link(part, alias)

        def files():
            return assembly.read_bytes(), part.read_bytes()

        def thickness(expected):
            b.settle()
            def height(sign):
                face, = b.run("assembly.faces", component=cid, kind="plane", normal=[0, 0, sign])["faces"]
                return face["point"][2]
            actual = height(1) - height(-1)
            print("plate", actual, "expected", expected, "dirty", b.state()["modified"], flush=True)
            check(abs(actual - expected) < 1e-4, "wrong plate after tab operation")

        original = files()
        b.run("assembly.edit_in_place", component=cid)
        b.run("part.set_parameter", name="d5", value=17)
        b.settle()
        b.run("assembly.return_to_assembly")
        thickness(17)
        b.run("app.new_part")
        sk = b.run("sketch.create", plane="XY")["id"]
        b.run("sketch.add", sketch=sk, items=[{"type": "circle", "center": [0, 0], "diameter": 8}])
        b.run("feature.extrude", sketch=sk, distance=10)
        b.settle()
        tabs = b.run("app.documents")
        check(len(tabs) == 2 and tabs[1]["active"] and all(t["modified"] for t in tabs), "expected two dirty tabs")
        for path in (part, alias):
            result = b.try_run("doc.save", path=str(path))
            b.settle()
            same = tuple(a == b0 for a, b0 in zip(files(), original))
            print("busy", path.name, result, "unchanged assembly/part", same, "tabs", b.run("app.documents"), flush=True)
            check(path.name in result.get("error", "") and assembly.stem in result["error"], "wrong busy refusal")
            check(same == (True, True) and os.path.samefile(part, alias), "changed an original or detached alias")
            check(b.run("app.documents") == tabs and b.state()["can_undo"], "changed tabs or lost undo")

        b.run("doc.save", path=str(free))
        b.settle()
        check(not b.state()["modified"] and files() == original, "ordinary Save As failed")
        b.run("app.activate", index=0)
        thickness(17)
        # A file already open in its own tab must still be protected.
        copy = free.read_bytes()
        before = b.run("app.documents")
        refused = b.try_run("doc.save", path=str(free))
        check(free.name in refused.get("error", "") and files() == original, "overwrote another tab")
        check(free.read_bytes() == copy and b.run("app.documents") == before, "changed the open destination or tabs")
        b.run("doc.undo")
        thickness(13)
        b.run("doc.redo")
        thickness(17)
        check(files() == original and b.state()["modified"], "undo/redo changed disk or lost edits")
        b.key("ctrl+s")
        b.settle()
        saved = files()
        check(saved[1] != original[1] and not b.state()["modified"], "owner could not save")

        # With the plate clean, a real writer failure must not drop its undo data.
        b.run("app.activate", index=1)
        b.settle()
        blocker = Path(str(part) + ".saving")
        blocker.mkdir()
        before = b.run("app.documents")
        refused = b.try_run("doc.save", path=str(part))
        blocker.rmdir()
        print("writer refusal", refused, flush=True)
        check(b.run("app.documents") == before and free.read_bytes() == copy, "writer failure changed open tabs")
        check(str(folder) in refused.get("error", "") and files() == saved, "expected a writer failure")
        b.run("app.activate", index=0)
        b.settle()
        b.run("doc.undo")
        thickness(13)
        b.run("doc.redo")
        thickness(17)
        check(files() == saved, "undo/redo wrote to disk")
        b = new()
        b.run("app.open", path=str(assembly))
        thickness(17)
        b.run("app.open", path=str(free))
        b.settle()
        check(abs(b.run("part.properties")["volume_mm3"] - 160*math.pi) < 1e-5, "lost free copy")
        check(files() == saved, "reopening changed the originals")
