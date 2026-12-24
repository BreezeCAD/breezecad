"""Measure Save As failure before, after undo/redo and after reopening a synthetic source."""
from pathlib import Path
from tempfile import TemporaryDirectory
from _asm import check, comp, make_plate


def run(new):
    with TemporaryDirectory(prefix="asm-controls-") as work:
        root = Path(work)
        folder = root / "source"
        folder.mkdir()
        part = Path(make_plate(new(), folder, t=13))
        original = folder / "plate.bzc"
        b = new()
        b.run("assembly.new")
        cid = b.run("assembly.place", file=str(part), at=[0, 0, 0])["id"]
        b.run("doc.save", path=str(original))
        baseline = original.read_bytes(), part.read_bytes()
        link = comp(b, cid)["file"]
        b.run("assembly.edit_in_place", component=cid)
        b.run("part.set_parameter", name="d5", value=17)
        b.settle()
        b.run("assembly.return_to_assembly")
        b.settle()

        def report(label):
            b.settle()
            state = b.state()
            ref = comp(b, cid)["file"]
            plane, = b.run("assembly.faces", component=cid, kind="plane", normal=[0, 0, 1])["faces"]
            height = plane["point"][2]
            same = (original.read_bytes() == baseline[0], part.read_bytes() == baseline[1])
            print(label, "height", height, "dirty", state["modified"], "undo", state["can_undo"],
                  "redo", state["can_redo"], "unchanged assembly/part", same, "ref", ref, flush=True)
            return height, state["modified"], same, ref

        report("after edit")
        target = root / "dest" / "copy.bzc"
        target.mkdir(parents=True)
        refused = b.try_run("doc.save", path=str(target))
        print("refusal", refused, "entries", [x.name for x in target.parent.iterdir()], flush=True)
        check("error" in refused, "unexpected Save As into a directory")
        result = report("failed")
        print("undo response", b.try_run("doc.undo"), flush=True)
        undone = report("undo")
        print("redo response", b.try_run("doc.redo"), flush=True)
        redone = report("redo")
        b.run("doc.close", discard_changes=True)
        b = new()
        b.run("app.open", path=str(original))
        reopened = report("source reopen")
        check(all(t[2] == (True, True) and t[3] == link for t in (result, undone, redone, reopened)),
              "original bytes or reference changed")
        check(result[1] and redone[1] and not reopened[1], "wrong dirty state")
        for item, expected in zip((result, undone, redone, reopened), (17, 13, 17, 13)):
            check(abs(item[0]-expected) < 1e-4, f"expected {expected} mm after Save As control")
        check(list(target.parent.iterdir()) == [target], "left orphaned files")
