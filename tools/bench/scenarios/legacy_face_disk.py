"""An old face reference must survive real file open, rebuild, save and reopen."""
import json
import shutil
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from bench import check


def run(new):
    with TemporaryDirectory(prefix="legacy-face-") as work:
        seed, old, saved = (Path(work) / name for name in ("seed.bzc", "legacy.bzc", "saved.bzc"))
        b = new()
        b.run("app.new_part")
        for x, depth in ((25, 13), (-25, 20), (5, 1)):
            sk = b.run("sketch.create", plane="XY")["id"]
            b.run("sketch.add", sketch=sk, items=[{"type": "rectangle", "center": [x, 5],
                                                   "width": 10, "height": 10}])
            b.run("feature.extrude", sketch=sk, distance=depth, operation="new_body")
        b.run("doc.save", path=str(seed))
        b.run("doc.close", discard_changes=True)

        # Only the temporary fixture uses the old unowned reference.
        with ZipFile(seed) as source, ZipFile(old, "w") as archive:
            data = json.loads(source.read("document.json"))
            support, _, post = [f for f in data["features"] if f["type"] == "extrude"]
            post.update(extent="toPlane", toFace={"normal": [0, 0, 1], "point": [25, 5, 13]})
            for name in source.namelist():
                archive.writestr(name, json.dumps(data) if name == "document.json" else source.read(name))
        before = old.read_bytes()

        def verify(path, expected):
            b.run("app.open", path=str(path))
            b.settle()
            props = b.run("part.properties")
            print(path.name, props, flush=True)
            check(props["bodies"] == 3 and abs(props["volume_mm3"] - expected) < 1e-5,
                  "the post did not stop at the shorter support")

        verify(old, 4600)
        b.run("doc.save", path=str(saved))
        b.run("doc.close", discard_changes=True)
        for fixture in (old, saved):
            shutil.copyfile(fixture, b.work / fixture.name)
        with ZipFile(saved) as archive:
            features = json.loads(archive.read("document.json"))["features"]
            face = next(f for f in features if f["id"] == post["id"])["toFace"]
            print("stored reference", face, "expected owner", support["id"], flush=True)
            check(face.get("body") == support["id"], "wrong or missing owner")
        b = new()
        verify(saved, 4600)
        b.run("part.set_parameter", name=support["distance"]["name"], value=15)
        b.settle()
        volume = b.run("part.properties")["volume_mm3"]
        print("after raising the support to 15 mm", volume, flush=True)
        check(abs(volume - 5000) < 1e-5, "post lost the saved support on rebuild")
        check(old.read_bytes() == before, "source file changed")
        b.run("doc.close", discard_changes=True)
