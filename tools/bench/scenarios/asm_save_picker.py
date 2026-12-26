"""Exercise Ctrl+Shift+S in the packaged desktop app with scripted picker replies."""
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from _asm import check, make_plate


def contexts(path):
    with ZipFile(path) as archive:
        doc = json.loads(archive.read("document.json"))
    return [p["assembly"] for f in doc["features"] for p in f.get("contextProjections", [])]


def run(new):
    with TemporaryDirectory(prefix="save-picker-") as tmp:
        root = Path(tmp)
        folder = root / "project"
        folder.mkdir()
        part = Path(make_plate(new(), folder, name="part", t=13))
        linked = Path(make_plate(new(), folder, name="linked", t=5))
        unit, alias = folder / "unit.bza", folder / "alias.bzc"
        helper = Path(__file__).resolve().parents[1] / "fixtures" / "save-picker"
        b = new(env={"PATH": str(helper) + os.pathsep + os.environ["PATH"],
                     "BZ_PICKER": str(root), "XDG_SESSION_DESKTOP": "gnome"})
        b.run("assembly.new")
        source = b.run("assembly.place", file=str(part), at=[0, 0, 0])["id"]
        target = b.run("assembly.place", file=str(linked), at=[0, 0, 25])["id"]
        b.settle()
        b.run("doc.save", path=str(unit))
        b.run("assembly.edit_in_place", component=target)
        b.settle()
        sk = b.run("sketch.create", plane="XY")["id"]
        b.run("assembly.project_edge", sketch=sk, component=source, point=[0, -25, 13])
        b.settle()
        b.run("assembly.return_to_assembly")
        b.settle()
        b.key("ctrl+s")
        b.settle()
        check(contexts(linked) == ["unit"] and not b.state()["modified"], "missing saved context link")
        os.link(part, alias)
        b.run("assembly.place", file=str(part), at=[100, 0, 0])
        b.settle()

        def snapshot():
            return {p.name: p.read_bytes() for p in folder.iterdir() if p.is_file()}

        def pick(path):
            args = root / "args"
            args.unlink(missing_ok=True)
            (root / "response").write_text(str(path), encoding="utf-8")
            b.key("ctrl+shift+s")
            state = b.state()  # Read the notification before it fades.
            b.settle()
            check(args.exists(), "Save As did not invoke the picker")
            flags = args.read_text().splitlines()
            check("--save" in flags and "--confirm-overwrite" in flags, "wrong picker mode")
            return state

        original = snapshot()
        tabs = b.run("app.documents")
        components = b.run("assembly.components")
        check(tabs[0]["modified"], "expected a pending assembly edit")
        for path in (part, alias, ""):
            state = pick(path)
            now = snapshot()
            changed = [k for k in original.keys() | now.keys() if original.get(k) != now.get(k)]
            print("picker", Path(path).name if path else "cancel", "changed", changed,
                  "links", contexts(linked), "dirty", state["modified"], flush=True)
            check(not changed and os.path.samefile(part, alias), "Save As wrote to the source project")
            check(b.run("app.documents") == tabs and b.run("assembly.components") == components,
                  "retargeted assembly or component")
            check(state["modified"] and state["can_undo"], "lost edit")
            if path:
                check(any(n["kind"] == "error" and path.name in n["text"] for n in state["notes"]),
                      "missing conflict notification for the actual selection")
        b.run("doc.undo")
        b.settle()
        check(len(b.run("assembly.components")["components"]) == 2, "undo lost")
        b.run("doc.redo")
        b.settle()
        check(b.run("assembly.components") == components and snapshot() == original, "redo changed project")

        # A free name without an extension must still save successfully.
        dest = root / "new"
        dest.mkdir()
        state = pick(dest / "copy")
        saved = dest / "copy.bza"
        check(saved.is_file() and not state["modified"], "missing .bza on a free name")
        check(snapshot() == original, "ordinary Save As changed the original")
        b = new()
        b.run("app.open", path=str(saved))
        b.settle()
        items = b.run("assembly.components")["components"]
        check(len(items) == 3 and not any(x.get("problem") for x in items), "broken assembly copy")
        check(contexts(dest / items[1]["file"]) == ["copy"], "wrong new context")
        print("reopened", saved.name, "instances", len(items), "original links", contexts(linked), flush=True)
