#!/usr/bin/env python3
"""Run with a packaged BreezeCAD EXE in a disposable Windows QA profile with OpenGL."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check_ppm(path):
    with path.open("rb") as capture:
        assert capture.readline().strip() == b"P6", path
        width, height = map(int, capture.readline().split())
        assert width > 0 and height > 0, path
        assert capture.readline().strip() == b"255", path
        assert len(capture.read()) == width * height * 3, path


def run(exe, cwd, **hooks):
    env = os.environ.copy()
    for key in ("BZ_SCREENSHOT", "BZ_SHOT_DIR", "BZ_PROBE_DIR", "BZ_MONITOR", "BZ_FAULT_TEST"):
        env.pop(key, None)
    env.update(hooks)
    env["BZ_NO_SPLASH"] = "1"
    subprocess.run([str(exe)], cwd=cwd, env=env, timeout=90, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("this check needs Windows and a working OpenGL viewport")
    exe = args.exe.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="bz-capture-") as scratch:
        root = Path(scratch)
        shots = root / "Снимки Ёж"
        shots.mkdir()
        (shots / "request").write_text("Кадр", encoding="utf-8")
        run(exe, root, BZ_SHOT_DIR=str(shots), BZ_SCREENSHOT="exit.ppm:40")
        check_ppm(shots / "Кадр.ppm")
        check_ppm(root / "exit.ppm")
        assert not (shots / "request").exists(), "screenshot request was not consumed"
        output = shots / "Автоснимок.ppm"
        run(exe, root, BZ_SCREENSHOT=f"{output}:40")
        check_ppm(output)
        bad_shots = root / "Некорректный запрос"
        bad_shots.mkdir()
        (bad_shots / "request").write_bytes(b"\xff\n")
        run(exe, root, BZ_SHOT_DIR=str(bad_shots), BZ_SCREENSHOT="after-invalid.ppm:40")
        check_ppm(root / "after-invalid.ppm")
        assert not (bad_shots / "request").exists(), "invalid screenshot request was not consumed"
    print("PASS Unicode capture paths, frame suffix and invalid request recovery")


if __name__ == "__main__":
    main()
