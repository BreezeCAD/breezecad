"""Desktop confirmation through the existing X11/ImGui bench."""
from math import isclose


def open_plane(b):
    b.run("app.new_part")
    initial = len(b.run("part.tree")["features"])
    b.click("feature.workPlane")
    b.settle()
    assert b.state().get("operation", {}).get("open")
    x0, y0, x1, y1 = b.state()["scene"]
    return initial, (round(x1 - 70), round(y1 - 75))


def operation_is_open(b):
    return b.state().get("operation", {}).get("open", False)


def check_plane(b, initial, key, point):
    if key == "wheel":
        b.click_at(*point, button=2)
    else:
        b.key(key)
    b.settle()
    assert not operation_is_open(b), key
    assert len(b.run("part.tree")["features"]) == initial + 1, key
    b.key("ctrl+z")
    b.settle()
    assert len(b.run("part.tree")["features"]) == initial, key


def dimension(b, key):
    b.run("app.new_part")
    sketch = b.run("sketch.create", name="Confirm dimension", plane="XY")["id"]
    b.run("sketch.add", sketch=sketch,
          items=[{"type": "circle", "center": [0, 0], "radius": 10, "dimensions": False}])
    b.click("tree:Confirm dimension", double=True)
    b.settle()
    assert b.state()["mode"] == "sketch"
    b.key("d")
    b.click_sketch(10, 0)
    b.click_sketch(16, 9)
    before = b.run("sketch.get", sketch=sketch)
    assert len(before["constraints"]) == 1
    # A placed dimension opens its value editor; commit via the real middle mouse.
    b.wait_for("dimension-edit")
    b.key("ctrl+a")
    b.type("24")
    x0, y0, x1, y1 = b.state()["scene"]
    if key == "wheel":
        b.click_at(x1 - 70, y1 - 75, button=2)
    else:
        b.key(key)
    b.settle()
    after = b.run("sketch.get", sketch=sketch)
    assert after["constraints"][0]["parameter"]["expression"] == "24"
    kind = after["constraints"][0]["type"]
    assert kind in ("diameter", "radius")
    assert isclose(after["circles"][0]["radius"], 12 if kind == "diameter" else 24, abs_tol=1e-5)
    b.key("ctrl+z")
    b.settle()
    assert isclose(b.run("sketch.get", sketch=sketch)["circles"][0]["radius"], 10, abs_tol=1e-5)


def run(new):
    b = new()
    for key in ("Return", "KP_Enter", "wheel"):
        initial, point = open_plane(b)
        b.click_at(*point)
        assert not b.state()["text_input"], "Ready operation must have no focused text field"
        check_plane(b, initial, key, point)

    initial, point = open_plane(b)
    b.click_at(*point, button=2, held=("Shift_L",))
    b.drag(*point, point[0] - 60, point[1], button=2)
    assert operation_is_open(b), "Modifier or pan confirmed the operation"
    b.key("Escape")
    assert not operation_is_open(b)
    assert len(b.run("part.tree")["features"]) == initial

    initial, point = open_plane(b)
    b.fill("field:value", "???", confirm=None, exact=False)
    b.click_at(*point, button=2)
    assert operation_is_open(b), "Invalid value was accepted"
    b.key("Escape")
    assert len(b.run("part.tree")["features"]) == initial
    for key in ("Return", "KP_Enter", "wheel"):
        dimension(new(), key)
