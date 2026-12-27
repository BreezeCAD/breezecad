"""Manual desktop test for Glass Lite / Studio with a texture on glass.

Run against a dedicated UI probe build with Pillow. The output directory must
be new. Only synthetic part and assembly files are created.
"""
import base64
from io import BytesIO
import json
from pathlib import Path
from statistics import median
import sys
from zipfile import ZipFile, ZIP_DEFLATED

from PIL import Image

from bench import Bench


def fixture(b, work):
    plate, pair = work / "plate.bzc", work / "pair.bzc"
    b.run("app.new_part")
    sketch = b.run("sketch.create", plane="XY")["id"]
    b.run("sketch.add", sketch=sketch, items=[dict(type="rectangle", center=[0, 0], width=34,
                                                 height=18, dimensions=False)])
    b.run("feature.extrude", sketch=sketch, distance=5, operation="new_body")
    b.run("part.set_appearance", color="#DC411C", finish="matte")
    b.run("doc.save", path=str(plate))
    b.run("assembly.new")
    for pos in ([-13, 0, 7], [13, 0, 0]):
        right = b.run("assembly.place", file=str(plate), at=pos, grounded=True)["id"]
    b.settle()
    top, = [f for f in b.run("assembly.faces", component=right, limit=0)["faces"] if f["normal"][2] > .99]
    assert abs(top["point"][2] - 5) < .001
    b.run("doc.save", path=str(pair))
    glass = dict(id="qa.pc", name="Glass", face="#E6F0F847", edges="#7D8C99", finish="glass")
    # Construct the test variants from the just-created assembly. The script
    # API has no command for assigning custom image bytes to a component face.
    for kind in ("plain", "rgb", "rgba"):
        look = dict(appearances=[glass], bodies=[dict(body=right, appearance=glass["id"])], faces=[])
        with ZipFile(pair) as src, ZipFile(work / (kind + ".bzc"), "x", ZIP_DEFLATED) as dst:
            if kind != "plain":
                tex = Image.new("RGBA", (128, 128))
                for i, coverage in enumerate((255, 255, 96, 0)):
                    color = (255, 214, 41) if i % 2 == 0 else (22, 46, 199)
                    tex.paste((*color, coverage if kind == "rgba" else 255), (32*i, 0, 32*i+32, 128))
                data = BytesIO()
                tex.save(data, "PNG")
                name = kind + ".png"
                dst.writestr("pictures/" + name, data.getvalue())
                look["appearances"].append(dict(id="qa.bands", name="Bands", face="#FFFFFF", edges="#333333",
                                                finish="matte", picture=name, pictureSize=10))
                look["faces"].append(dict(body=right, appearance="qa.bands",
                                          face=dict(point=[0, 0, 5], normal=top["normal"])))
            for name in src.namelist():
                payload = src.read(name)
                if name == "document.json":
                    obj = json.loads(payload)
                    obj["look"] = look
                    payload = json.dumps(obj).encode()
                dst.writestr(name, payload)


def verify(plain, rgb, rgba):
    # Inside the right instance, away from the overlap and silhouettes.
    glass = [plain.getpixel((x, 270)) for x in range(590, 815)]
    assert all(20 < p[3] < 225 for p in glass)
    clear = partial = 0
    opaque = []
    for x, base in enumerate(glass, 590):
        decal, control = rgba.getpixel((x, 270)), rgb.getpixel((x, 270))
        assert control[3] == 255
        if max(abs(a-b) for a, b in zip(base, decal)) <= 3:
            clear += 1
        elif decal[3] == 255:
            opaque.append(max(abs(a-b) for a, b in zip(control, decal)))
        elif abs(decal[3] - (96 + base[3] * (1 - 96/255))) < 4:
            partial += 1
    assert clear > 0.12 * len(glass) and partial > 0.1 * len(glass)
    assert len(opaque) > 0.3 * len(glass) and median(opaque) <= 3
    assert plain.crop((140, 210, 345, 330)).tobytes() == rgba.crop((140, 210, 345, 330)).tobytes()
    print("clear, partial, opaque, median opaque difference", clear, partial, len(opaque), median(opaque))


def run(work, bench=Bench):
    work.mkdir(parents=True, exist_ok=False)
    with bench(work=str(work / "make")) as b:
        fixture(b, work)
    with bench(work=str(work / "render")) as b:
        for kind in ("plain", "rgb", "rgba"):
            b.run("app.open", path=str(work / (kind + ".bzc")))
            b.run("view.set", view="top")
            b.settle()
            for look in ("glass_lite", "cinematic"):
                d = b.run("view.render", look=look, width=960, height=540, edges=False, floor=False,
                          background="transparent")
                (work / f"{kind}-{look}.png").write_bytes(base64.b64decode(d["image_png_base64"], validate=True))
    for look in ("glass_lite", "cinematic"):
        print(look)
        verify(*(Image.open(work / f"{kind}-{look}.png") for kind in ("plain", "rgb", "rgba")))


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve())
