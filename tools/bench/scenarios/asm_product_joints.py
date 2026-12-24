"""Run five assembly joints through packaged BreezeCAD's scripting queue."""
import math

from bench import check
from _asm import comp, comps, make_block, new_assembly


X, Y, Z = (1, 0, 0), (0, 1, 0), (0, 0, 1)
ZERO = (0, 0, 0)
CASES = (
    ("slider", "z", (0, 0, 11), (6, -9, 19), (0, 0, 19), X, Z, (1, 0)),
    ("cylindrical", "z", (0, 0, 11), (6, -9, 19), (0, 0, 19), Y, Z, (1, 1)),
    ("planar", "xy", (8, -3, 0), (16, 7, 9), (16, 7, 0), Y, Z, (2, 1)),
    ("ball", "centre", ZERO, (6, -9, 19), ZERO, X, (0, -1, 0), (0, 3)),
    ("rigid", "xy", ZERO, (6, -9, 19), ZERO, X, Z, (0, 0)),
)


def expect(b, cid, origin, x, z, freedom, label):
    item = comp(b, cid)
    for key, want in (("origin", origin), ("x_axis", x), ("z_axis", z)):
        actual = item["placement"][key]
        tol = 1e-3 if key == "origin" else 1e-4
        check(math.dist(actual, want) < tol, f"{label}: {key} {actual}, expected {want}")
    actual = item["freedom"]
    check((actual["translations"], actual["rotations"]) == freedom,
          f"{label}: freedom {actual}, expected {freedom}")


def geometry(cid, element):
    return {"component": cid, "element": element}


def request(b, kind, first, second, element, **options):
    args = dict(type=kind, first=geometry(first, element), second=geometry(second, element), **options)
    return b.probe("run", request={"command": "assembly.constrain", "args": args})["reply"]


def add(b, kind, first, second, element, **options):
    reply = request(b, kind, first, second, element, **options)
    check(reply["ok"] and reply["result"]["state"] == "satisfied", f"{kind} placement: {reply}")
    return reply["result"]["id"]


def joint(b, cid):
    return next(item for item in comps(b)["constraints"] if item["id"] == cid)


def anchored(b, cid, label):
    item = comp(b, cid)
    check(item["grounded"], f"{label}: anchor is not grounded")
    for key, want in (("origin", ZERO), ("x_axis", X), ("z_axis", Z)):
        check(math.dist(item["placement"][key], want) < 1e-7,
              f"{label}: grounded component moved: {item['placement']}")


def exercise(b, new, part, folder, case, defects):
    kind, element, start, target, moved, x, z, freedom = case
    new_assembly(b)
    fixed = b.run("assembly.place", file=part)["id"]
    mobile = b.run("assembly.place", file=part, at=start)["id"]
    cid = add(b, kind, fixed, mobile, element)
    expect(b, mobile, start, X, Z, freedom, f"{kind} inserted")

    # Ask for both allowed and forbidden motion. The constants above come
    # from the motion of a frame at the origin, with a known quarter turn.
    turn = X if kind == "ball" else Z
    args = {} if kind == "slider" else {"rotate": {"axis": turn, "angle": 90}}
    b.run("assembly.move", component=mobile, to=target, **args)
    expect(b, mobile, moved, x, z, freedom, f"{kind} moved")
    anchored(b, fixed, kind)

    active_after_edit = True
    if kind == "slider":
        change, edited, edit_freedom = {"locked": True, "position": 23}, (0, 0, 23), (0, 0)
    elif kind == "planar":
        change, edited, edit_freedom = {"offset": 5}, (16, 7, 5), freedom
    else:
        active_after_edit = False
        change, edited, edit_freedom = {"suppressed": True}, moved, (3, 3)
    b.run("assembly.edit_constraint", id=cid, **change)
    expect(b, mobile, edited, x, z, edit_freedom, f"{kind} edited")
    b.run("doc.undo")
    expect(b, mobile, moved, x, z, freedom, f"{kind} undo")
    check(not joint(b, cid)["suppressed"], f"{kind}: undo left suppression")
    b.run("doc.redo")
    expect(b, mobile, edited, x, z, edit_freedom, f"{kind} redo")
    check(joint(b, cid)["suppressed"] != active_after_edit, f"{kind}: incorrect redo state")
    if not active_after_edit:
        b.run("doc.undo")
        edited, edit_freedom = moved, freedom

    saved = str(folder / f"{kind}.bzc")
    b.run("doc.save", path=saved)
    b.run("doc.close", discard_changes=True)
    b = new(file=saved)
    check(b.state().get("type") == "assembly", f"{kind}: saved assembly did not reopen")
    expect(b, mobile, edited, x, z, edit_freedom, f"{kind} reopened")
    reopened = joint(b, cid)
    check(reopened["type"] == kind and reopened["state"] == "satisfied" and not reopened["suppressed"],
          f"{kind}: reopened joint {reopened}")
    anchored(b, fixed, f"{kind} reopened")
    print(f"JOINT {kind}: move, edit, undo, redo, save, fresh process passed", flush=True)

    if kind == "slider":
        b.run("assembly.edit_constraint", id=cid, locked=False)
        b.run("assembly.move", component=mobile, to=[0, 0, 31])
        expect(b, mobile, (0, 0, 31), X, Z, (1, 0), "slider before relock")
        b.run("assembly.edit_constraint", id=cid, locked=True)
        try:
            expect(b, mobile, (0, 0, 31), X, Z, (0, 0), "slider relock")
            check(abs(joint(b, cid)["position"] - 31) < 1e-3, "slider relock stored a stale position")
        except AssertionError as error:
            defects.append(str(error))
    return b


def rejection(b, part, defects):
    new_assembly(b)
    a = b.run("assembly.place", file=part)["id"]
    c = b.run("assembly.place", file=part, at=[0, 0, 7])["id"]
    d = b.run("assembly.place", file=part, at=[0, 0, 18])["id"]
    add(b, "rigid", a, c, "xy", offset=7)
    before_tip = comps(b)
    middle_to_tip = add(b, "rigid", c, d, "xy", offset=11)
    before = comps(b)
    expect(b, c, (0, 0, 7), X, Z, (0, 0), "chain middle")
    expect(b, d, (0, 0, 18), X, Z, (0, 0), "chain tip")
    for first, second, kind, element, message in (
        (a, 999999, "rigid", "xy", "нет такого компонента"),
        (a, a, "rigid", "xy", "два разных компонента"),
        (a, d, "slider", "centre", "Нужна плоская или круглая грань"),
    ):
        reply = request(b, kind, first, second, element)
        check(not reply["ok"] and message in reply["error"], f"invalid joint unexpectedly returned {reply}")
        check(comps(b) == before, "invalid joint left a change")
    print("JOINT invalid: missing component, self-loop and point-as-axis rejected", flush=True)

    # Leave a real redo step available before asking for the incompatible link.
    b.run("assembly.edit_constraint", id=middle_to_tip, name="redo-control")
    renamed = comps(b)
    b.run("doc.undo")
    check(comps(b) == before, "test setup did not restore the accepted chain")
    # The two accepted links prescribe z=18; closing the loop requests z=10.
    reply = request(b, "rigid", d, a, "xy", offset=-10)
    after = comps(b)
    if reply["ok"] or after != before:
        defects.append(f"rigid cycle: reply ok={reply['ok']}, joints {len(before['constraints'])} -> "
                       f"{len(after['constraints'])}, expected reject with unchanged assembly")
        return
    b.run("doc.redo")
    check(comps(b) == renamed, "rejected cycle erased the previous redo step")
    b.run("doc.undo")
    b.run("doc.undo")
    check(comps(b) == before_tip, "rejected cycle created an undo step")
    b.run("doc.redo")
    check(comps(b) == before, "redo after rejected cycle changed the accepted chain")
    print("JOINT inconsistent rigid cycle rejected with pose and history intact", flush=True)

    compatible = request(b, "rigid", d, a, "xy", offset=-18)
    check(compatible["ok"] and compatible["result"]["state"] in ("satisfied", "redundant"),
          f"compatible closure refused: {compatible}")
    expect(b, c, (0, 0, 7), X, Z, (0, 0), "compatible cycle middle")
    expect(b, d, (0, 0, 18), X, Z, (0, 0), "compatible cycle tip")
    anchored(b, a, "compatible cycle")
    print("JOINT compatible rigid cycle accepted with unchanged positions", flush=True)


def run(new):
    b = new()
    folder = b.work
    part = make_block(b, folder, "joint-fixture", w=30, d=20, h=15)
    defects = []
    for case in CASES:
        b = exercise(b, new, part, folder, case, defects)
    rejection(b, part, defects)
    check(not defects, " | ".join(defects))
