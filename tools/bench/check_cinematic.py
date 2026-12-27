"""Manual desktop regression. Requires BZ_UI_PROBE, a dedicated test display and Pillow.

Run with BZ_BIN set as for tools/bench/run.py. Pass a new output directory.
Use an isolated portable test copy with MikeView loaded, or --without-module
to verify the standalone host only exposes its ordinary photo tool.
The scene is synthetic. No existing document or configured save directory is used.
"""

import argparse
import base64
from io import BytesIO
from pathlib import Path
import time

from PIL import Image
from bench import Bench


def scene(b):
    b.run("app.new_part")

    def box(width, height, bottom, thickness, operation="new_body"):
        plane = "XY"
        if bottom:
            plane = str(b.run("work.plane", method="offset", plane="XY", offset=bottom)["id"])
        sketch = b.run("sketch.create", plane=plane)["id"]
        b.run("sketch.add", sketch=sketch, items=[dict(type="rectangle", center=[0, 0], width=width,
                                                     height=height, dimensions=False)])
        b.run("feature.extrude", sketch=sketch, distance=thickness, operation=operation)

    box(96, 64, 0, 40)
    box(92, 60, 2, 36, "cut")
    shell, = b.run("part.tree")["bodies"]
    box(40, 24, 10, 20)
    insert, = [x for x in b.run("part.tree")["bodies"] if x["id"] != shell["id"]]
    b.run("part.set_appearance", body=insert["id"], color="#DC411C", finish="matte")
    b.run("part.set_appearance", body=shell["id"], color="#E6F0F847", finish="glass")
    assert abs(b.run("part.properties")["volume_mm3"] - 66240) < .01
    b.run("view.set", view="iso")
    b.settle()


def snapshot(b):
    state = b.state()
    return (state["modified"], state["can_undo"], state["can_redo"], b.run("view.set")["camera"],
            b.run("part.tree"), b.run("appearance.list"), b.run("part.properties"))


def verify(b, output, without_module=False):
    scene(b)
    before = snapshot(b)
    data = b.run("view.render", look="cinematic", width=960, height=540, floor=False,
                 edges=False, background="transparent")
    with Image.open(BytesIO(base64.b64decode(data["image_png_base64"], validate=True))) as frame:
        assert frame.size == (960, 540) and frame.mode == "RGBA"
        r, g, blue, alpha = frame.getpixel((480, 270))
        assert alpha >= 250 and r - max(g, blue) >= 22
        # The work planes extend outside the housing. Only the model belongs in the PNG.
        assert frame.getpixel((150, 313))[3] <= 2
        r, g, blue, alpha = frame.getpixel((300, 270))
        assert 8 <= alpha <= 245 and min(r, g, blue) < 250

    b.click("View" if b.find("View") else "Вид")
    assert b.find("view.render")
    if without_module:
        assert not b.find("view.cinematic")
        b.click("view.render")
        assert b.wait_for("photo-save") and not b.state()["popup_open"]
        b.key("Escape")
        b.settle()
        assert not b.state().get("operation") and snapshot(b) == before
        return
    assert b.find("view.cinematic"), "expected the MikeView Preview action on this test host"
    b.click("view.cinematic")
    assert b.wait_for("photo-save") and not b.state()["popup_open"]
    for label, size in [(None, (721, 1281)), ("FHD 1920×1080", (1920, 1080)), ("QHD 2560×1440", (2560, 1440)),
                        ("4K 3840×2160", (3840, 2160)), ("8K 7680×4320", (7680, 4320))]:
        if label:
            b.click(label)
        assert not output.exists()
        b.click("photo-save")
        deadline = time.monotonic() + 120
        while not output.exists() or not output.read_bytes().endswith(bytes.fromhex("49454e44ae426082")):
            if time.monotonic() > deadline:
                raise AssertionError((size, b.state()))
            time.sleep(.1)
        with Image.open(output) as frame:
            frame.load()
            assert frame.format == "PNG" and frame.size == size and frame.mode == "RGBA"
            assert frame.getpixel((0, 0))[3] <= 2
            assert frame.getpixel((size[0] // 2, size[1] // 2))[3] >= 250
        output.rename(output.with_name(f"{size[0]}x{size[1]}.png"))
        print("PASS", size, flush=True)
    b.key("Escape")
    b.settle()
    assert not b.state().get("operation") and snapshot(b) == before


def run(work, bench=Bench, without_module=False):
    work.mkdir(parents=True, exist_ok=False)
    output = work / "capture.png"
    with bench(work=str(work / "bench"), settings=dict(cinematicSize=4, cinematicWidth=721, cinematicHeight=1281,
               cinematicFloor=False, cinematicEdges=False, cinematicBackground=2), env={"BZ_PHOTO_FILE": str(output)}) as b:
        verify(b, output, without_module)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("work", type=Path)
    parser.add_argument("--without-module", action="store_true")
    args = parser.parse_args()
    run(args.work.resolve(), without_module=args.without_module)
