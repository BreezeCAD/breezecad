"""Save As must not replace an assembly's own component, even through an alias."""
import math
import os
from pathlib import Path
from tempfile import TemporaryDirectory

from _asm import check, make_plate


def run(new):
    with TemporaryDirectory(prefix="asm-component-target-") as root:
        folder = Path(root)
        part = Path(make_plate(new(), folder, t=13))
        original, copy = folder / "unit.bzc", folder / "copy.bzc"
        b = new()
        b.run("assembly.new")
        b.run("assembly.place", file=str(part), at=[0, 0, 0])
        b.run("doc.save", path=str(original))
        b.run("assembly.place", file=str(part), at=[100, 0, 0])
        b.settle()
        b.key("ctrl+s")
        b.settle()
        check(not b.state()["modified"], "Ctrl+S did not save the two instances")
        baseline = original.read_bytes(), part.read_bytes()
        b.run("assembly.place", file=str(part), at=[200, 0, 0])
        b.settle()

        def components():
            return b.run("assembly.components")["components"]

        def verify(count):
            b.settle()
            items = components()
            check(len(items) == count, f"expected {count} components, got {items}")
            for i, item in enumerate(items):
                check(not item.get("problem") and item["placement"]["origin"] == [100*i, 0, 0],
                      f"broken or misplaced component: {item}")
                top, = b.run("assembly.faces", component=item["id"], kind="plane", normal=[0, 0, 1])["faces"]
                check(abs(top["point"][2] - 13) < 1e-5, "part is not the original plate")

        verify(3)
        before = components()
        alias = folder / "alias.bzc"
        os.link(part, alias)
        for target in (part, alias):
            result = b.try_run("doc.save", path=str(target))
            b.settle()
            state = b.state()
            unchanged = original.read_bytes() == baseline[0], part.read_bytes() == baseline[1]
            print("Save As", target.name, result, "unchanged assembly/part", unchanged,
                  "same target", target.read_bytes() == baseline[1], "dirty", state["modified"],
                  "undo", state["can_undo"], flush=True)
            check("error" in result, f"overwrote component via {target.name}")
            check(target.name in result["error"] and os.path.samefile(part, alias), "wrong refusal or broken link")
            check(unchanged == (True, True) and target.read_bytes() == baseline[1], "overwrote a file")
            check(state["modified"] and state["can_undo"] and components() == before, "lost pending edit")
            active, = [d for d in b.run("app.documents") if d["active"]]
            check(active["path"] == str(original), "assembly retargeted on refusal")
        b.run("doc.undo")
        verify(2)
        b.run("doc.redo")
        verify(3)
        check(b.state()["modified"], "lost dirty state after redo")
        b.run("doc.save", path=str(copy))
        b.settle()
        check(not b.state()["modified"], "ordinary Save As did not clear dirty state")
        b.run("doc.close")
        b = new()
        for path, count in ((copy, 3), (original, 2)):
            b.run("app.open", path=str(path))
            verify(count)
            check(not b.state()["modified"], "opened document is dirty")
            print("reopened", path.name, count, "instances of the 13 mm part", flush=True)
            b.run("doc.close")
        check((original.read_bytes(), part.read_bytes()) == baseline, "save or reopen changed an original")

        # A new in-place part reserves a name before it has an inode.
        b.run("app.open", path=str(copy))
        b.settle()
        saved = copy.read_bytes()
        cid = b.run("assembly.create_part", name="pin", plane={"origin": "xy"})["component"]
        b.settle()
        sk = b.run("sketch.create", plane="XY")["id"]
        b.run("sketch.add", sketch=sk, items=[{"type": "circle", "center": [0, 0], "diameter": 8}])
        b.run("feature.extrude", sketch=sk, distance=10)
        b.settle()
        b.run("assembly.return_to_assembly")
        b.settle()
        pending = components()
        pin = folder / next(item["file"] for item in pending if item["id"] == cid)
        check(pin.parent == folder and not pin.exists(), "expected an unwritten part beside the assembly")
        link = folder / "linked"
        link.symlink_to(folder, target_is_directory=True)
        for directory in (os.path.join(folder, "."), str(link)):
            result = b.try_run("doc.save", path=os.path.join(directory, pin.name))
            b.settle()
            print("pending part", pin.name, result, "created", pin.exists(), "dirty", b.state()["modified"], flush=True)
            check(pin.name in result.get("error", "") and not pin.exists(), "saved assembly over a pending part")
            check(b.state()["modified"] and components() == pending and copy.read_bytes() == saved, "changed assembly")
        b.run("doc.save")
        b.run("doc.close")
        b = new()
        b.run("app.open", path=str(pin))
        b.settle()
        check(abs(b.run("part.properties")["volume_mm3"] - 160 * math.pi) < 1e-5, "lost the new part")
        b.run("doc.close")
        check((original.read_bytes(), part.read_bytes()) == baseline, "changed original documents")
