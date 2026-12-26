"""Packaged CLI, then the same GUI readback and exports as the #235 control."""
from contextlib import contextmanager
from copy import deepcopy
import hashlib
import json
import math
import os
from pathlib import Path
import signal
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
from zipfile import ZipFile

from _asm import check
import asm_m8_iso4032 as control


def invoke(*args, ok=True, env=None):
    result = subprocess.run([os.environ["BZ_BIN"], *args], capture_output=True,
                            timeout=90, text=True, env=env)
    print("migrator", args, result.returncode, result.stdout, result.stderr[-500:], flush=True)
    check((result.returncode == 0) == ok, "unexpected migration exit status")
    report = json.loads(result.stdout)
    check(report["ok"] == ok and (ok or report["error"]), "missing outcome")
    return report


def recipe(path):
    with ZipFile(path) as archive:
        return json.loads(archive.read("document.json"))


def rewrite(path, document, member="document.json"):
    with ZipFile(path) as archive:
        entries = {name: archive.read(name) for name in archive.namelist()}
    entries[member] = json.dumps(document).encode()
    with ZipFile(path, "w") as archive:
        for name, data in entries.items():
            archive.writestr(name, data)


def rejections(shaft, pair):
    root = pair.parent
    output = root / "failed"
    saved = shaft.read_bytes()
    with ZipFile(shaft) as archive:
        manifest = json.loads(archive.read("manifest.json"))
    manifest["internalUnits"]["length"] = "inch"
    rewrite(shaft, manifest, "manifest.json")
    failure = invoke("--project-migrate", pair, output, ok=False)
    check("manifest.json" in failure["error"] and not output.exists(), "unsupported units")
    with ZipFile(shaft) as archive:
        manifest = json.loads(archive.read("manifest.json"))
    manifest["internalUnits"]["length"] = "mm"
    del manifest["documentType"]
    rewrite(shaft, manifest, "manifest.json")
    check("тип документа" in invoke("--project-analyze", pair, ok=False)["error"],
          "inferred missing document type")
    shaft.write_bytes(saved)
    for src, edit in (
        (pair, lambda d: d["components"][0].update(path="missing.bzc")),
        (pair, lambda d: d["components"][0].update(id=d["components"][1]["id"])),
        # 4e800416 used a different thread recipe, reverted in 1207f407.
        # Even a nominal metric specimen must not be silently read as a V cut.
        (shaft, lambda d: d["features"][-1].update(
            thread={"standard": "metric", "fit": "nominal", "leadChamfer": False})),
        (shaft, lambda d: d["features"][-1].update(profile="future")),
        (shaft, lambda d: d["features"][-1].update(profile="metric60")),
        (shaft, lambda d: d["features"][1].update(sketch=99999)),
        (shaft, lambda d: d["features"][-1].update(id=d["features"][0]["id"])),
        (shaft, lambda d: d["features"][0]["curves"][0].update(center=99999)),
        (shaft, lambda d: d["features"][-1]["face"].update(radius=3.99)),
        (shaft, lambda d: d["features"][-1]["pitch"].update(expression="1.5")),
    ):
        saved, data = src.read_bytes(), recipe(src)
        edit(data)
        rewrite(src, data)
        broken = src.read_bytes()
        refusal = invoke("--project-migrate", pair, output, ok=False)
        if src == shaft and "thread" in data["features"][-1]:
            check("обратную сериализацию без потерь" in refusal["error"] and not refusal["published"],
                  "experimental thread data silently lost or rejected for an unrelated reason")
        check(not output.exists() and src.read_bytes() == broken, "unsafe failure")
        src.write_bytes(saved)

    # Same nut orientation with the quarter-pitch feed removed is the
    # positive interference control. Dry run and publication must both fail.
    saved, data = pair.read_bytes(), recipe(pair)
    data["components"][1]["placement"]["origin"] = [0, 0, 0]
    rewrite(pair, data)
    broken = pair.read_bytes()
    for args in (("--project-analyze", pair), ("--project-migrate", pair, output)):
        refusal = invoke(*args, ok=False)
        check("Пересечение" in refusal["error"] and pair.read_bytes() == broken and not output.exists(),
              "wrong phase not diagnosed")
    pair.write_bytes(saved)

    output.mkdir()
    failure = invoke("--project-migrate", pair, output, ok=False)
    check("уже существует" in failure["error"], "expected destination conflict")
    check(output.is_dir() and not list(output.iterdir()), "replaced existing directory")
    output.rmdir()
    locked = root / "locked"
    locked.mkdir(mode=0o500)
    try:
        error = invoke("--project-migrate", pair, locked / "new", ok=False)["error"]
        check("locked" in error, "expected write denial")
        check(not list(locked.iterdir()), "leaked files on write denial")
    finally:
        locked.chmod(0o700)
        locked.rmdir()


@contextmanager
def child_cli(args, env=None):
    with subprocess.Popen(args, env=env, stdout=subprocess.PIPE, text=True) as proc:
        try:
            yield proc
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.communicate(timeout=10)


def interrupt(pair):
    root = pair.parent
    before = set(root.iterdir())
    with child_cli([os.environ["BZ_BIN"], "--project-migrate", pair, root / "cancelled"]) as proc:
        deadline = time.monotonic() + 90
        while not list(root.glob(".bz-migrate-*")):
            if proc.poll() is not None or time.monotonic() > deadline:
                raise AssertionError("did not observe staging")
            time.sleep(.01)
        proc.send_signal(signal.SIGINT)
        out, _ = proc.communicate(timeout=90)
        check(proc.returncode > 0 and "прервана" in json.loads(out)["error"], "cancellation ignored")
    check(set(root.iterdir()) == before, "cancellation left a partial copy")


def publication(pair, originals, reference, hashes):
    """Kill only our CLI child, after the files exist but before the rename."""
    before = hashes()
    with TemporaryDirectory(prefix="m8-publication-") as folder:
        root = Path(folder)
        target = root / "project"
        env = dict(os.environ, HOME=folder, XDG_CONFIG_HOME=str(root / "config"))
        args = [os.environ["BZ_BIN"], "--project-migrate", pair, target]

        def wait_for_stage(proc):
            deadline = time.monotonic() + 90
            while proc.poll() is None and time.monotonic() < deadline:
                for stage in root.glob(".bz-migrate-*"):
                    if all((stage / f.name).is_file() for f in originals):
                        check(not target.exists(), "published before validation")
                        return stage
                time.sleep(.01)
            raise AssertionError("missed pre-publication window")

        # Another writer claims the still-free final name. An empty directory
        # distinguishes no-replace publication from a plain POSIX rename.
        with child_cli(args, env) as proc:
            stage = wait_for_stage(proc)
            target.mkdir()
            identity = target.stat()
            out, _ = proc.communicate(timeout=90)
            failure = json.loads(out)
            check(proc.returncode == 1 and not failure["ok"] and not failure["published"] and
                  "атомарно" in failure["error"], "publication conflict was not reported")
            check(os.path.samestat(identity, target.stat()) and not list(target.iterdir()) and
                  not stage.exists() and hashes() == before, "replaced another writer's directory")
            target.rmdir()  # Only the empty directory created by this test.

        with child_cli(args, env) as proc:
            orphan = wait_for_stage(proc)
            proc.kill()
            out, _ = proc.communicate(timeout=90)
            check(proc.returncode == -signal.SIGKILL and not out and not target.exists() and
                  orphan.is_dir() and hashes() == before, "abrupt exit published or damaged files")
        leftovers = {p: p.read_bytes() for p in orphan.rglob("*") if p.is_file()}
        check(all(orphan / f.name in leftovers for f in originals), "unexpected orphan contents")
        retry = invoke("--project-migrate", pair, target, env=env)
        check(retry["published"] and [recipe(target / p.name) for p in originals] == reference and
              hashes() == before, "restart failed to create a fresh verified project")
        check({p: p.read_bytes() for p in orphan.rglob("*") if p.is_file()} == leftovers,
              "restart modified another run's staging directory")
        print("M8 publication: empty target protected, SIGKILL before rename, source SHA and restart passed",
              flush=True)


def shared(pair):
    project = pair.with_name("shared.bza")
    data = recipe(pair)
    instance = deepcopy(data["components"][0])
    instance.update(id=data["nextId"], name="second shaft")
    instance["placement"]["origin"] = [50, 0, 0]
    data["nextId"] += 1
    data["components"].append(instance)
    # Second component supplied via an absolute path, shared shaft via
    # one relative reference. Neither physical file may be rewritten.
    expected = deepcopy(data)
    external = pair.parent / data["components"][1]["path"]
    original = external.read_bytes()
    data["components"][1]["path"] = str(external)
    project.write_bytes(pair.read_bytes())
    rewrite(project, data)
    output = pair.parent / "shared"
    check(invoke("--project-migrate", project, output)["changes"] == 2, "duplicate definition")
    check(external.read_bytes() == original, "external file modified")
    check(recipe(output / project.name) == expected and len(list(output.glob("*.bzc"))) == 2,
          "shared part copied twice or placement lost")
    instance["path"] = "./" + instance["path"]
    rewrite(project, data)
    check("группировк" in invoke("--project-analyze", project, ok=False)["error"], "merged BOM positions")


def install_during_copy(b, target):
    # The bench sets HOME and XDG_CONFIG_HOME per process. Never install in
    # the runner's normal user profile or modify the shipped library.
    check(sys.platform == "linux" and b.home.resolve() == b.work.resolve() / "home",
          "standard-pack test requires an isolated Linux profile")
    template = Path(__file__).resolve().parents[3] / "assets" / "library" / "angles.bzlib"
    pack = json.loads(template.read_text(encoding="utf-8"))
    pack["id"] = "migration-test"
    for kind in pack["kinds"]:
        kind["id"] = "migration." + kind["id"]
    for standard in pack["standards"]:
        standard["id"] = "migration." + standard["id"]
        standard["kind"] = "migration." + standard["kind"]
    source = b.work / "migration-test.bzlib"
    source.write_text(json.dumps(pack, ensure_ascii=False), encoding="utf-8")
    installed = b.home / ".config" / "breezecad" / "library" / source.name
    check(not installed.exists(), "pack directory is not fresh")
    b.wait_for("migrate-stop")
    result = b.run("library.add_pack", path=str(source))
    check(b.find("migrate-stop") and not target.exists(), "pack reload missed the migration")
    check(result["pack"] == pack["id"] and set(result["standards"]) == {s["id"] for s in pack["standards"]}
          and installed.read_bytes() == source.read_bytes(), "pack did not load in the isolated profile")
    print("M8 pack: library.add_pack completed while ISO 4017 copy was running", flush=True)


def dialog(new, pair, originals, reference, *, exercise_failures=True):
    root = pair.parent
    dest = root / "выбор"
    dest.mkdir()
    target = dest / "pair — обновлённый"
    helper = Path(__file__).resolve().parents[1] / "fixtures" / "save-picker"
    (root / "response").write_text(str(dest), encoding="utf-8")
    b = new(file=str(pair), env={"PATH": str(helper) + os.pathsep + os.environ["PATH"],
                                "BZ_PICKER": str(root), "XDG_SESSION_DESKTOP": "gnome"})
    b.settle()

    def menu():
        b.click("brand")
        b.click("Обновить проект до актуальной версии")

    menu()
    b.click("migrate-folder", timeout=60)
    check("--directory" in (root / "args").read_text(), "expected a folder picker")
    if exercise_failures:
        b.click("migrate-back")
        b.click("migrate-cancel")
        check(not list(dest.iterdir()), "cancelled dialog created a copy")
        menu()
        b.click("migrate-folder", timeout=60)
        b.click("migrate-create")
        b.click("migrate-stop")
        b.wait_for("migrate-cancelled", timeout=90)
        check(not list(dest.iterdir()), "cancelled operation left a copy")
        b.click("migrate-retry")
        b.click("migrate-folder", timeout=60)
        saved = pair.read_bytes()
        with ZipFile(pair, "a") as archive:
            archive.comment = b"changed after analysis"
        changed = pair.read_bytes()
        b.click("migrate-create")
        b.wait_for("migrate-source-changed", timeout=90)
        check(pair.read_bytes() == changed and not list(dest.iterdir()), "stale report accepted")
        pair.write_bytes(saved)
        b.click("migrate-retry")
        b.click("migrate-folder", timeout=60)
    b.click("migrate-create")
    if pair.suffix == ".bza":
        install_during_copy(b, target)
    b.click("migrate-open", timeout=90)
    b.settle()
    check([recipe(target / p.name) for p in originals] == reference, "dialog copy diverged")
    check({d["path"] for d in b.run("app.documents")} == {str(pair), str(target / pair.name)},
          "source or copy tab missing")
    menu()
    b.click("migrate-current", timeout=60)
    print("M8 menu", pair.name, "independent copy and no-op passed, failure checks", exercise_failures, flush=True)


def migrate(new, shaft, nut, pair):
    drawing = pair.with_suffix(".bzd")
    sheet = {"id": 2, "model": 1, "name": "Спецификация", "size": "A4",
             "orientation": "portrait", "titleBlock": {"fields": {"name": "M8"}},
             "kind": "specification", "views": [], "annotations": []}
    document = {"formatVersion": 1, "nextId": 3, "models": [{"id": 1, "path": pair.name}],
                "sheets": [sheet]}
    with ZipFile(drawing, "w") as archive:
        archive.writestr("manifest.json", json.dumps({"format": "bzc", "formatVersion": 1,
                                                      "documentType": "drawing"}))
        archive.writestr("document.json", json.dumps(document))
    originals = [shaft, nut, pair, drawing]
    reference = [recipe(p) for p in originals]
    for part in (shaft, nut):
        data = recipe(part)
        thread = data["features"][-1]
        check(thread["type"] == "thread" and thread.pop("profile") == "metric60", "bad fixture")
        rewrite(part, data)

    def hashes():
        return {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in originals}

    def read_rows(path):
        reader = new(file=str(path))
        reader.settle()
        bom = reader.probe("assembly_bom")
        check(bom["specification_sheets"] == 1 and len(bom["rows"]) == 2 and
              all(row[2] == "1" for row in bom["rows"]), f"missing M8 items: {bom}")
        check(bom["models"] == [pair.name], "expected one local assembly link")
        return bom["rows"]

    before = hashes()
    source_rows = read_rows(drawing)
    b = new(file=str(shaft))
    b.settle()
    legacy_volume = b.run("part.properties")["volume_mm3"]
    b.run("doc.close", discard_changes=True)
    check(abs(legacy_volume - 219.384756) < .05 and hashes() == before,
          "ordinary open lost the original V profile")
    nut_bytes, styled = nut.read_bytes(), recipe(nut)
    body = styled["look"]["bodies"][0]
    styled["look"]["faces"].append({**body, "face": {"point": [3.325, 0, 3.4],
                                                      "normal": [-1, 0, 0], "curved": True}})
    rewrite(nut, styled)
    check("оформлен" in invoke("--project-analyze", pair, ok=False)["error"], "unsafe face style")
    nut.write_bytes(nut_bytes)
    root = pair.parent
    output = root / "Новая копия"
    rejections(shaft, pair)
    interrupt(pair)
    publication(pair, originals, reference, hashes)
    shared(pair)
    entries = set(root.iterdir())
    analysis = invoke("--project-analyze", pair)
    check(analysis["changes"] == 2 and hashes() == before and set(root.iterdir()) == entries,
          "analysis changed the source or missed a thread")
    def verify(report):
        check(len(report["files"]) == len(before) and
              {f["path"]: f["sha256"] for f in report["files"]} == {str(p): h for p, h in before.items()},
              "hash mismatch")
        expected = {(str(p), recipe(p)["features"][-1]["id"], p == shaft) for p in (shaft, nut)}
        check(len(report["operations"]) == 2 and
              {(op["path"], op["feature"], op["external"]) for op in report["operations"]} == expected,
              "incorrect operation identities")
    verify(analysis)
    check(not analysis["published"], "analysis published a copy")
    check(all(abs(part["after_mm3"] - (control.SHAFT if part["external"] else control.NUT)) < .05
              and abs(part["after_mm3"] - part["before_mm3"]) > .01
              for part in analysis["operations"]), "expected independent reference volumes")
    report = invoke("--project-migrate", pair, output)
    verify(report)
    check(report["published"] and report["changes"] == 2 and hashes() == before, "source changed during migration")
    copied = [output / p.name for p in originals]
    for src, dst in zip(originals, copied):
        with ZipFile(src) as old, ZipFile(dst) as copied_archive:
            for name in old.namelist():
                if name not in ("manifest.json", "document.json"):
                    check(old.read(name) == copied_archive.read(name), f"payload changed: {name}")
    check([recipe(p) for p in copied] == reference, "changed more than the two profiles")
    check((output / recipe(copied[3])["models"][0]["path"]).resolve() == copied[2], "broken BOM link")
    current = [p.read_bytes() for p in copied]
    again = output / "repeat"
    check(invoke("--project-migrate", copied[2], again)["changes"] == 0, "rule ran twice")
    check(current == [p.read_bytes() for p in copied] and hashes() == before and not again.exists(), "unexpected rewrite")
    dialog(new, pair, originals, reference)
    check(hashes() == before, "dialog changed originals")
    for p in originals:
        p.rename(p.with_name(p.name + ".offline"))
    check(read_rows(copied[3]) == source_rows, "drawing positions, names or quantities changed")
    print("M8 BOM with originals offline", source_rows, flush=True)
    # Change the driving extrusion dimension by one full pitch with the
    # originals offline. Reopen a separately saved edit before the pair.
    edited = output / "edited.bzc"
    b = new(file=str(copied[0]))
    b.settle()
    height = reference[0]["features"][1]["distance"]["name"]
    b.run("part.set_parameter", name=height, value=6.25)
    b.settle()
    b.run("doc.save", path=str(edited))
    b.run("doc.close", discard_changes=True)
    b = new(file=str(edited))
    b.settle()
    volume = b.run("part.properties")["volume_mm3"]
    check(abs(volume - control.SHAFT * 1.25) < .05, "edited M8 did not rebuild")
    check(recipe(edited)["features"][-1] == reference[0]["features"][-1], "thread changed during edit")
    b.run("doc.close", discard_changes=True)
    check(current == [p.read_bytes() for p in copied], "separate edit altered the migrated files")
    print("M8 legacy and edited volumes", legacy_volume, volume, flush=True)
    return copied[:3]


def headed(new, root):
    """ISO 4017 M8x20, including both closed ends of the helical cut."""
    pitch, radius = control.P, control.R
    tip = 4 - pitch
    cylinder = 20 - pitch
    # Integrate the removed section over the swept angle. The full-diameter
    # cylinder lies between the 45 degree chamfer and the head. Neither end
    # is open at half the depth of the cut. Allow for the end of the tool.
    half = pitch * (7 / 16 + 0.1 / math.sqrt(3))
    head = 13 ** 2 * math.sqrt(3) / 2 * 5.3
    chamfer = math.pi * pitch * (16 + 4 * tip + tip ** 2) / 3
    swept = (math.pi * 16 - control.SHAFT / 5) * (cylinder - 2 * half)
    expected = head + chamfer + math.pi * 16 * cylinder - swept
    aligned = -cylinder + half + 5 * pitch
    z = aligned + control.FEED
    bolt, nut, pair = root / "bolt.bzc", root / "nut.bzc", root / "pair.bza"
    b = new()
    for path, standard, length, volume in [(bolt, "iso4017", 20, expected), (nut, "iso4032", 0, control.NUT)]:
        b.run("library.make_part", standard=standard, size="M8", length=length, real_thread=True)
        b.settle()
        actual = b.run("part.properties")["volume_mm3"]
        print("headed", standard, "mm3", actual, "analytic", volume, flush=True)
        check(abs(actual - volume) < .05, "reference part volume mismatch")
        b.run("doc.save", path=str(path))
        b.run("doc.close", discard_changes=True)
    control.new_assembly(b)
    bid = b.run("assembly.place", file=str(bolt), at=[0, 0, 0])["id"]
    nid = b.run("assembly.place", file=str(nut), at=[0, 0, aligned])["id"]
    b.settle()
    check(not b.run("assembly.clashes")["clashes"], "headed reference pair interferes")
    b.run("doc.save", path=str(pair))
    b.run("doc.close", discard_changes=True)
    original = [bolt, nut, pair]
    reference = [recipe(f) for f in original]
    for f in (bolt, nut):
        data = recipe(f)
        check(data["features"][-1].pop("profile") == "metric60", "wrong source profile")
        rewrite(f, data)
    dest = root / "converted"
    # The first cached X is the 0.2.6.1 full-precision control value.
    # Only the marker may change in the output, even at sub-picometre scale.
    x = 7.505553499465673
    check(reference[0]["features"][2]["points"][1]["pos"][0] != x, "expected a distinct cached X")
    reference[0]["features"][2]["points"][1]["pos"][0] = x
    control_bolt = recipe(bolt)
    control_bolt["features"][2]["points"][1]["pos"][0] = x
    rewrite(bolt, control_bolt)
    saved = bolt.read_bytes()

    for path, value in (("constraints/0/parameter/expression", "(s) / 1.73"),
                        ("points/1/pos/0", x + .001)):
        altered = deepcopy(control_bolt)
        head_sketch = altered["features"][2]
        if path.startswith("constraints"):
            head_sketch["constraints"][0]["parameter"]["expression"] = value
        else:
            head_sketch["points"][1]["pos"][0] = value
        rewrite(bolt, altered)
        before = [hashlib.sha256(f.read_bytes()).digest() for f in original]
        for args in (("--project-analyze", pair), ("--project-migrate", pair, dest)):
            refusal = invoke(*args, ok=False)
            check(not refusal["published"] and "features/2/" + path in refusal["error"] and
                  not dest.exists() and not list(root.glob(".bz-migrate-*")) and
                  [hashlib.sha256(f.read_bytes()).digest() for f in original] == before,
                  "wrong refusal, incomplete cleanup or changed source")
    bolt.write_bytes(saved)
    hashes = [hashlib.sha256(f.read_bytes()).digest() for f in original]
    altered = recipe(bolt)
    next(v for v in altered["variables"] if v["name"] == "L")["expression"] = "21"
    rewrite(bolt, altered)
    changed = [f.read_bytes() for f in original]
    check("ISO 4017" in invoke("--project-migrate", pair, dest, ok=False)["error"] and not dest.exists(),
          "unverified bolt recipe accepted")
    check([f.read_bytes() for f in original] == changed, "rejected bolt migration modified sources")
    bolt.write_bytes(saved)
    plan = invoke("--project-analyze", pair)
    check(not plan["published"] and not dest.exists() and
          [hashlib.sha256(f.read_bytes()).digest() for f in original] == hashes, "analysis wrote to disk")
    op = next(o for o in plan["operations"] if o["external"])
    check(op["version"] == 2 and abs(op["length_mm"] - cylinder) < 1e-6 and abs(op["after_mm3"] - expected) < .05,
          "bolt length or volume changed")
    result = invoke("--project-migrate", pair, dest)
    check(result["published"] and result["changes"] == 2, "bolt not migrated")
    copied = [dest / f.name for f in original]
    check([recipe(f) for f in copied] == reference, "headed pair lost history or placement")
    check(not list(root.glob(".bz-migrate-*")) and
          [hashlib.sha256(f.read_bytes()).digest() for f in original] == hashes, "publication damaged source")
    print("ISO 4017 X roundoff preserved, rounded expression and shifted point refused, SHA verified", flush=True)
    dialog(new, pair, original, reference, exercise_failures=False)
    check([hashlib.sha256(f.read_bytes()).digest() for f in original] == hashes, "modified ISO files")
    for f in original:
        f.rename(f.with_suffix(".offline"))
    repeat = dest / "repeat"
    current = [f.read_bytes() for f in copied]
    check(invoke("--project-migrate", copied[2], repeat)["changes"] == 0 and not repeat.exists(),
          "headed bolt migrated twice")
    check([f.read_bytes() for f in copied] == current, "repeat rewrote the headed pair")
    b = new(file=str(copied[2]))
    b.settle()
    check(not b.run("assembly.clashes")["clashes"], "migrated bolt at 0 degrees")
    b.run("assembly.move", component=nid, rotate={"axis": control.Z, "angle": 90}, to=[0, 0, z])
    b.settle()
    check(not b.run("assembly.clashes")["clashes"], "migrated bolt at 90 degrees")
    bounds = [-radius, -radius, -20, radius, radius, 5.3]
    parts = [(control.NUT, [-6.5, -radius, z, 6.5, radius, z + 6.8]),
             (expected, [-radius, -6.5, -20, radius, 6.5, 5.3])]
    for ext in ("step", "stl", "3mf"):
        path = root / f"bolt-pair.{ext}"
        b.run("doc.export", path=str(path))
        if ext != "step":
            control.read_mesh(path, expected + control.NUT, bounds, parts)
    b.run("assembly.move", component=nid, to=[0, 0, aligned])
    b.settle()
    hits = b.run("assembly.clashes")["clashes"]
    check(len(hits) == 1 and set(hits[0]["components"]) == {bid, nid} and hits[0]["volume_mm3"] > 1,
          "missing interference on the headed bolt")
    b.run("doc.close", discard_changes=True)
    b, props = control.imported(new, root / "bolt-pair.step")
    check(props["bodies"] == 2, "lost headed bolt or nut")
    box = props["bounds_mm"]
    control.verify(props["volume_mm3"], box["min"] + box["max"], expected + control.NUT, bounds, .005)
    b.run("doc.close", discard_changes=True)
    check([f.read_bytes() for f in copied] == current, "export or opening rewrote the headed pair")
    print("ISO 4017 M8x20 + ISO 4032: both poses, interference, STEP/STL/3MF passed", flush=True)


def run(new):
    control.run(new, migrate)
    with TemporaryDirectory(prefix="asm-iso4017-") as folder:
        headed(new, Path(folder))
