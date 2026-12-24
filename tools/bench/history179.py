"""Temporary #179 check. Drive the packaged app through the tree on Xvfb."""
import base64
import ctypes as C
import itertools
import json
import math
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

shots = Path("shots").resolve()
binary = Path(sys.argv[1]).resolve()
serial = itertools.count()
x = C.CDLL("libX11.so.6")
xt = C.CDLL("libXtst.so.6")
x.XOpenDisplay.restype = C.c_void_p
display = C.c_void_p(x.XOpenDisplay(None))
assert display
x.XDefaultRootWindow.restype = C.c_ulong
root = C.c_ulong(x.XDefaultRootWindow(display))


def send(fn, *args, pause=0.09):
    assert fn(display, *args, C.c_ulong(0))
    x.XSync(display, False)
    time.sleep(pause)


def origin():
    window, revert = C.c_ulong(), C.c_int()
    x.XGetInputFocus(display, C.byref(window), C.byref(revert))
    if window.value <= 1:
        # Xvfb without a window manager gives the focused window to the pointer.
        dummy, window = C.c_ulong(), C.c_ulong()
        coords = [C.c_int() for _ in range(5)]
        send(xt.XTestFakeMotionEvent, 0, 800, 500)
        x.XQueryPointer(display, root, C.byref(dummy), C.byref(window), *map(C.byref, coords))
    assert window.value > 1, "application window missing"
    a, b, child = C.c_int(), C.c_int(), C.c_ulong()
    assert x.XTranslateCoordinates(display, window, root, 0, 0, C.byref(a), C.byref(b), C.byref(child))
    return a.value, b.value


def probe(op, **fields):
    seq = next(serial)
    tmp = folder / "request.tmp"
    tmp.write_text(json.dumps(dict(id=seq, op=op, **fields)), encoding="utf-8")
    tmp.replace(folder / "request.json")
    for i in range(500):
        assert app.poll() is None, "application exited"
        if seq == 0 and op == "state" and i and i % 60 == 0:
            tmp.write_text(json.dumps(dict(id=seq, op=op)), encoding="utf-8")
            tmp.replace(folder / "request.json")
        reply = folder / "reply.json"
        if reply.exists():
            r = json.loads(reply.read_text(encoding="utf-8"))
            if r.get("id") == seq:
                assert r["ok"], r.get("error")
                return r
        time.sleep(0.03)
    raise RuntimeError("no response to " + op)


def run(command, **args):
    r = probe("run", request=dict(command=command, args=args))["reply"]
    assert r["ok"], (command, r.get("error"))
    return r["result"]


def wait(mode, name=None):
    for _ in range(75):
        state = probe("state")["state"]
        if state.get("mode") == mode and not state.get("rebuilding"):
            assert not name or state["sketch"]["name"] == name, state
            time.sleep(0.7)
            return state
        time.sleep(0.08)
    raise RuntimeError(("state", mode, name, state))


def rows():
    return {i["label"][5:]: i["rect"] for i in probe("items", contains="tree:")["items"]}


def click(name, caret=False):
    items = rows()
    assert name in items, (name, list(items))
    l, t, r, b = items[name]
    dx, dy = origin()
    px = l + 1.24 * (b - t) if caret else (l + r) / 2
    send(xt.XTestFakeMotionEvent, 0, dx + round(px), dy + round((t + b) / 2))
    presses = 1 if caret else 2
    before = probe("state")["state"]["clicks"]
    for _ in range(presses):
        send(xt.XTestFakeButtonEvent, 1, True, pause=0.065)
        send(xt.XTestFakeButtonEvent, 1, False, pause=0.065)
    time.sleep(0.5)
    state = probe("state")["state"]
    print("history179 XTest", name, "clicks", state["clicks"] - before, "at", state["last_click"])
    assert state["clicks"] == before + presses and math.dist(state["last_click"], (px, (t + b) / 2)) < 2


def capture(name):
    screen = shots / ("history179-" + name + "-screen.png")
    sp.run(["import", "-window", "root", str(screen)], check=True)
    if name in ("A179", "B179", "exit-B179"):
        thumb = sp.check_output(["convert", str(screen), "-resize", "800x500", "-colors", "128", "PNG8:-"])
        encoded = base64.b64encode(thumb).decode()
        for start in range(0, len(encoded), 3400):
            print("H179-SCREEN", name, start, encoded[start:start + 3400])
    data = probe("history_frame")
    path = shots / ("history179-" + name + ".png")
    sp.run(["convert", "-size", "480x320", "-depth", "8", "rgba:" + str(folder / "top.rgba"), str(path)], check=True)
    pixels = sp.check_output(["convert", str(path), "-alpha", "off", "-depth", "8", "rgb:-"])
    assert len(pixels) == 480 * 320 * 3

    def patch(x, row=160):
        return [sum(pixels[3 * (480 * y + x + dx) + c] for y in range(row - 5, row + 5) for dx in range(-2, 3)) / 50
                for c in range(3)]

    # A top view with a 1.15 margin: x = 31/449 are the outside edges.
    # Measure contrast across the left edge and across the central through hole.
    edge = math.dist(patch(18), patch(45))
    hole = math.dist(patch(240), patch(280))
    # The R5 along y=-40 occupies rows 282..299.
    fillet = math.dist(patch(160, 292), patch(160, 267))
    print("history179", name, "edge", round(edge, 2), "hole", round(hole, 2), "fillet", round(fillet, 2), data["scale"])
    return edge, hole, fillet


def check():
    time.sleep(1.0)
    run("app.new_part")
    wait("model")
    for name, width, height, op in (("A179", 120, 80, "new_body"), ("B179", 10, 10, "cut")):
        sk = run("sketch.create", name=name, plane="XY")["id"]
        run("sketch.add", sketch=sk, items=[dict(type="rectangle", center=[0, 0], width=width, height=height, dimensions=False)])
        run("feature.extrude", sketch=sk, distance=30, operation=op, name=op)
        wait("model")
        if op == "new_body":
            box = capture("box")
    unrounded = capture("cut")
    edge = next(e["edge"] for e in run("part.edges")["edges"] if math.dist(e["middle"], [0, -40, 30]) < 0.01)
    run("feature.fillet", edges=[edge], radius=5)
    wait("model")
    model = folder / "check179.bzc"
    run("doc.save", path=str(model))
    tree = run("part.tree")["features"]
    expected = 285000 - (1 - math.pi / 4) * 25 * 120
    assert len(tree) == 5 and abs(run("part.properties")["volume_mm3"] - expected) < 0.01
    wait("model")
    final = capture("final")
    results = {}
    for name, op in (("A179", "new_body"), ("B179", "cut")):
        if name not in rows():
            click(op, caret=True)
        click(name)
        state = wait("sketch", name)
        print("history179 double click", state["mode"], state["sketch"]["name"], "modified", state["modified"])
        results[name] = capture(name)
        esc = x.XKeysymToKeycode(display, 0xff1b)
        send(xt.XTestFakeKeyEvent, esc, True)
        send(xt.XTestFakeKeyEvent, esc, False)
        after = wait("model")
        assert not after["modified"] and after["can_undo"] and not after["can_redo"], after
        assert run("part.tree")["features"] == tree
        assert abs(run("part.properties")["volume_mm3"] - expected) < 0.01
        results["exit-" + name] = capture("exit-" + name)
    run("doc.undo")
    assert abs(run("part.properties")["volume_mm3"] - 285000) < 0.01
    run("doc.redo")
    assert abs(run("part.properties")["volume_mm3"] - expected) < 0.01
    print("history179 tree, clean flag, volume and undo/redo OK")
    assert box[0] > 8 and final[0] > 8 and final[1] > box[1] + 8, ("reference contrast", box, final)
    solid = min(box[0], final[0]) / 2
    cut = (box[1] + final[1]) / 2
    tests = {"A empty": results["A179"][0] < solid, "B box": results["B179"][0] >= solid and results["B179"][1] < cut}
    assert final[2] > unrounded[2] + 3, ("fillet reference", unrounded, final)
    rounded = (unrounded[2] + final[2]) / 2
    tests["B before fillet"] = results["B179"][2] < rounded
    for key in ("exit-A179", "exit-B179"):
        tests[key] = results[key][0] >= solid and results[key][1] > cut and results[key][2] > rounded
    print("history179", tests)
    assert all(tests.values()), tests


with tempfile.TemporaryDirectory() as work:
    folder = Path(work)
    env = dict(os.environ, HOME=work, XDG_CONFIG_HOME=work + "/cfg", BZ_NO_SPLASH="1", BZ_NO_TOUCHPAD="1", BZ_PROBE_DIR=work)
    with (folder / "run.log").open("w") as log:
        app = sp.Popen([str(binary)], env=env, cwd=binary.parent, stdout=log, stderr=sp.STDOUT)
        try:
            time.sleep(2)
            probe("state")
            check()
            print("::notice title=history179::A empty, B initial solid, two exits restored final solid, tree and undo/redo OK")
        except Exception as exc:
            print("::error title=history179::" + str(exc)[:600])
            raise
        finally:
            if app.poll() is None:
                app.terminate()
                app.wait(timeout=8)
