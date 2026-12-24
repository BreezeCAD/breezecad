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


def assembly_fixture(source, target, look, picture=None):
    with ZipFile(source) as original, ZipFile(target, "w", ZIP_DEFLATED) as fixture:
        for entry in original.namelist():
            data = original.read(entry)
            if entry == "document.json":
                assembly = json.loads(data)
                assembly["look"] = look
                data = json.dumps(assembly).encode()
            fixture.writestr(entry, data)
        if picture:
            fixture.write(picture, "pictures/stripes.png")


def assembly_probe(bench):
    part, plain, solid, textured = (Path(work) / f"{name}.bzc" for name in
                                     ("plate", "assembly-plain", "assembly-override", "assembly-textured"))
    bench.run("app.new_part")
    sketch = bench.run("sketch.create", plane="XY")["id"]
    bench.run("sketch.add", sketch=sketch, items=[
        {"type": "rectangle", "center": [0, 0], "width": 34, "height": 18, "dimensions": False}])
    bench.run("feature.extrude", sketch=sketch, operation="new_body", distance=5)
    bench.run("part.set_appearance", appearance="std.plastic.red")
    bench.run("doc.save", path=str(part))
    bench.run("doc.close", discard_changes=True)
    bench.run("assembly.new")
    ids = [bench.run("assembly.place", file=str(part), at=point, grounded=True)["id"]
           for point in ([-13, 0, 7], [13, 0, 0])]
    bench.run("doc.save", path=str(plain))
    geometry = assembly_model(bench, ids)
    if len(set(ids)) != 2 or any(len(c["faces"]) != 6 for c in geometry["faces"]):
        raise AssertionError("assembly fixture does not have two separate solid instances")
    bench.run("doc.close", discard_changes=True)

    # The two plates overlap by 8 mm in the top view. The glass plate sits
    # higher so the opaque plate is visible both through it and beside it.
    glass = {"id": "std.pc.clear", "name": "Clear polycarbonate", "face": "#E6F0F847",
             "edges": "#7D8C99", "finish": "glass"}
    look = {"appearances": [glass], "bodies": [{"body": ids[0], "appearance": glass["id"]}], "faces": []}
    assembly_fixture(plain, solid, look)
    picture = Path(work) / "stripes.png"
    subprocess.run(["convert", "-size", "12x12", "xc:#FFD629", "-fill", "#162EC7",
                    "-draw", "rectangle 6,0 11,11", "PNG24:" + str(picture)], check=True)
    stripes = {"id": "test.stripes", "name": "Synthetic stripes", "face": "#FFFFFF", "edges": "#333333",
               "finish": "matte", "picture": picture.name, "pictureSize": 10}
    top = next(face for face in geometry["faces"][1]["faces"] if face["normal"][2] > 0.99)
    px, py, pz = top["point"]
    face_ref = {"point": [px - 13, py, pz], "normal": top["normal"]}
    assembly_fixture(plain, textured, {**look, "appearances": [glass, stripes],
                     "faces": [{"body": ids[1], "face": face_ref, "appearance": stripes["id"]}]}, picture)

    options = {**capture, "width": 960, "height": 540, "background": "transparent"}
    profiles = ("default", "glass_lite", "cinematic")
    cameras, images, viewport_red = {}, {}, {}
    for label, file in (("plain", plain), ("override", solid), ("textured", textured)):
        bench.run("app.open", path=str(file))
        cameras[label] = bench.run("view.set", view="top", style="shaded_with_edges")["camera"]
        state = bench.settle()
        screenshot = proof / f"assembly-{label}-viewport.png"
        shutil.copyfile(bench.shot_png(f"assembly-{label}-viewport"), screenshot)
        window_width, window_height = map(int, state["display"])
        fallback_scene = (344, 178, window_width, window_height - 60)
        left, top, right, bottom = map(int, state.get("scene", fallback_scene))
        width, height = right - left, bottom - top
        counts = []
        for x in (left + width // 8, left + 9 * width // 16):
            area = f"{5 * width // 16}x{height // 2}+{x}+{top + height // 4}"
            pixels = subprocess.check_output(["convert", str(screenshot), "-crop", area, "-depth", "8", "rgb:-"])
            counts.append(sum(red(r, g, b) for r, g, b in zip(pixels[::3], pixels[1::3], pixels[2::3])))
        viewport_red[label] = counts

        docs = bench.run("app.documents")
        frames = {}
        for profile in (profiles[:1] if label == "plain" else profiles):
            frame = (bench.run("view.render", **options) if profile == "default"
                     else bench.run(command, look=profile, **options))
            if (frame["width"], frame["height"]) != (960, 540):
                raise AssertionError(f"wrong assembly capture size: {label}/{profile}")
            frames[profile] = frame
            name = f"assembly-{label}-{profile}"
            save_png(name, frame)
            images[label, profile] = subprocess.check_output(["convert", str(proof / f"{name}.png"),
                                                              "-depth", "8", "rgba:-"])
        if bench.run("view.render", **options) != frames["default"]:
            raise AssertionError(f"ordinary capture changed after profile use: {label}")
        if (assembly_model(bench, ids) != geometry or bench.run("view.set")["camera"] != cameras[label]
                or bench.run("app.documents") != docs):
            raise AssertionError(f"assembly capture changed CAD ids, geometry, camera or dirty state: {label}")
        if label == "override":
            bench.run("assembly.ground", component=ids[1], grounded=False)
            undo = bench.run("doc.undo")
            bench.settle()
            before = bench.run("app.documents")
            if not undo["can_redo"] or not any(doc["active"] and doc["modified"] for doc in before):
                raise AssertionError("assembly fixture needs a dirty document with a redo step")
            bench.run(command, look="cinematic", **options)
            if bench.run("app.documents") != before or bench.run("doc.redo")["redone"] != undo["undone"]:
                raise AssertionError("Cinematic changed assembly dirty state or redo")
            if bench.run("doc.undo")["undone"] != undo["undone"]:
                raise AssertionError("Cinematic changed assembly undo")
        bench.run("doc.close", discard_changes=True)

    if any(camera != cameras["plain"] for camera in cameras.values()):
        raise AssertionError("assembly control changed the camera")
    baseline, override = viewport_red["plain"], viewport_red["override"]
    if min(baseline) < 200 or override[0] > 0.3 * baseline[0] or override[1] < 0.7 * baseline[1]:
        raise AssertionError(f"viewport did not show the two different instance looks: {viewport_red}")
    check_assembly_pixels(images, profiles, cameras["plain"], geometry, viewport_red)


def red(r, g, b):
    return r > 55 and r > 1.4 * max(g, b)


def check_assembly_pixels(images, profiles, camera, geometry, viewport_red):
    width, height = 960, 540
    control = images["plain", "default"]
    center_row = 4 * width * (height // 2)
    span = [x for x in range(width) if control[center_row + 4*x + 3] > 200]
    if len(span) < 150:
        raise AssertionError(f"assembly control does not fill the capture: {len(span)} px")

    def region(image, x0, x1, y_radius):
        left, right = span[0], span[-1]
        first, last = (round(left + (x + 30) / 60 * (right - left)) for x in (x0, x1))
        radius = round(y_radius * (right - left) / 60)
        for y in range(height // 2 - radius, height // 2 + radius):
            for x in range(first, last):
                offset = 4 * (y * width + x)
                yield image[offset:offset+4]

    rows, failures = {}, []
    for profile in profiles:
        solid, textured = images["override", profile], images["textured", profile]
        glass = list(region(solid, -21, -15, 2))
        overlap = list(region(solid, -2, 2, 2))
        opaque = list(region(solid, 15, 21, 2))
        pattern = list(region(textured, 7, 27, 6))
        stats = {"translucent": sum(30 < a < 230 for r, g, b, a in glass) / len(glass),
                 "behind_glass_red": sum(r > 1.15 * max(g, b) and a > 235 for r, g, b, a in overlap) / len(overlap),
                 "opaque_red": sum(red(r, g, b) and a > 235 for r, g, b, a in opaque) / len(opaque),
                 "yellow_stripes": sum(min(r, g) > 1.5 * b and a > 235 for r, g, b, a in pattern) / len(pattern),
                 "blue_stripes": sum(b > 1.4 * max(r, g) and a > 235 for r, g, b, a in pattern) / len(pattern)}
        rows[profile] = stats
        for key, threshold in (("translucent", 0.8), ("behind_glass_red", 0.6), ("opaque_red", 0.8),
                               ("yellow_stripes", 0.1), ("blue_stripes", 0.1)):
            if stats[key] < threshold:
                failures.append(f"{profile}/{key}: {stats[key]:.2f} < {threshold}")
    (proof / "assembly.json").write_text(json.dumps({"camera": camera, "geometry": geometry,
                                                     "viewport_red_pixels": viewport_red, "capture": rows}, indent=2) + "\n")
    if failures:
        raise AssertionError("assembly materials lost in view.render: " + ", ".join(failures))
    print(f"MikeView assembly instance glass, opaque base color and face picture passed: {rows}")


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
        if expected == "bridge":
            part_index = next(doc["index"] for doc in bench.run("app.documents") if doc["active"])
            assembly_probe(bench)
            bench.run("app.activate", index=part_index)
            bench.settle()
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
