"""Windows driver for the existing BZ_SHOT_DIR and BZ_MONITOR hooks.

Run on an interactive Windows Actions desktop. With no points, capture a
calibration image. Points are client pixels in that image, in the order
background A/B, face A/B, second face C. No clicks, camera moves or edits.
"""
import ctypes as ct
from ctypes import wintypes as wt
import json
import os
from pathlib import Path
import subprocess
import sys
import time

from run import pct


user = ct.windll.user32
user.SetProcessDPIAware()
enum_callback = ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user.GetForegroundWindow.restype = wt.HWND
user.GetWindowThreadProcessId.argtypes = [wt.HWND, ct.POINTER(wt.DWORD)]
user.IsWindowVisible.argtypes = [wt.HWND]
user.ShowWindow.argtypes = [wt.HWND, ct.c_int]
user.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ct.c_int, ct.c_int, ct.c_int, ct.c_int, wt.UINT]
user.ClientToScreen.argtypes = [wt.HWND, ct.POINTER(wt.POINT)]
user.GetClientRect.argtypes = [wt.HWND, ct.POINTER(wt.RECT)]
user.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user.WindowFromPoint.argtypes = [wt.POINT]
user.WindowFromPoint.restype = wt.HWND


def wait_for(proc, read, why):
    deadline = time.monotonic() + 25
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"{why}: BreezeCAD exited ({proc.returncode}); see startup.log")
        result = read()
        if result is not None:
            return result
        time.sleep(0.1)
    raise RuntimeError(f"{why}: timed out; check interactive desktop and OpenGL")


def window(pid):
    found = []

    @enum_callback
    def collect(hwnd, unused):
        owner = wt.DWORD()
        user.GetWindowThreadProcessId(hwnd, ct.byref(owner))
        if owner.value == pid and user.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user.EnumWindows(collect, 0)
    return next((hwnd for hwnd in found if hwnd == user.GetForegroundWindow()), None)


def shot(proc, out, name):
    request = out / "request"
    temporary = request.with_suffix(".tmp")
    temporary.write_text(name, encoding="ascii")
    temporary.replace(request)
    path = out / (name + ".ppm")

    def read():
        if not path.exists():
            return None
        fields = path.read_bytes().split(b"\n", 3)
        if len(fields) != 4 or fields[0] != b"P6" or fields[2] != b"255":
            return None
        width, height = map(int, fields[1].split())
        rgb = fields[3]
        if min(width, height) < 100 or len(rgb) != width * height * 3:
            return None
        if rgb == rgb[:3] * (width * height):
            raise RuntimeError(f"{name}: uniform framebuffer")
        return width, height, rgb

    return wait_for(proc, read, f"complete framebuffer {name}")


def patch(image, point):
    width, height, pixels = image
    x, y = point
    if not (4 <= x < width - 4 and 4 <= y < height - 4):
        raise ValueError(f"Point {point} is outside the client raster")
    return b"".join(
        pixels[(row * width + x - 4) * 3:(row * width + x + 5) * 3]
        for row in range(y - 4, y + 5)
    )


def different(left, right, point):
    a, b = patch(left, point), patch(right, point)
    return sum(abs(i - j) for i, j in zip(a, b)) / len(a) > 4


def capture(exe, fixture, out, points):
    flush_path = out / "events.jsonl"
    env = dict(os.environ, BZ_MONITOR=str(flush_path), BZ_SHOT_DIR=str(out))
    env.pop("BZ_SCREENSHOT", None)
    with (out / "startup.log").open("wb") as log:
        proc = subprocess.Popen([str(exe), str(fixture)], cwd=exe.parent, env=env,
                                stdout=log, stderr=subprocess.STDOUT)
        hwnd = None
        ranges = {}
        try:
            # The first valid internal screenshot is the gate after GL initialization.
            shot(proc, out, "startup")
            hwnd = wait_for(proc, lambda: window(proc.pid), "foreground CAD window")
            user.ShowWindow(hwnd, 9)  # SW_RESTORE
            if not user.SetWindowPos(hwnd, 0, 10, 10, 1000, 700, 0x0004):  # SWP_NOZORDER
                raise RuntimeError("Could not size CAD window")
            time.sleep(1)

            def move(point):
                if user.GetForegroundWindow() != hwnd:
                    raise RuntimeError("CAD lost foreground")
                screen = wt.POINT(*point)
                if (not user.ClientToScreen(hwnd, ct.byref(screen))
                        or user.WindowFromPoint(screen) != hwnd
                        or not user.SetCursorPos(screen.x, screen.y)):
                    raise RuntimeError(f"Cannot deliver cursor to client point {point}")

            move((20, 20))  # away from scene
            neutral = shot(proc, out, "calibration")
            rect = wt.RECT()
            if not user.GetClientRect(hwnd, ct.byref(rect)) or neutral[:2] != (rect.right, rect.bottom):
                raise RuntimeError("Client and framebuffer pixel grids differ; use 100% DPI")
            if points:
                if len(points) != 5 or len(set(points)) != 5:
                    raise ValueError("Provide five distinct x,y points")
                images = []
                for i, point in enumerate(points):
                    patch(neutral, point)
                    move(point)
                    time.sleep(0.25)
                    image = shot(proc, out, f"point-{i + 1}")
                    if image[:2] != neutral[:2]:
                        raise RuntimeError("Framebuffer resized during calibration")
                    images.append(image)
                a, b, c = points[2:]
                if (any(different(neutral, image, p) for image in images[:2] for p in points)
                        or not all(different(neutral, images[i], points[i]) for i in (2, 3, 4))
                        or different(images[2], images[3], a)
                        or different(images[2], images[3], b)
                        or not different(images[2], images[4], a)
                        or not different(images[2], images[4], c)):
                    raise RuntimeError("Point screenshots do not show the requested background and face controls")

                # BZ_MONITOR opens the file at its clock origin. The two-second
                # trims keep calibration, startup and phase boundaries out.
                created = flush_path.stat().st_birthtime
                for label, pair in (("background", points[:2]), ("same-face", (a, b)),
                                    ("change-face", (a, c))):
                    move(pair[0])
                    time.sleep(1)
                    start = time.time() - created
                    tick = time.monotonic()
                    for i in range(160):
                        move(pair[i % 2])
                        time.sleep(max(0, tick + (i + 1) * 0.05 - time.monotonic()))
                    ranges[label] = (start + 2, time.time() - created - 2)
        finally:
            if proc.poll() is None:
                if not hwnd:
                    hwnd = window(proc.pid)
                if hwnd:
                    user.PostMessageW(hwnd, 0x0010, 0, 0)  # WM_CLOSE
                try:
                    proc.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        if proc.returncode != 0:
            raise RuntimeError(f"BreezeCAD exited {proc.returncode}; see startup.log")
    return flush_path, ranges


def summarize(path, ranges):
    events = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]
    if not any(e["k"] == "exit" and e["code"] == 0 for e in events):
        raise RuntimeError("Missing clean monitor exit")
    frames = [e for e in events if e["k"] == "frame"]
    if not frames:
        raise RuntimeError("Missing monitor frame records")
    summary = {"mode": "hover" if ranges else "calibration only", "phases": {}}
    for name, (start, end) in ranges.items():
        group = [e for e in frames if start <= e["t"] <= end]
        if len(group) < 20:
            raise RuntimeError(f"{name}: only {len(group)} frames in the measurement interval")
        times = [e["ms"] for e in group]
        slow = [e for e in group if e["ms"] > 33]
        summary["phases"][name] = {
            "seconds": [start, end], "frames": len(group), "p95_ms": round(pct(times, .95), 2),
            "over_33_ms": len(slow), "slow_frame_parts": [e.get("parts", {}) for e in slow],
        }
    return summary


if __name__ == "__main__":
    exe, fixture, out = (Path(arg).resolve() for arg in sys.argv[1:])
    out.mkdir(parents=True, exist_ok=True)
    points = [tuple(map(int, pair.split(","))) for pair in os.environ.get("BZ_HOVER_POINTS", "").split()]
    if any(len(point) != 2 for point in points):
        raise ValueError("Each point must have form x,y")
    trace, ranges = capture(exe, fixture, out, points)
    report = summarize(trace, ranges)
    rendered = json.dumps(report, indent=2)
    (out / "summary.json").write_text(rendered + "\n", encoding="utf-8")
    print(rendered)
