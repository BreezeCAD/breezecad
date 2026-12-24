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
: > "$stage/shipped-libraries"
copied=0
while read -r name path; do
    is_system "$name" && continue
    [ -f "$path" ] || { echo "::error title=package-linux::not found: $name"; exit 1; }
    cp -L "$path" "$app/lib/$name"
    printf '%s\n' "$path" >> "$stage/shipped-libraries"
    copied=$((copied + 1))
done < <(ldd "$app/breezecad" | awk '/=>/ && $3 ~ /^\// {print $1, $3}')
echo "package-linux: $copied libraries bundled"
python3 "$HERE/scripts/linux-package-notices.py" "$HERE" "$app" "$stage/shipped-libraries"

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
from hashlib import sha1, sha256
import io
import zipfile

runtime_owners = {
    "libbrotlicommon.so.1": "libbrotlicommon",
    "libbrotlidec.so.1": "libbrotlidec",
    "libexpat.so.1": "libexpat",
    "libfreetype.so.6": "libfreetype6",
    "libgcc_s.so.1": "libgcc",
    "libglfw.so.3": "glfw",
    "libpng16.so.16": "libpng",
    "libstdc++.so.6": "libstdcxx",
    "libz.so.1": "libzlib",
}
assert len(sonames) == 37, f"Changed payload: {sonames}"
assert {n for n in sonames if not n.startswith("libTK")} == runtime_owners.keys()
for soname, name in runtime_owners.items():
    linked = paths[soname]
    assert (owners.get(linked.resolve()) or owners[linked])["name"] == name
assert len(seen) == len(runtime_owners), seen

for rel, source in {
    "stb.txt": repo / "third_party/stb/stb_image.h",
    "qrcodegen.txt": repo / "third_party/qrcodegen/qrcodegen.cpp",
    "Monocypher-c.txt": repo / "third_party/monocypher/monocypher.c",
    "Monocypher-h.txt": repo / "third_party/monocypher/monocypher.h",
}.items():
    expected_content = source.read_bytes()
    for archive, root in ((plain, "BreezeCAD"), (beta, "BreezeCAD-beta/program")):
        with tarfile.open(archive) as package:
            content = package.extractfile(f"{root}/licenses/{rel}").read()
            assert content in expected_content, (archive, rel)
            assert b"Copyright" in content and len(content) >= 800, (archive, rel)
            if rel == "stb.txt":
                assert b"ALTERNATIVE A" in content and b"ALTERNATIVE B" in content
            if rel.startswith("Monocypher-"):
                assert b"BSD-2-Clause OR CC0-1.0" in content and b"NO EVENT" in content

for identity in sorted(seen):
    record = json.loads((conda / "conda-meta" / f"{identity}.json").read_text())
    source = (record.get("link") or {}).get("source")
    candidates = [
        Path(os.environ["RUNNER_TEMP"]) / "breeze-linux-license-archives" / record["sha256"] / record["fn"],
        Path(os.environ["MAMBA_ROOT_PREFIX"]) / "pkgs" / record["fn"],
    ]
    if source:
        candidates.append(Path(source).parent / record["fn"])
    data = next(path for path in candidates if path.is_file()).read_bytes()
    assert sha256(data).hexdigest() == record["sha256"]
    if record["fn"].endswith(".conda"):
        with zipfile.ZipFile(io.BytesIO(data)) as actual_package:
            names = actual_package.namelist()
            entry = next(name for name in names if name.startswith("info-"))
            metadata = subprocess.check_output(["zstd", "-d", "--stdout"], input=actual_package.read(entry))
    else:
        metadata = data
    with tarfile.open(fileobj=io.BytesIO(metadata)) as original:
        exact = {
            m.name.removeprefix("info/"): original.extractfile(m).read()
            for m in original.getmembers()
            if m.isfile() and (m.name.startswith("info/licenses/") or m.name == "info/license.txt")
        }
    if not exact:
        assert record["name"] in ("libgcc", "libstdcxx") and record["license"] == "GPL-3.0-only WITH GCC-exception-3.1"
        upstream_git_blobs = {
            "COPYING3": "94a9ed024d3859793618152ea559a168bbcbb5e2",
            "COPYING.RUNTIME": "e1b3c69c179dfaff5744ea4bf853e6b0d90c9ef9",
        }
        exact = {name: (repo / "scripts/licenses/gcc-runtime" / name).read_bytes() for name in upstream_git_blobs}
        for name, body in exact.items():
            assert sha1(f"blob {len(body)}\0".encode() + body).hexdigest() == upstream_git_blobs[name], name
    for archive, root in ((plain, "BreezeCAD"), (beta, "BreezeCAD-beta/program")):
        directory = f"{root}/licenses/conda/{identity}/"
        with tarfile.open(archive) as package:
            from_archive = {
                m.name.removeprefix(directory): package.extractfile(m).read()
                for m in package.getmembers()
                if m.isfile() and m.name.startswith(directory)
            }
        assert from_archive == exact, (archive.name, identity)
    print(f"CONDA BYTE CHECK {identity}: {len(exact)} original files in both archives")
PY
fi

if [[ "${GITHUB_EVENT_NAME:-}" == pull_request &&
      "${GITHUB_HEAD_REF:-}" == fix/linux-package-notices-20261224 && "$BETA" == --beta ]]; then
    control_dir="$(mktemp -d)"
    control_script="$(mktemp "$HERE/scripts/.linux-package-before.XXXXXX")"
    trap 'rm -rf -- "$control_dir"; rm -f -- "$control_script"' EXIT
    baseline=fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b
    git -C "$HERE" cat-file -e "$baseline:scripts/package-linux.sh" 2>/dev/null ||
        git -C "$HERE" fetch --no-tags --depth=1 origin "$baseline"
    git -C "$HERE" show "$baseline:scripts/package-linux.sh" > "$control_script"
    bash "$control_script" "$BIN" "$control_dir"
    bash "$control_script" "$BIN" "$control_dir" --beta
    python3 - "$control_dir" "$OUT" <<'PY'
import hashlib
from pathlib import Path
import sys
import tarfile

def contents(path):
    with tarfile.open(path) as archive:
        return {
            item.name: (
                item.type, item.mode, item.linkname,
                hashlib.file_digest(archive.extractfile(item), "sha256").hexdigest() if item.isfile() else None,
            )
            for item in archive
        }

before, after = map(Path, sys.argv[1:])
for filename, root in (
    ("BreezeCAD-linux.tar.gz", "BreezeCAD"),
    ("BreezeCAD-beta-linux.tar.gz", "BreezeCAD-beta/program"),
):
    a, b = contents(before / filename), contents(after / filename)
    changed = sorted(name for name in a if a[name] != b.get(name))
    extra = sorted(b.keys() - a.keys())
    assert not changed, (filename, changed[:20])
    assert f"{root}/LICENSE" in extra and all(
        name == f"{root}/LICENSE" or name == f"{root}/licenses" or name.startswith(f"{root}/licenses/")
        for name in extra
    ), (filename, extra)
    print(f"PACKAGE A/B {filename}: {len(a)} unchanged entries, {len(extra)} additions under LICENSE and licenses")
PY
fi
