#!/usr/bin/env python3
"""Exercise the installer frame loop using the configured Linux Ninja build."""

import json
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: run-progress-page.py <build-directory>")
    build = Path(sys.argv[1]).resolve()
    source = Path(__file__).with_name("ProgressPage.cpp").resolve()
    commands = json.loads((build / "compile_commands.json").read_text())
    entry = next(entry for entry in commands if entry["file"].endswith("/installer/setup/main.cpp"))
    compile_args = shlex.split(entry["command"])
    lines = subprocess.check_output(
        ["ninja", "-t", "commands", "bin/BreezeCAD-Setup-linux"], cwd=build, text=True
    )
    link = next(line for line in lines.splitlines() if " -o bin/BreezeCAD-Setup-linux " in line)
    link_args = shlex.split(link.split(" && ")[1])
    link_args = [arg for arg in link_args if not arg.startswith("-Wl,--dependency-file=")]

    with tempfile.TemporaryDirectory(prefix="bz-setup-progress-") as temp:
        object_file = str(Path(temp) / "test.o")
        executable = Path(temp) / "test"
        compile_args[compile_args.index(entry["file"])] = str(source)
        compile_args[compile_args.index("-o") + 1] = object_file
        subprocess.run(compile_args, cwd=entry["directory"], check=True)
        link_args[link_args.index("installer/CMakeFiles/bz_setup.dir/setup/main.cpp.o")] = object_file
        link_args[link_args.index("-o") + 1] = str(executable)
        subprocess.run(link_args, cwd=build, check=True)
        subprocess.run([executable], cwd=temp, check=True)


if __name__ == "__main__":
    main()
