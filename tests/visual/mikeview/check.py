# SPDX-License-Identifier: MPL-2.0
"""Check exact CAD quantities and independent screen regions from host PNGs."""
import base64
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys

out = Path(sys.argv[1])
scene = json.loads((out / "scene.json").read_text())
geometry = scene["geometry"]
properties = geometry["properties"]
expected = (84 * 60 - 2 * math.pi * 5**2) * 2 + (84 * 60 - 78 * 54) * 10 + 31 * 22 * 7
if properties["bodies"] != 2 or not math.isclose(properties["volume_mm3"], expected, abs_tol=0.01):
    raise AssertionError(f"exact synthetic CAD volume/body count: {properties!r}")
if len(geometry["tree"]["features"]) != 6:
    raise AssertionError("fixture did not build all six features")
faces = geometry["faces"]
holes = [face for face in faces if face.get("hole") and face.get("radius") == 5]
if len(holes) != 2:
    raise AssertionError("expected two exact radius-5 bore faces")

images = {}
width, height = 480, 360
for name in scene["timings"]:
    payload = out / (name + ".json")
    frame = json.loads(payload.read_text())
    if (frame["width"], frame["height"]) != (width, height):
        raise AssertionError(f"wrong image size for {name}")
    png = out / (name + ".png")
    png.write_bytes(base64.b64decode(frame["image_png_base64"], validate=True))
    images[name] = subprocess.check_output(["convert", str(png), "-depth", "8", "rgba:-"])
    payload.unlink()
    if len(images[name]) != width * height * 4:
        raise AssertionError(f"wrong decoded pixel count for {name}")


if scene.get("legacy_ignored_look"):
    print(f"MikeView legacy control passed: {scene['module_error']}; ordinary PNG unchanged")
    sys.exit(0)


def pixel(image, x, y):
    offset = 4 * (y * width + x)
    return images[image][offset:offset + 4]


def region(image, x, y):
    return [pixel(image, a, b) for b in range(y - 2, y + 3) for a in range(x - 2, x + 3)]


mask = images["mask-front"]
section = [i for i in range(width * height) if mask[4 * i + 3] > 45]
if not section:
    raise AssertionError("empty model alpha mask")
left, right = min(i % width for i in section), max(i % width for i in section)
top, bottom = min(i // width for i in section), max(i // width for i in section)
if right - left < 150 or bottom - top < 95:
    raise AssertionError(f"fixture is too small: {(left, right, top, bottom)}")


def project(x, y):
    return round(left + (x + 42) / 84 * (right - left)), round(top + (30 - y) / 60 * (bottom - top))


def difference(a, b):
    return sum(abs(x - y) for x, y in zip(a[:3], b[:3]))


rows = {}
for background in ("dark", "light"):
    lite, studio = (f"{profile}-front-{background}" for profile in ("lite", "studio"))
    for name in (lite, studio):
        for x in (-23, 23):
            hx, hy = project(x, 8)
            clear = pixel(name, max(0, left - 12), hy)
            if statistics.median(difference(p, clear) for p in region(name, hx, hy)) > 12:
                raise AssertionError(f"{name}: blocked bore at x={x}")
        hx, _ = project(23, 8)
        _, edge_y = project(23, 13)
        wall_y = edge_y - max(4, round((bottom - top) / 30))
        clear = pixel(name, max(0, left - 12), wall_y)
        if statistics.median(difference(p, clear) for p in region(name, hx, wall_y)) < 13:
            raise AssertionError(f"{name}: no readable wall beside the bore")
        cx, cy = project(0, -5)
        if statistics.median(int(p[0]) - int(p[2]) for p in region(name, cx, cy)) < 12:
            raise AssertionError(f"{name}: matte red insert not distinguishable behind the wall")
    changed = sum(
        difference(images[lite][4*i:4*i+3], images[studio][4*i:4*i+3]) >= 15
        for i in section
    )
    if changed < 0.08 * len(section):
        raise AssertionError(f"{background}: looks differ on only {changed}/{len(section)} model pixels")
    rows[background] = {"changed_model_pixels": changed, "mask_pixels": len(section)}

stock, studio = images["stock-front-dark"], images["studio-front-dark"]
changed_from_stock = sum(difference(stock[4*i:4*i+3], studio[4*i:4*i+3]) >= 12 for i in section)
wall = project(0, 20)
wall_deltas = [difference(a, b) for a, b in zip(region("stock-front-dark", *wall), region("studio-front-dark", *wall))]
if changed_from_stock < 0.08 * len(section) or statistics.median(wall_deltas) < 12:
    raise AssertionError(f"studio lighting did not change the stock glass pixels: {changed_from_stock}/{len(section)}, wall {wall_deltas}")
rows["stock_control"] = {"changed_model_pixels": changed_from_stock, "mask_pixels": len(section)}

if "oblique_camera" in scene:
    stock_iso, studio_iso = images["stock-iso-dark"], images["studio-iso-dark"]
    changed_iso = sum(difference(stock_iso[i:i+3], studio_iso[i:i+3]) >= 12 for i in range(0, len(stock_iso), 4))
    if changed_iso < 0.02 * width * height:
        raise AssertionError(f"oblique studio looks unchanged on all but {changed_iso} pixels")
    rows["oblique_stock_control"] = {"changed_pixels": changed_iso}

    matte = "matte-front-dark"
    mx, my = project(0, -5)
    matte_center = region(matte, mx, my)
    if statistics.median(int(p[2]) - int(p[0]) for p in matte_center) < 12:
        raise AssertionError("expected visible opaque blue cover over the red insert")
    hx, hy = project(23, 8)
    clear = pixel(matte, max(0, left - 12), hy)
    if statistics.median(difference(p, clear) for p in region(matte, hx, hy)) > 12:
        raise AssertionError("opaque control lost the bore")

for sample in scene["timings"].values():
    sample["capture_median_ms"] = statistics.median(sample["capture_ms"])
    sample["resident_median_kib"] = statistics.median(sample["resident_rss_kib"])
scene["pixels"] = rows
renderer = next((line.split("Graphics: ", 1)[1] for line in (out / "app.log").read_text().splitlines()
                 if "Graphics: " in line), "")
if not any(name in renderer.lower() for name in ("llvmpipe", "softpipe", "swrast")):
    raise AssertionError(f"unidentified software renderer: {renderer!r}")
scene["renderer"] = renderer
scene["scope"] = ("Software OpenGL. Times include capture and PNG encoding. "
                  "RSS is sampled process memory with reusable buffers, and peak RSS is cumulative.")
(out / "scene.json").write_text(json.dumps(scene, indent=2) + "\n")
coverage = "front and oblique" if "oblique_camera" in scene else "front checkpoint only"
print(f"MikeView PNG and geometry checks passed on {renderer} ({coverage}): {rows}")
for name in ("lite-front-dark", "studio-front-dark"):
    sample = scene["timings"][name]
    print(f"{name}: {sample['capture_median_ms']:.2f} ms, "
          f"resident {sample['resident_median_kib']} KiB, peak {sample['process_peak_rss_kib']} KiB")
