"""Check the part tree through mouse and keyboard events in the GUI bench."""
import json
from math import isclose

from imageutil import crop, diff_fraction, distinct_colours, read_ppm

USED, UNUSED = "Shared profile", "Spare profile"
FIRST, SECOND = "First extrusion", "Second extrusion"
TOGGLE = "menu:Прятать эскизы"


def fixture(b, stem):
    b.run("app.new_part")
    profile = b.run("sketch.create", name=USED, plane="XY")["id"]
    b.run("sketch.add", sketch=profile,
          items=[{"type": "rectangle", "corner": [0, 0], "opposite": [30, 20]}])
    b.run("feature.extrude", name=FIRST, sketch=profile, distance="10")
    b.run("feature.extrude", name=SECOND, sketch=profile, distance="5",
          reversed=True, operation="join")
    spare = b.run("sketch.create", name=UNUSED, plane="XY")["id"]
    b.run("sketch.add", sketch=spare,
          items=[{"type": "circle", "center": [42, 10], "radius": 3}])
    assert isclose(b.run("part.properties")["volume_mm3"], 9000, abs_tol=0.001)
    path = b.work / f"{stem}.bzc"
    b.run("doc.save", path=str(path))
    b.run("view.set", view="iso")
    b.settle()
    return path


def row(b, name):
    return b.wait_for(f"tree:{name}")


def rows(b, expected):
    known = {f"tree:{name}" for name in (USED, UNUSED, FIRST, SECOND)}
    actual = [i["label"][5:] for i in sorted(b.items("tree:"), key=lambda i: i["rect"][1])
              if i["label"] in known]
    assert actual == list(expected), (expected, actual)


def blank(b, anchor):
    window = anchor["window"]
    tree_items = [i for i in b.items("tree:") if i["window"] == window]
    x = round((anchor["rect"][0] + anchor["rect"][2]) / 2)
    y = round(max(i["rect"][3] for i in tree_items) + 75)
    x0, y0, _, y1 = b.scene()
    assert x < x0 and y0 < y < y1 - 35, (window, x, y, b.scene())
    return x, y


def expand_first(b):
    x0, y0, _, y1 = row(b, FIRST)["rect"]
    # The depth-one caret starts at 22 scaled pixels. Row height is 22 too.
    b.click_at(x0 + (y1 - y0) * 1.25, (y0 + y1) / 2)


def menu(b, point, name):
    b.click_at(*point, button=3)
    item = b.wait_for(TOGGLE)
    # MenuItem draws the checkmark itself, so ImGui's checked bit is not its oracle.
    x0, y0, x1, y1 = item["rect"]
    b.move(x1 - 12, (y0 + y1) / 2)
    image = b.shot(name)
    return crop(read_ppm(image), (x0, y0, x0 + 28, y1))


def switch(b, point, name):
    icon = menu(b, point, name)
    b.click(TOGGLE)
    b.gone(TOGGLE)
    return icon


def check_filters(b, nested):
    window = row(b, FIRST)["window"]
    chips = sorted((i for i in b.items("chip")
                    if i["window"] == window and i["label"] == "chip"),
                   key=lambda i: i["rect"][0])
    assert len(chips) in (4, 5), chips
    b.click_at(*b.center(chips[2]))  # «Эскизы»
    rows(b, (USED, UNUSED))
    assert row(b, USED)["rect"][0] == row(b, UNUSED)["rect"][0]
    b.click_at(*b.center(chips[1]))  # «Тела» (Kind::Operations)
    rows(b, (FIRST, SECOND))
    b.click_at(*b.center(chips[0]))  # «Всё»
    b.click("tree-search", window=window)
    b.click("filter", window=window)
    b.key("ctrl+a")
    b.type("Spare")
    rows(b, (UNUSED,))
    b.click("tree-search", window=window)
    rows(b, (FIRST, USED, SECOND, UNUSED) if nested else (USED, FIRST, SECOND, UNUSED))


def snapshot(b):
    state = b.state()
    tree = b.run("part.tree")
    geometry = b.run("part.properties")
    features = [b.run("part.feature", id=f["id"]) for f in tree["features"]]
    return [state[key] for key in ("modified", "can_undo", "can_redo", "selected_faces")], tree, geometry, features


def scene_image(b, name):
    # Capture the model away from corner overlays and tree hover.
    x0, y0, x1, y1 = b.scene()
    b.move(6, 6)
    return crop(read_ppm(b.shot(name)), (x0 + 80, y0 + 80, x1 - 140, y1 - 80))


def normal_exit(b, expected):
    b._x("key", "ctrl+q", check=True)
    assert b._proc.wait(timeout=15) == 0, "App did not quit cleanly"
    assert b.log_lines("BreezeCAD exits normally"), "No normal-shutdown marker"
    settings = json.loads((b.home / ".config" / "breezecad" / "settings.json").read_text())
    assert settings["hideConsumedSketches"] is expected, settings["hideConsumedSketches"]
    (b.work / f"shutdown-{expected}.log").write_text(b.log.read_text())


def run(new):
    b = new()
    profile = b.home / ".config" / "breezecad" / "settings.json"
    assert not profile.exists(), "Expected a clean profile"
    path = fixture(b, "primary")
    rows(b, (FIRST, SECOND, UNUSED))
    expand_first(b)
    rows(b, (FIRST, USED, SECOND, UNUSED))
    point = blank(b, row(b, FIRST))
    before = snapshot(b)
    frame = scene_image(b, "scene-before")
    assert distinct_colours(frame, step=7) > 10, "Model frame is blank"
    enabled_icon = switch(b, point, "checked")
    rows(b, (USED, FIRST, SECOND, UNUSED))
    assert snapshot(b) == before, "Tree toggle changed document, selection or history state"
    assert diff_fraction(frame, scene_image(b, "scene-after")) < 0.005, "Scene changed"
    disabled_icon = menu(b, point, "unchecked")
    assert diff_fraction(enabled_icon, disabled_icon) > 0.01, "Menu indicator did not change"
    b.key("Escape")
    check_filters(b, nested=False)
    for name in (USED, FIRST):
        b.click(f"tree:{name}", button=3)
        b.wait_for("menu:Переименовать")
        assert b.find(TOGGLE) is None
        b.key("Escape")
    switch(b, point, "restore-default")
    rows(b, (FIRST, USED, SECOND, UNUSED))
    check_filters(b, nested=True)
    switch(b, point, "disable-for-restart")
    rows(b, (USED, FIRST, SECOND, UNUSED))
    assert path.is_file()
    # The last edit before this scenario was adding the spare circle.
    b.key("ctrl+z")
    b.settle()
    assert snapshot(b)[-1] != before[-1], "The first Undo did not reach the last model edit"
    b.key("ctrl+y")
    b.settle()
    assert snapshot(b)[-1] == before[-1], "Redo did not restore the fixture"
    b.run("doc.save")

    b.run("assembly.new")
    b.run("assembly.place", file=str(path), at=[0, 0, 0])
    assembly_row = next(i for i in b.items("tree:") if "primary" in i["label"])
    b.click_at(*blank(b, assembly_row), button=3)
    assert b.find(TOGGLE) is None, "Part-tree option leaked into assembly"
    if b.state()["popup_open"]:
        b.key("Escape")
    b.run("doc.save", path=str(b.work / "control.bza"))

    normal_exit(b, False)
    b.start()
    other = fixture(b, "second")
    rows(b, (USED, FIRST, SECOND, UNUSED))
    switch(b, blank(b, row(b, FIRST)), "enable-for-restart")
    rows(b, (FIRST, SECOND, UNUSED))
    normal_exit(b, True)
    b.start()
    b.run("app.open", path=str(other))
    b.settle()
    rows(b, (FIRST, SECOND, UNUSED))
    expand_first(b)
    rows(b, (FIRST, USED, SECOND, UNUSED))

    old = new(settings={"viewBackground": 0})
    recorded = json.loads((old.home / ".config" / "breezecad" / "settings.json").read_text())
    assert "hideConsumedSketches" not in recorded
    fixture(old, "legacy")
    rows(old, (FIRST, SECOND, UNUSED))
    expand_first(old)
    rows(old, (FIRST, USED, SECOND, UNUSED))
    menu(old, blank(old, row(old, FIRST)), "legacy-default")
    old.key("Escape")
    normal_exit(old, True)
