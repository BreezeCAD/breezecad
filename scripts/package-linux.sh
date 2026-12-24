#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Linux package: a folder that runs on its own, packed as tar.gz.
#
#   BreezeCAD/breezecad     the program (RUNPATH $ORIGIN/lib)
#   BreezeCAD/assets/       icons, fonts, splash
#   BreezeCAD/lib/          every library it needs that a desktop may lack
#
# Built with conda-forge (GCC 13, GLFW, FreeType) and our OCCT built with the
# same compiler (scripts/deps/build-occt.sh): the libraries need glibc 2.28
# at most, so the package runs on any distribution from 2019 on. What stays
# with the system: glibc itself, the OpenGL driver stack and X11 (they must
# match the machine), and fontconfig (its configuration is the system's).
#
# Usage: package-linux.sh <build/bin> <out dir> [--beta]
#   plain: <out>/BreezeCAD-linux.tar.gz
#   beta:  <out>/BreezeCAD-beta-linux.tar.gz — BreezeCAD-beta/ with the
#          launcher, the instructions and program/ with the testers' flag.
set -euo pipefail

BIN="${1:?usage: $0 <build/bin> <out dir> [--beta]}"
OUT="${2:?usage: $0 <build/bin> <out dir> [--beta]}"
BETA="${3:-}"
HERE="$(cd "$(dirname "$0")/.." && pwd)"

# Libraries every Linux desktop has and that must be the system's own.
is_system() {
    case "$1" in
        linux-vdso.so*|ld-linux*|libc.so*|libm.so*|libdl.so*|libpthread.so*|librt.so*|libresolv.so*|libutil.so*) return 0 ;;
        libGL.so*|libGLX*|libGLdispatch*|libOpenGL*|libEGL*|libGLU*|libdrm*|libgbm*|libwayland-*) return 0 ;;
        libX11*|libxcb*|libXext*|libXau*|libXdmcp*|libXfixes*|libXrender*|libXrandr*|libXinerama*|libXcursor*|libXi.so*|libXxf86vm*) return 0 ;;
        libfontconfig*) return 0 ;;
    esac
    return 1
}

stage=$(mktemp -d)
app="$stage/BreezeCAD"
mkdir -p "$app/lib"
cp "$BIN/breezecad" "$app/"
cp -r "$BIN/assets" "$app/"

# Every library ldd resolves, recursively (ldd already walks the tree).
copied=0
while read -r name path; do
    is_system "$name" && continue
    [ -f "$path" ] || { echo "::error title=package-linux::not found: $name"; exit 1; }
    cp -L "$path" "$app/lib/$name"
    copied=$((copied + 1))
done < <(ldd "$app/breezecad" | awk '/=>/ && $3 ~ /^\// {print $1, $3}')
echo "package-linux: $copied libraries bundled"

patchelf --set-rpath '$ORIGIN/lib' "$app/breezecad"
for lib in "$app"/lib/*.so*; do patchelf --set-rpath '$ORIGIN' "$lib"; done
strip --strip-unneeded "$app/breezecad" "$app"/lib/*.so* 2>/dev/null || true

# Nothing may still point into the build environment.
if ldd "$app/breezecad" | grep -E "conda|micromamba|not found"; then
    echo "::error title=package-linux::a library resolves outside the package (above)"
    exit 1
fi
glibc=$( (objdump -T "$app/breezecad" "$app"/lib/*.so* 2>/dev/null || true) | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)
echo "::notice title=Linux package::needs ${glibc:-?} at most; $copied libraries inside; $(du -sh "$app" | cut -f1) unpacked"

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
if [ "$BETA" = "--beta" ]; then
    beta="$stage/BreezeCAD-beta"
    mkdir -p "$beta"
    mv "$app" "$beta/program"
    cp "$HERE/resources/beta/beta-tester.txt" "$beta/program/"
    cp "$HERE/resources/beta/linux/Запустить BreezeCAD.sh" "$HERE/resources/beta/linux/ИНСТРУКЦИЯ для тестеров.txt" "$beta/"
    chmod +x "$beta/Запустить BreezeCAD.sh" "$beta/program/breezecad"
    tar -C "$stage" -czf "$OUT/BreezeCAD-beta-linux.tar.gz" BreezeCAD-beta
    echo "package-linux: $OUT/BreezeCAD-beta-linux.tar.gz"
else
    chmod +x "$app/breezecad"
    tar -C "$stage" -czf "$OUT/BreezeCAD-linux.tar.gz" BreezeCAD
    echo "package-linux: $OUT/BreezeCAD-linux.tar.gz"
fi
rm -rf "$stage"

# Temporary archive regression for the notices draft. Run when both files exist.
if [[ "${GITHUB_EVENT_NAME:-}" == pull_request &&
      "${GITHUB_HEAD_REF:-}" == fix/linux-package-notices-20261224 && "$BETA" == --beta ]]; then
    python3 - "$HERE" "$BIN" "$OUT" <<'PY'
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile

repo, binaries, output = map(Path, sys.argv[1:])
plain = output / "BreezeCAD-linux.tar.gz"
beta = output / "BreezeCAD-beta-linux.tar.gz"
conda = Path(os.environ["CONDA_PREFIX"]) if os.environ.get("CONDA_PREFIX") else None
owners = {}
if conda:
    for record in (conda / "conda-meta").glob("*.json"):
        data = json.loads(record.read_text())
        for filename in data.get("files", ()):
            if filename.startswith("lib/"):
                owners[conda / filename] = data
ldd = subprocess.check_output(["ldd", str(binaries / "breezecad")], text=True)
paths = {
    match[1]: Path(match[2])
    for line in ldd.splitlines()
    if (match := re.match(r"^\s*(\S+)\s+=>\s+(/\S+)", line))
}
with tarfile.open(plain) as package:
    sonames = sorted(Path(entry.name).name for entry in package if entry.isfile() and "/lib/" in entry.name)
occt = set()
seen = set()
for soname in sonames:
    path = paths[soname]
    resolved = path.resolve()
    if soname.startswith("libTK") and (root := resolved.parent.parent).joinpath("occt-build.txt").is_file():
        print(f"SHIPPED {soname}: OCCT {root.joinpath('occt-build.txt').read_text().splitlines()[0]}")
        occt.add(root)
        continue
    record = owners.get(resolved) or owners.get(path)
    if not record:
        owner = subprocess.run(["dpkg-query", "-S", str(resolved)], capture_output=True, text=True).stdout.strip().split(": ", 1)[0]
        version = subprocess.run(["dpkg-query", "-W", "-f=${Version}", owner], capture_output=True, text=True).stdout if owner else ""
        print(f"SHIPPED {soname}: distro {owner or 'unknown'} {version} (resolved {resolved})")
        continue
    identity = "-".join(record[key] for key in ("name", "version", "build"))
    print(f"SHIPPED {soname}: Conda {identity} ({record.get('license', '?')})")
    if identity in seen:
        continue
    seen.add(identity)
    candidates = [Path((record.get("link") or {}).get("source") or "/nonexistent")]
    if os.environ.get("MAMBA_ROOT_PREFIX"):
        candidates.append(Path(os.environ["MAMBA_ROOT_PREFIX"]) / "pkgs" / identity)
    for source in dict.fromkeys(candidates):
        info = source / "info"
        texts = ([info / "license.txt"] if (info / "license.txt").is_file() else []) + sorted(
            path for path in (info / "licenses").rglob("*") if path.is_file()
        )
        print(f"CONDA NOTICE {identity}: {[str(path.relative_to(info)) for path in texts] or 'none in local cache'}")
        if texts:
            break

expected = {
    "LICENSE": repo / "LICENSE",
    "assets/fonts/OFL.txt": repo / "assets/fonts/OFL.txt",
    "assets/fonts/NotoSansArabic-LICENSE.txt": repo / "assets/fonts/NotoSansArabic-LICENSE.txt",
    "licenses/ImGui.txt": repo / "third_party/imgui/LICENSE.txt",
    "licenses/miniz.txt": repo / "third_party/miniz/LICENSE",
    "licenses/nlohmann-json.txt": repo / "third_party/nlohmann/LICENSE.MIT",
    "licenses/portable-file-dialogs.txt": repo / "third_party/pfd/COPYING",
    "licenses/LunaSVG.txt": repo / "third_party/lunasvg/LICENSE",
    "licenses/PlutoVG.txt": repo / "third_party/lunasvg/plutovg/LICENSE",
    "licenses/PlutoVG-FreeType.txt": repo / "third_party/lunasvg/plutovg/source/FTL.TXT",
}
assert len(occt) == 1, f"Expected one shipped OCCT prefix, got {occt}"
for name in ("LICENSE_LGPL_21.txt", "OCCT_LGPL_EXCEPTION.txt"):
    texts = sorted(next(iter(occt)).rglob(name))
    print(f"OCCT NOTICE {name}: {[str(path.relative_to(next(iter(occt)))) for path in texts]}")
    assert texts and len({path.read_bytes() for path in texts}) == 1, f"Missing or conflicting installed OCCT copies of {name}: {texts}"
    expected[f"licenses/OCCT/{name}"] = texts[0]

failures = []
for archive, root in ((plain, "BreezeCAD"), (beta, "BreezeCAD-beta/program")):
    with tarfile.open(archive) as package:
        for name, source in expected.items():
            member = f"{root}/{name}"
            try:
                raw = package.extractfile(member)
            except KeyError:
                failures.append(f"{archive.name}: missing {member}")
                continue
            if raw is None or raw.read() != source.read_bytes():
                failures.append(f"{archive.name}: {member} differs from {source.name}")
        print(f"NOTICE CHECK {archive.name}: compared {len(expected)} exact sources")
if failures:
    for failure in failures:
        print(f"::error title=Linux archive notices::{failure}")
    raise SystemExit(1)
PY
fi
