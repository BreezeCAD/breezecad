"""Desktop GUI check for converting measured through-all depth to a distance."""
from math import isclose


def profile(b, first, last):
    sketch = b.run("sketch.create", plane="XY")["id"]
    b.run("sketch.add", sketch=sketch, items=[
        {"type": "rectangle", "corner": first, "opposite": last}])
    return sketch


def verify_cut(b, cut, direction):
    assert b.run("part.feature", id=cut)["fields"]["extent"] == "distance"
    volume = b.run("part.properties")["volume_mm3"]
    assert isclose(volume, 7712, abs_tol=1e-3), volume
    faces = b.run("part.faces", kind="plane", normal=[0, 0, -direction])["faces"]
    assert any(isclose(face["point"][2], direction * 18, abs_tol=1e-5) for face in faces), faces


def run(new):
    for direction in (1, -1):
        b = new()
        b.run("app.new_part")
        reversed_cut = direction < 0
        plate = profile(b, [0, 0], [20, 20])
        b.run("feature.extrude", sketch=plate, distance="20", reversed=reversed_cut)
        cutter = profile(b, [8, 8], [12, 12])
        cut = b.run("feature.extrude", name="Measured cut", sketch=cutter,
                    operation="cut", extent="through_all", reversed=reversed_cut)["id"]
        assert isclose(b.run("part.properties")["volume_mm3"], 7680, abs_tol=1e-3)
        b.click("tree:Measured cut", double=True)
        b.fill("field:value", "???", confirm=None, exact=False)
        b.key("Return")
        assert b.state().get("operation", {}).get("open", False)
        b.key("Escape")
        b.settle()
        assert b.run("part.feature", id=cut)["fields"]["extent"] == "throughAll"
        assert isclose(b.run("part.properties")["volume_mm3"], 7680, abs_tol=1e-3)
        b.click("tree:Measured cut", double=True)
        b.fill("field:value", "20-2", confirm=None, exact=False)
        b.key("Return")
        b.settle()
        assert not b.state().get("operation", {}).get("open", False)
        verify_cut(b, cut, direction)
        path = str(b.work / "measured-cut.bzc")
        b.run("doc.save", path=path)
        b.run("doc.close")
        b.run("app.open", path=path)
        verify_cut(b, cut, direction)
