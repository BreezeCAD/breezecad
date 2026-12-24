#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Ship only notices belonging to the Linux binaries selected by the packager."""

import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import sys
import tarfile
from urllib.request import urlopen
import zipfile


def copy_vendored(repo, app, notices):
    shutil.copyfile(repo / "LICENSE", app / "LICENSE")
    for name, source in {
        "ImGui.txt": "imgui/LICENSE.txt",
        "miniz.txt": "miniz/LICENSE",
        "nlohmann-json.txt": "nlohmann/LICENSE.MIT",
        "portable-file-dialogs.txt": "pfd/COPYING",
        "LunaSVG.txt": "lunasvg/LICENSE",
        "PlutoVG.txt": "lunasvg/plutovg/LICENSE",
        "PlutoVG-FreeType.txt": "lunasvg/plutovg/source/FTL.TXT",
    }.items():
        shutil.copyfile(repo / "third_party" / source, notices / name)

    stb = (repo / "third_party/stb/stb_image.h").read_bytes()
    start = stb.index(b"This software is available under 2 licenses")
    (notices / "stb.txt").write_bytes(stb[start:stb.index(b"*/", start)])
    qr = (repo / "third_party/qrcodegen/qrcodegen.cpp").read_bytes()
    (notices / "qrcodegen.txt").write_bytes(qr[:qr.index(b"*/") + 2])
    for extension in ("c", "h"):
        mono = (repo / f"third_party/monocypher/monocypher.{extension}").read_bytes()
        (notices / f"Monocypher-{extension}.txt").write_bytes(mono.split(b"\n\n", 1)[0] + b"\n")


def copy_occt(libraries, notices):
    libraries_by_root = {}
    for path in libraries:
        if path.name.startswith("libTK"):
            libraries_by_root.setdefault(path.resolve().parent.parent, []).append(path)
    verified = set()
    for root, paths in sorted(libraries_by_root.items()):
        found = 0
        for name in ("LICENSE_LGPL_21.txt", "OCCT_LGPL_EXCEPTION.txt"):
            candidates = sorted((root / "share/doc").glob(f"opencascade*/{name}"))
            if not candidates and (root / name).is_file():
                candidates = [root / name]
            if not candidates:
                if (root / "occt-build.txt").is_file():
                    raise ValueError(f"{root}: missing installed OCCT notice {name}")
                print(f"package-linux: external OCCT at {root} has no installed {name}", file=sys.stderr)
                continue
            destination = notices / "OCCT" / name
            destination.parent.mkdir(exist_ok=True)
            text = candidates[0].read_bytes()
            if any(path.read_bytes() != text for path in candidates[1:]) or (
                destination.exists() and destination.read_bytes() != text
            ):
                raise ValueError(f"conflicting installed OCCT notices for {name}")
            destination.write_bytes(text)
            found += 1
        if found == 2:
            verified.update(paths)
    return verified


def conda_archive(record, stage):
    name, url, digest = (record.get(key, "") for key in ("fn", "url", "sha256"))
    if not re.fullmatch(r"[A-Za-z0-9_.+\-]+(?:\.conda|\.tar\.bz2)", name):
        raise ValueError(f"invalid Conda package filename for {record['name']}")
    if not re.fullmatch(r"[a-f0-9]{64}", digest):
        raise ValueError(f"missing package SHA-256 for {name}")
    link_source = (record.get("link") or {}).get("source")
    root = os.environ.get("MAMBA_ROOT_PREFIX")
    local_archives = []
    if link_source:
        local_archives.append(Path(link_source).parent / name)
    if root:
        local_archives.append(Path(root) / "pkgs" / name)
    cache = Path(os.environ.get("RUNNER_TEMP", stage)) / "breeze-linux-license-archives" / digest
    local_archives.append(cache / name)
    archive = next((path for path in local_archives if path.is_file()), None)
    if archive:
        data = archive.read_bytes()
    elif os.environ.get("GITHUB_ACTIONS") == "true" and url in (
        f"https://conda.anaconda.org/conda-forge/{platform}/{name}"
        for platform in ("linux-64", "noarch")
    ):
        # An environment-cache hit leaves out info/licenses. Reopen the exact
        # distribution archive that installed this library, without installing it.
        with urlopen(url, timeout=20) as response:
            data = response.read((record.get("size") or 64 * 1024 * 1024) + 1)
    else:
        message = f"original Conda archive unavailable for {name}"
        if os.environ.get("GITHUB_ACTIONS") == "true":
            raise ValueError(message)
        print(f"package-linux: {message}", file=sys.stderr)
        return None
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Conda package SHA-256 mismatch for {name}")
    if archive is None:
        cache.mkdir(parents=True, exist_ok=True)
        (cache / name).write_bytes(data)
    return data


def copy_conda_notices(repo, prefix, libraries, notices, stage):
    owners = {}
    for source in sorted((prefix / "conda-meta").glob("*.json")):
        record = json.loads(source.read_text())
        for path in record.get("files", ()):
            if path.startswith("lib/"):
                owners.setdefault(prefix / path, {})[source] = record
    packages = {}
    for lib in libraries:
        matches = owners.get(lib.resolve()) or owners.get(lib)
        if matches:
            if len(matches) != 1:
                raise ValueError(f"multiple Conda owners for the bundled library {lib}")
            ((source, record),) = matches.items()
            packages[source.stem] = record
        elif os.environ.get("GITHUB_ACTIONS") == "true":
            raise ValueError(f"no Conda package owns the bundled library {lib}")
    for identity, record in sorted(packages.items()):
        data = conda_archive(record, stage)
        if data is None:
            continue
        if record["fn"].endswith(".conda"):
            with zipfile.ZipFile(io.BytesIO(data)) as z:
                metadata, = [n for n in z.namelist() if n.startswith("info-") and n.endswith(".tar.zst")]
                data = subprocess.run(["zstd", "-dc"], input=z.read(metadata), capture_output=True, check=True).stdout
        with tarfile.open(fileobj=io.BytesIO(data)) as tar:
            copied = 0
            for entry in tar:
                path = PurePosixPath(entry.name)
                if len(path.parts) > 2 and path.parts[:2] == ("info", "licenses"):
                    relative = Path(*path.parts[1:])
                elif path == PurePosixPath("info/license.txt"):
                    relative = Path("license.txt")
                else:
                    continue
                if not entry.isfile() or ".." in relative.parts:
                    continue
                destination = notices / "conda" / identity / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(tar.extractfile(entry).read())
                copied += 1
        if not copied:
            # The GCC runtime subpackages declare the license in their recipe
            # without embedding the texts. These are verbatim from GCC 16.2.0
            # (gcc-mirror/gcc commit 78d4ac73dd391005b895a6148cd9831e28e1208b).
            if record["name"] not in ("libgcc", "libstdcxx") or record.get("license") != "GPL-3.0-only WITH GCC-exception-3.1":
                raise ValueError(f"no license files in Conda archive {record['fn']}")
            destination = notices / "conda" / identity
            destination.mkdir(parents=True, exist_ok=True)
            for name in ("COPYING3", "COPYING.RUNTIME"):
                shutil.copyfile(repo / "scripts/licenses/gcc-runtime" / name, destination / name)
            print(f"package-linux: {identity}: copied the two original GCC runtime license texts")
        else:
            print(f"package-linux: {identity}: copied {copied} notice files")


def main():
    repo, app, manifest = map(Path, sys.argv[1:])
    libraries = [Path(line) for line in manifest.read_text().splitlines()]
    notices = app / "licenses"
    notices.mkdir()
    copy_vendored(repo, app, notices)
    occt = copy_occt(libraries, notices)
    other_libraries = [path for path in libraries if path not in occt]
    if prefix := os.environ.get("CONDA_PREFIX"):
        copy_conda_notices(repo, Path(prefix), other_libraries, notices, manifest.parent)
    elif other_libraries and os.environ.get("GITHUB_ACTIONS") == "true":
        raise ValueError("CONDA_PREFIX is needed to identify the remaining Linux package libraries")


if __name__ == "__main__":
    main()
