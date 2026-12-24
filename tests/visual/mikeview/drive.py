# SPDX-License-Identifier: MPL-2.0
"""Exercise the installed probe and the ordinary module toggle on one host."""
import base64
import csv
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
from zipfile import ZIP_DEFLATED, ZipFile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "bench"))
from bench import Bench

program, folder, work, expected = sys.argv[1:]
proof = Path(folder)
command = "mikeview.probe.capture"
capture = {"width": 480, "height": 360, "background": "dark", "floor": False, "edges": False}


def save_png(name, frame):
    (proof / f"{name}.png").write_bytes(base64.b64decode(frame["image_png_base64"], validate=True))


def wait_for_probe(bench):
    deadline = time.monotonic() + 45
    while time.monotonic() < deadline:
        failed = proof / "failed.json"
        done = proof / "passed.json"
        if failed.exists() and failed.stat().st_size:
            raise AssertionError(failed.read_text())
        if done.exists() and done.stat().st_size:
            return json.loads(done.read_text())
        bench.state()
        time.sleep(0.10)
    raise AssertionError("the installed module did not complete its fixture")


def word(bench, image, token, min_y=0):
    png = bench.shot_png(image)
    shutil.copyfile(png, proof / f"{image}.png")
    readback = subprocess.check_output(["tesseract", str(png), "stdout", "-l", "eng", "--psm", "11", "tsv"], text=True)
    (proof / f"{image}.tsv").write_text(readback)
    boxes = [row for row in csv.DictReader(readback.splitlines(), delimiter="\t")
             if row.get("text", "").strip().casefold() == token.casefold() and int(row["top"]) >= min_y]
    if len(boxes) != 1:
        raise AssertionError(f"expected one visible {token!r} in {image}, got {len(boxes)}")
    box = boxes[0]
    return tuple(int(box[key]) for key in ("left", "top", "width", "height"))


def catalog(bench):
    return {entry["name"] for entry in bench.run("commands.list")}


def model(bench):
    return {"properties": bench.run("part.properties"), "tree": bench.run("part.tree"),
            "faces": bench.run("part.faces")["faces"], "appearances": bench.run("appearance.list")["document"]}


def assembly_model(bench, ids):
    return {"components": bench.run("assembly.components")["components"],
            "faces": [bench.run("assembly.faces", component=i, limit=0) for i in ids]}


def assembly_probe(bench):
    part, plain, override = (Path(work) / f"{name}.bzc" for name in ("plate", "assembly-plain", "assembly-override"))
    bench.run("app.new_part")
    sketch = bench.run("sketch.create", plane="XY")["id"]
    bench.run("sketch.add", sketch=sketch, items=[
        {"type": "rectangle", "center": [0, 0], "width": 24, "height": 18, "dimensions": False}])
    bench.run("feature.extrude", sketch=sketch, operation="new_body", distance=5)
    bench.run("part.set_appearance", appearance="std.plastic.red")
    bench.settle()
    bench.run("doc.save", path=str(part))
    bench.run("doc.close", discard_changes=True)
    bench.run("assembly.new")
    ids = [bench.run("assembly.place", file=str(part), at=[x, 0, 0], grounded=True)["id"] for x in (-18, 18)]
    bench.run("doc.save", path=str(plain))
    geometry = assembly_model(bench, ids)
    if len(set(ids)) != 2 or any(len(c["faces"]) != 6 for c in geometry["faces"]):
        raise AssertionError("assembly fixture does not have two separate solid instances")
    bench.run("doc.close", discard_changes=True)
    with ZipFile(plain) as original, ZipFile(override, "w", ZIP_DEFLATED) as patched:
        for entry in original.namelist():
            data = original.read(entry)
            if entry == "document.json":
                assembly = json.loads(data)
                # No SDK command edits instance overrides. Set just this
                # appearance in the generated fixture's documented archive.
                assembly["look"] = {
                    "appearances": [{"id": "std.pc.clear", "name": "Clear polycarbonate", "face": "#E6F0F847",
                                     "edges": "#7D8C99", "finish": "glass"}],
                    "bodies": [{"body": ids[0], "appearance": "std.pc.clear"}], "faces": []}
                data = json.dumps(assembly).encode()
            patched.writestr(entry, data)

    options = {**capture, "background": "transparent"}
    frames = {}
    cameras = []
    viewport_red = {}
    for label, file in (("assembly-plain", plain), ("assembly-override", override)):
        bench.run("app.open", path=str(file))
        cameras.append(bench.run("view.set", view="top", style="shaded_with_edges")["camera"])
        state = bench.settle()
        screenshot = proof / f"{label}-viewport.png"
        shutil.copyfile(bench.shot_png(f"{label}-viewport"), screenshot)
        window_width, window_height = map(int, state["display"])
        # Packaged CI builds expose display size but omit ImGui item hooks.
        # Use the stock desktop layout at the fixture's fixed 100% scale.
        fallback_scene = (344, 178, window_width, window_height - 60)
        left, top, right, bottom = map(int, state.get("scene", fallback_scene))
        width, height = right - left, bottom - top
        counts = []
        for x in (left + width // 8, left + width // 2):
            area = f"{3 * width // 8}x{height // 2}+{x}+{top + height // 4}"
            pixels = subprocess.check_output(["convert", str(screenshot), "-crop", area, "-depth", "8", "rgb:-"])
            counts.append(sum(r > 70 and r > 1.4 * max(g, b) for r, g, b in zip(pixels[::3], pixels[1::3], pixels[2::3])))
        viewport_red[label] = counts
        bench.run("view.set", style="wireframe")
        bench.settle()
        frames[label] = bench.run("view.render", **options)
        save_png(label, frames[label])
        if assembly_model(bench, ids) != geometry or bench.run("view.set")["camera"] != cameras[-1]:
            raise AssertionError(f"assembly capture changed CAD ids, geometry or camera: {label}")
    if cameras[0] != cameras[1]:
        raise AssertionError("assembly control changed the camera")
    baseline = viewport_red["assembly-plain"]
    overridden = viewport_red["assembly-override"]
    with (proof / "assembly.json").open("w") as report:
        json.dump({"camera": cameras[0], "geometry": geometry, "viewport_red_pixels": viewport_red,
                   "stock_override_pixel_identical": frames["assembly-plain"] == frames["assembly-override"]}, report, indent=2)
    if min(baseline) < 200 or overridden[0] > 0.3 * baseline[0] or overridden[1] < 0.7 * baseline[1]:
        raise AssertionError(f"viewport did not show the two different instance looks: {viewport_red}")
    print(f"MikeView assembly stock reflects instance override: {frames['assembly-plain'] != frames['assembly-override']}")
    return ids, geometry, options


def disable(bench):
    bench.key("ctrl+k")
    bench.type("Settings")
    # The packaged command search can consume Return in its text field.
    # Select the visible command row below the header with a real click.
    x, y, w, h = word(bench, "settings-search", "Settings", min_y=36)
    bench.click_at(x + w // 2, y + h // 2)
    x, y, w, h = word(bench, "settings", "Modules")
    bench.click_at(x + w // 2, y + h // 2)
    x, y, _, h = word(bench, "module-on", "MikeView")
    # The standard module row puts a 20 px checkbox directly before its label.
    bench.click_at(x - 14, y + h // 2)
    bench.shot_png("module-off")
    shutil.copyfile(bench.shots / "module-off.png", proof / "module-off.png")
    bench.key("Escape")
    if command in catalog(bench) or not (proof / "unloaded.txt").is_file():
        raise AssertionError("module command was not unregistered by the UI toggle")
    config = json.loads((bench.home / ".config" / "breezecad" / "modules.json").read_text())
    if "mikeview-ci" not in config.get("off", []) or "mikeview-ci" in config.get("on", []):
        raise AssertionError(f"unexpected persisted module choice: {config}")


bench = Bench(binary=program, display=os.environ["DISPLAY"], work=work,
              settings={"language": "en", "theme": "light", "uiScale": 1.0, "graphics": 0, "liveView": False},
              env={"BZ_MIKEVIEW_PROBE_OUTPUT": str(proof)}, lang="en", size=(1280, 900))
try:
    with bench:
        result = wait_for_probe(bench)
        if result["profiles"] != (expected == "bridge") or command not in catalog(bench):
            raise AssertionError(f"unexpected host capability or missing installed probe: {result}")
        before = json.loads((proof / "scene.json").read_text())["geometry"]
        transitions = {}
        if expected == "legacy":
            refused = bench.try_run(command, look="cinematic", **capture)
            if "MikeView bridge required" not in refused.get("error", ""):
                raise AssertionError(f"legacy module did not refuse Cinematic: {refused.keys()}")
        else:
            # Repeat real viewport style changes and camera moves between
            # calls instead of reusing a prior PNG response.
            for view, style, look in (("iso", "shaded", "cinematic"),
                                      ("top", "wireframe", "glass_lite"),
                                      ("iso", "shaded", "glass_lite"),
                                      ("top", "wireframe", "cinematic")):
                camera = bench.run("view.set", view=view, style=style)["camera"]
                bench.settle()
                image = bench.run(command, look=look, **capture)
                if (image["width"], image["height"]) != (480, 360) or bench.run("view.set")["camera"] != camera:
                    raise AssertionError(f"profile changed camera or frame size: {view}/{style}/{look}")
                name = f"transition-{view}-{look}"
                save_png(name, image)
                transitions[f"{view}/{look}"] = camera
            for view in ("iso", "top"):
                if transitions[f"{view}/glass_lite"] != transitions[f"{view}/cinematic"]:
                    raise AssertionError(f"transition controls changed camera: {view}")
                lite, studio = (subprocess.check_output(["convert", str(proof / f"transition-{view}-{look}.png"),
                                                          "-depth", "8", "rgb:-"])
                                for look in ("glass_lite", "cinematic"))
                if lite == studio:
                    raise AssertionError(f"camera/style replay returned identical profile pixels: {view}")
        if model(bench) != before:
            raise AssertionError("profile replay changed the document")
        camera = bench.run("view.set")["camera"]
        stock = bench.run("view.render", **capture)
        disable(bench)
        if model(bench) != before or bench.run("view.set")["camera"] != camera:
            raise AssertionError("disabling the probe changed the document or camera")
        after = bench.run("view.render", **capture)
        if stock != after:
            raise AssertionError("ordinary capture changed after unloading the probe")
        save_png("stock-before-disable", stock)
        save_png("stock-after-disable", after)
        if bench.problems():
            raise AssertionError(bench.problems())
        (proof / "lifecycle.json").write_text(json.dumps({**result, "unloaded": True,
                                                        "stock_identical_after_disable": True, "transitions": transitions},
                                                        indent=2) + "\n")
        print(f"MikeView {expected} lifecycle passed on {result['host_version']}: UI disable, command removed, stock PNG identical")
        if expected == "bridge":
            assembly_probe(bench)
            if bench.problems():
                raise AssertionError(bench.problems())
finally:
    if bench.log.exists():
        shutil.copyfile(bench.log, proof / "app.log")
