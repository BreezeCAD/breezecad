"""Temporary #175 check. Real clicks in the sketch and drawing editors on Xvfb."""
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


def act(command):
    assert probe("action175", command=command)["ran"], command
    time.sleep(0.35)


def tap(pixel):
    ox, oy = origin()
    x, y = pixel
    send(xt.XTestFakeMotionEvent, 0, ox + round(x), oy + round(y), pause=0.16)
    presses = probe("state")["state"]["clicks"]
    for down in (True, False):
        before = probe("state")["state"]["frames"]
        send(xt.XTestFakeButtonEvent, 1, down, pause=0.13 if down else 0.21)
        for _ in range(40):
            if probe("state")["state"]["frames"] > before:
                break
            time.sleep(0.06)
        else:
            raise RuntimeError(("no redraw", pixel, down))
    state = probe("state")["state"]
    print("supports175 XTest", state["clicks"] - presses, state["last_click"])
    assert state["clicks"] == presses + 1 and math.dist(state["last_click"], pixel) < 2


def screen(name):
    path = shots / ("supports175-" + name + ".png")
    sp.run(["import", "-window", "root", str(path)], check=True)
    data = sp.check_output(["convert", str(path), "-resize", "800x500", "-colors", "128", "PNG8:-"])
    encoded = base64.b64encode(data).decode()
    for pos in range(0, len(encoded), 3400):
        print("INPUT175-SCREEN", name, pos, encoded[pos:pos + 3400])


def axes():
    sk = run("sketch.create", name="Axes175", plane="XY")["id"]
    pts = [[-15, -9], [25, -9], [17, 13]]
    run("sketch.add", sketch=sk, items=[dict(type="point", at=pt) for pt in pts])
    wait("model")
    probe("sketch175", edit=True)
    wait("sketch", "Axes175")
    for command, clicks in [("sketch.symmetric", [pts[0], pts[1], [0, 7]]),
                            ("sketch.coincident", [pts[2], [-10, 0]])]:
        act(command)
        for point in clicks:
            pixel = probe("sketch_project", points=[point])["pixels"][0]
            for _ in range(25):
                time.sleep(0.1)
                other = probe("sketch_project", points=[point])["pixels"][0]
                if math.dist(pixel, other) < 0.05:
                    break
                pixel = other
            else:
                raise RuntimeError("sketch still moving")
            print("supports175 click", command, pixel)
            tap(pixel)
        print("supports175", command, probe("sketch175"), probe("state")["state"]["notes"])
    screen("axes")
    points = probe("sketch175")["points"]
    expected = [[-20, -9], [20, -9], [17, 0]]
    return all(math.dist(a, b) < 0.001 for a, b in zip(points, expected)) and len(points) >= 3


def dimensions():
    for name, item, op in (("Plate", dict(type="rectangle", center=[0, 0], width=120, height=80), "new_body"),
                           ("Hole", dict(type="circle", center=[0, 0], radius=10), "cut")):
        sk = run("sketch.create", name=name, plane="XY")["id"]
        run("sketch.add", sketch=sk, items=[dict(item, dimensions=False)])
        run("feature.extrude", sketch=sk, distance=30, operation=op, name=op)
        wait("model")
    run("doc.save", path=str(folder / "check175.bzc"))
    act("drawing.fromModel")
    act("drawing.standardViews")
    for _ in range(80):
        sheet = probe("sheet175")
        if sheet["ready"] and sheet.get("marks") == 1:
            break
        time.sleep(0.12)
    else:
        raise RuntimeError(("no top view", sheet, probe("state")["state"]["notes"]))
    print("supports175 sheet", sheet)
    ox, oy = sheet["origin"]
    scale = sheet["scale"]
    # One centre-to-end length, one across the corners of a plate.
    for clicks in [[(0, 0), (60, 40), (25, 50)], [(-60, -40), (60, 40), (72, 0)]]:
        act("drawing.dimLinear")
        for px, py in clicks:
            tap((ox + px * scale, oy - py * scale))
        dims = probe("sheet175")["dimensions"]
        print("supports175 linear", [(d.get("value"), [r.get("linearPoint", {}).get("at") for r in d["refs"]]) for d in dims],
              probe("state")["state"]["notes"])
    screen("drawing")
    run("doc.save", path=str(folder / "check175.bzd"))
    reopened = probe("sheet175", saved=True)["dimensions"]
    refs = [d["refs"] for d in reopened]
    same = reopened == dims
    print("supports175 .bzd re-resolved", [d.get("value") for d in reopened], "identical", same)
    return (same and len(dims) == 2 and all(abs(d.get("value", -1) - want) < 0.001 for d, want in zip(dims, (60, 80)))
            and all(len(pair) == 2 and all("linearPoint" in r for r in pair) for pair in refs)
            and refs[0][0]["linearPoint"]["at"] == "center")


passed = {}
for check in (axes, dimensions):
    with tempfile.TemporaryDirectory() as work:
        folder = Path(work)
        serial = itertools.count()
        env = dict(os.environ, HOME=work, XDG_CONFIG_HOME=work + "/cfg", BZ_NO_SPLASH="1", BZ_NO_TOUCHPAD="1", BZ_PROBE_DIR=work)
        with (folder / "run.log").open("w") as log:
            app = sp.Popen([str(binary)], env=env, cwd=binary.parent, stdout=log, stderr=sp.STDOUT)
            try:
                time.sleep(2)
                probe("state")
                time.sleep(1)
                run("app.new_part")
                wait("model")
                passed[check.__name__] = check()
            except Exception as exc:
                import traceback
                print("::error title=supports175::" + str(exc)[:600])
                traceback.print_exc()
                passed[check.__name__] = False
            finally:
                if app.poll() is None:
                    app.terminate()
                    app.wait(timeout=8)
print("supports175", passed)
assert all(passed.values()), passed
print("::notice title=supports175::Both sketch constraints and both .bzd dimensions verified")
