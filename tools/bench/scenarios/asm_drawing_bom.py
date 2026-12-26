"""Assembly drawing positions and BOM, from open tabs through a fresh restart."""
from pathlib import Path
import time

from bench import check
from _asm import make_block, new_assembly


SHORTCUTS = {
    "drawing.fromModel": "Ctrl+F6",
    "drawing.standardViews": "Ctrl+F7",
    "drawing.arrangeBalloons": "Ctrl+F8",
    "drawing.specification": "Ctrl+F9",
}


def focus(b):
    window = b._x("search", "--onlyvisible", "--name", "BreezeCAD", check=True).stdout.split()[0]
    b._x("windowfocus", "--sync", window, check=True)


def readback(b):
    return b.probe("assembly_bom")


def activate(b, file):
    document = next(d for d in b.run("app.documents") if d.get("path") == str(file))
    b.run("app.activate", index=document["index"])


def verify(b, label, quantities, positions, errors):
    actual = readback(b)
    observed = (actual["drawing_sheets"], actual["specification_sheets"], actual["rows"], sorted(actual["balloons"]))
    expected = (1, 1, [["1", "AA-Base", "1"], ["2", "ZZ-Bracket", str(quantities)]], sorted(positions))
    print(f"BOM {label}: sheets={observed[:2]} rows={observed[2]} positions={observed[3]}", flush=True)
    if observed != expected:
        errors.append(f"{label}: {observed} != {expected}")
    return actual


def run(new):
    config = {"language": "ru", "uiScale": 1.0, "shortcutsCustom": True, "shortcuts": SHORTCUTS}
    b = new(settings=config)
    base = make_block(b, b.work, name="AA-Base", w=22, d=16, h=8)
    bracket = make_block(b, b.work, name="ZZ-Bracket", w=16, d=12, h=10)
    new_assembly(b)
    left = b.run("assembly.place", file=base, at=[-38, 0, 0])["id"]
    first = b.run("assembly.place", file=bracket, at=[0, 0, 0])["id"]
    second = b.run("assembly.place", file=bracket, at=[38, 0, 0])["id"]
    assembly = b.work / "Fixture.bza"
    drawing = b.work / "drawings" / "Fixture.bzd"
    b.run("doc.save", path=str(assembly))
    focus(b)
    b.key("ctrl+F6")
    check(b.state()["type"] == "drawing", "Create drawing did not open the saved assembly's drawing")
    b.key("ctrl+F7")
    deadline = time.monotonic() + 20
    while not readback(b)["view_ready"]:
        check(time.monotonic() < deadline, "the assembly drawing view did not build")
        time.sleep(0.2)
    b.key("ctrl+F8")
    b.key("ctrl+F9")
    positions = [[left, "1"], [first, "2"]]
    errors = []
    verify(b, "initial", 2, positions, errors)
    check(not errors, errors[0] if errors else "")

    b.run("doc.save", path=str(drawing))
    activate(b, assembly)
    before = readback(b)
    check(before["selected"] == second, f"expected the second bracket selected: {before}")
    check(before["components"] == [{"id": cid, "quantity": 1} for cid in (left, first, second)],
          f"unexpected fixture quantities: {before}")
    b.click("assembly-bom:properties")
    b.fill("assembly-bom:quantity", 3, confirm="Return")
    changed = readback(b)["components"]
    check(changed == [{"id": left, "quantity": 1}, {"id": first, "quantity": 1}, {"id": second, "quantity": 3}],
          f"the quantity field changed unexpected assembly data: {changed}")
    activate(b, drawing)
    verify(b, "same open tabs, source unsaved", 4, positions, errors)
    activate(b, assembly)
    b.run("doc.save", path=str(assembly))
    activate(b, drawing)
    verify(b, "source saved", 4, positions, errors)
    b.run("doc.save", path=str(drawing))

    reopened = new(settings=config)
    check(reopened.run("app.open", path=str(drawing))["type"] == "drawing", "could not reopen the saved drawing")
    result = verify(reopened, "fresh process, drawing only", 4, positions, errors)
    check(len(result["models"]) == 1, f"unexpected model links: {result['models']}")
    link = Path(result["models"][0])
    check(not link.is_absolute() and (drawing.parent / link).resolve() == assembly,
          f"the saved drawing references the wrong assembly: {link}")
    check(reopened.run("app.open", path=str(assembly))["type"] == "assembly", "could not reopen source assembly")
    check(readback(reopened)["components"] == changed, "the source quantities or component IDs changed on disk")
    check(not errors, " | ".join(errors))
