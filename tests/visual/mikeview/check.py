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

for sample in scene["timings"].values():
    sample["capture_median_ms"] = statistics.median(sample["capture_ms"])
scene["pixels"] = rows
scene["scope"] = "Software OpenGL; elapsed host capture plus PNG encode. RSS is process high-water, not GPU memory."
(out / "scene.json").write_text(json.dumps(scene, indent=2) + "\n")
print(f"MikeView PNG and geometry checks passed: {rows}")
