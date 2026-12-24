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


def word(bench, image, token):
    png = bench.shot_png(image)
    shutil.copyfile(png, proof / f"{image}.png")
    readback = subprocess.check_output(["tesseract", str(png), "stdout", "-l", "eng", "--psm", "11", "tsv"], text=True)
    (proof / f"{image}.tsv").write_text(readback)
    boxes = [row for row in csv.DictReader(readback.splitlines(), delimiter="\t")
             if row.get("text", "").strip().casefold() == token.casefold()]
    if len(boxes) != 1:
        raise AssertionError(f"expected one visible {token!r} in {image}, got {len(boxes)}")
    box = boxes[0]
    return tuple(int(box[key]) for key in ("left", "top", "width", "height"))


def catalog(bench):
    return {entry["name"] for entry in bench.run("commands.list")}


def model(bench):
    return {"properties": bench.run("part.properties"), "tree": bench.run("part.tree"),
            "faces": bench.run("part.faces")["faces"], "appearances": bench.run("appearance.list")["document"]}


def disable(bench):
    bench.key("ctrl+k")
    bench.type("Settings")
    bench.key("Return")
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
            for view, style, look in (("iso", "shaded_with_edges", "cinematic"),
                                      ("top", "wireframe", "glass_lite"),
                                      ("iso", "shaded_with_edges", "glass_lite"),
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
finally:
    if bench.log.exists():
        shutil.copyfile(bench.log, proof / "app.log")
