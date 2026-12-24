"""A failed final assembly write leaves the source project ready to save again."""
import json
from hashlib import sha256
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from _asm import check, make_plate


def run(new):
    with TemporaryDirectory(prefix="asm-save-retry-") as folder:
        root = Path(folder)
        source, blocked, retry = (root / name for name in ("source", "blocked", "retry"))
        for path in (source, blocked, retry):
            path.mkdir()
        part = Path(make_plate(new(), source, t=13))
        support = Path(make_plate(new(), source, name="support", t=8))
        original, target, copy = source / "source.bza", blocked / "blocked.bza", retry / "copy.bza"
        b = new()
        b.run("assembly.new")
        cid = b.run("assembly.place", file=str(part))["id"]
        linked = b.run("assembly.place", file=str(support), at=[100, 0, 0])["id"]
        b.run("doc.save", path=str(original))
        b.run("assembly.edit_in_place", component=linked)
        b.settle()
        sketch = b.run("sketch.create", plane="XY")["id"]
        b.run("assembly.project_edge", sketch=sketch, component=cid, point=[0, -25, 13], adaptive=False)
        b.settle()
        b.run("assembly.return_to_assembly")
        b.settle()
        b.key("ctrl+s")
        b.settle()

        def contexts(path):
            with ZipFile(path) as archive:
                doc = json.loads(archive.read("document.json"))
            return [p["assembly"] for f in doc["features"] for p in f.get("contextProjections", [])]

        check(contexts(support) == ["source"] and not b.state()["modified"], "invalid saved context")

        def source_hashes():
            return {p.name: sha256(p.read_bytes()).hexdigest() for p in source.iterdir() if p.is_file()}

        def links():
            return [c["file"] for c in b.run("assembly.components")["components"]]

        def thickness():
            b.settle()
            faces = [b.run("assembly.faces", component=cid, kind="plane", normal=[0, 0, sign])["faces"]
                     for sign in (1, -1)]
            return faces[0][0]["point"][2] - faces[1][0]["point"][2]

        baseline = source_hashes()
        original_links = links()
        b.run("assembly.edit_in_place", component=cid)
        b.run("part.set_parameter", name="d5", value=17)
        b.settle()
        b.run("assembly.return_to_assembly")
        check(abs(thickness() - 17) < 1e-5, "setup lost the edit")
        tabs = b.run("app.documents")
        target.mkdir()
        refused = b.try_run("doc.save", path=str(target))
        b.settle()

        def observation(stage, expected):
            h = thickness()
            state = b.state()
            current_links = links()
            same = source_hashes() == baseline
            extras = sorted(p.name for p in blocked.iterdir() if p != target)
            same_tabs = b.run("app.documents") == tabs
            print(stage, "thickness", h, "dirty", state["modified"], "links", current_links,
                  "unchanged originals", same, "extra copies", extras, "same tabs", same_tabs, flush=True)
            return (abs(h - expected) < 1e-5 and state["modified"] and current_links == original_links
                    and same and not extras and same_tabs)

        print("final writer", refused, flush=True)
        check(target.is_dir() and str(target) in refused.get("error", ""), "did not reach the final assembly writer")
        unchanged = observation("after refusal", 17)
        b.run("doc.undo")
        undone = observation("after undo", 13)
        b.run("doc.redo")
        redone = observation("after redo", 17)
        check(unchanged and undone and redone, "failed Save As changed links, files or undo history")

        check(not list(retry.iterdir()), "retry folder is not empty")
        b.run("doc.save", path=str(copy))
        b.settle()
        check(not b.state()["modified"] and abs(thickness() - 17) < 1e-5, "retry lost the edited part")
        check(source_hashes() == baseline, "retry changed the originals")
        copied_links = links()
        b.run("doc.undo")
        check(abs(thickness() - 13) < 1e-5 and links() == copied_links, "undo resolves an original after retry")
        b.run("doc.redo")
        check(abs(thickness() - 17) < 1e-5 and links() == copied_links, "redo lost the copied links")
        b = new()
        b.run("app.open", path=str(copy))
        check(abs(thickness() - 17) < 1e-5, "reopened copy lost the edit")
        new_parts = [(retry / link).resolve() for link in links()]
        check(len(set(new_parts)) == 2 and all(p.parent == retry and p.is_file() for p in new_parts),
              "copy still refers to the source")
        check(set(retry.iterdir()) == {copy, *new_parts}, "extra files after retry")
        check(contexts(new_parts[1]) == ["copy"] and contexts(support) == ["source"], "wrong copied context")
        b.run("app.open", path=str(original))
        check(abs(thickness() - 13) < 1e-5 and links() == original_links, "source project changed")
        check(source_hashes() == baseline and list(blocked.iterdir()) == [target], "changed source or refused folder")
        print("reopened copy 17 mm and source 13 mm, source hashes unchanged", flush=True)
