#!/usr/bin/env python3
"""Run desktop file integrations against a configured Linux Ninja build."""

import json
import os
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path


SUITES = {
    "part-reopen": ("PartReopen.cpp", (
        "hit", "saved", "background", "replaced", "edited", "preview", "unbuilt", "corrupt",
        "identical-other-file", "new-workspace", "bench",
    )),
    "touch": ("TouchNumpad.cpp", (
        "finger-digit", "pen-digit", "pen-caret", "pen-cancel-gaps", "pen-outside-shortcuts", "popup-priority",
    )),
    "touch-handles": ("TouchNumpad.cpp", (
        "handle-extrude", "handle-cut", "handle-outside", "handle-second", "handle-cancel", "handle-close", "handle-document",
    )),
    "save-as": ("AssemblySaveAs.cpp", (
        "same-folder", "write-refused", "cross-folder", "second-refused", "context",
        "undo", "combined", "alias", "ordinary-refused", "ordinary-second-refused",
    )),
    "drawing-paths": ("DrawingPaths.cpp", (
        "relative-absolute", "relative-relative", "absolute-relative", "absolute-absolute", "basename-relative",
    )),
    "autosave": ("AutosaveRecovery.cpp", (
        "index-refused", "retain-index", "index-unreadable", "assembly-bundle", "metadata-only",
        "drawing-named", "drawing-untitled", "drawing-command-save",
    )),
    "rebuild": ("RebuildWait.cpp", ("cancel-frame", "cancel-sync", "accept", "worker-failure", "worker-failure-frame",
        "preview-limit-changed", "preview-mode-changed", "cached-preview-limit", "cached-preview-mode",
        "cached-cosmetic-preview", "computed-cosmetic-preview", "background-cosmetic-preview",
        "unpublished-cosmetic-preview", "assembly-cosmetic")),
}


def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] not in SUITES):
        choices = "|".join(SUITES)
        raise SystemExit(f"usage: run-assembly-save-as.py <build-directory> [{choices}]")
    build = Path(sys.argv[1]).resolve()
    suite = sys.argv[2] if len(sys.argv) == 3 else "save-as"
    source_name, cases = SUITES[suite]
    source = Path(__file__).with_name(source_name).resolve()
    commands = json.loads((build / "compile_commands.json").read_text())
    entry = next(entry for entry in commands if entry["file"].endswith("/src/app/main.cpp"))
    compile_args = shlex.split(entry["command"])
    ninja_commands = subprocess.check_output(
        ["ninja", "-t", "commands", "bin/breezecad"], cwd=build, text=True
    )
    link = next(line for line in ninja_commands.splitlines() if " -o bin/breezecad " in line)
    link_args = shlex.split(link.split(" && ")[1])
    link_args = [arg for arg in link_args if not arg.startswith("-Wl,--dependency-file=")]
    if suite == "rebuild":
        link_args.extend((
            "-Wl,--wrap=_ZN2bz6render8Viewport13PrepareMeshesERKNS_6kernel5ModelEi",
            "-Wl,--wrap=_ZN2bz6kernel5Model5AdoptEOS1_m",
        ))

    with tempfile.TemporaryDirectory(prefix="bz-save-as-") as temp:
        root = Path(temp)
        object_file = str(root / "test.o")
        executable = root / "test"
        compile_args[compile_args.index(entry["file"])] = str(source)
        compile_args[compile_args.index("-o") + 1] = object_file
        subprocess.run(compile_args, cwd=entry["directory"], check=True)
        link_args[link_args.index("src/app/CMakeFiles/breezecad.dir/main.cpp.o")] = object_file
        link_args[link_args.index("-o") + 1] = str(executable)
        subprocess.run(link_args, cwd=build, check=True)

        # Drive the native dialog adapter through its normal executable. The
        # filesystem failures are real directories, independent of the code.
        dialog = root / "zenity"
        dialog.write_text('#!/bin/sh\n[ -n "$BZ_TEST_SAVE_PATH" ] || exit 1\nprintf "%s\\n" "$BZ_TEST_SAVE_PATH"\n')
        dialog.chmod(0o755)
        env = dict(os.environ, PATH=f"{root}:{os.environ['PATH']}", XDG_CURRENT_DESKTOP="GNOME",
                   XDG_CONFIG_HOME=str(root / "config"), XDG_CACHE_HOME=str(root / "cache"))
        failed = []
        for scenario in cases:
            print(scenario, flush=True)
            timeout = 20 if suite == "rebuild" else None
            if subprocess.run([executable, scenario, root / scenario], env=env, timeout=timeout).returncode != 0:
                failed.append(scenario)
        if failed:
            raise SystemExit("Failed: " + ", ".join(failed))


if __name__ == "__main__":
    main()
