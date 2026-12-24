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
    roots = {path.resolve().parent.parent for path in libraries if path.name.startswith("libTK")}
    for root in sorted(roots):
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
        print(f"package-linux: original archive unavailable for {name}", file=sys.stderr)
        return None
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"Conda package SHA-256 mismatch for {name}")
    if archive is None:
        cache.mkdir(parents=True, exist_ok=True)
        (cache / name).write_bytes(data)
    return data


def copy_conda_notices(prefix, libraries, notices, stage):
    owners = {}
    for source in sorted((prefix / "conda-meta").glob("*.json")):
        record = json.loads(source.read_text())
        for path in record.get("files", ()):
            if path.startswith("lib/"):
                owners[prefix / path] = source, record
    packages = {}
    for lib in libraries:
        owner = owners.get(lib.resolve()) or owners.get(lib)
        if owner:
            source, record = owner
            packages[source.stem] = record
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
                raise ValueError(f"no license files in Conda archive {record['fn']}")
            print(f"package-linux: {identity}: copied {copied} notice files")


def main():
    repo, app, manifest = map(Path, sys.argv[1:])
    libraries = [Path(line) for line in manifest.read_text().splitlines()]
    notices = app / "licenses"
    notices.mkdir()
    copy_vendored(repo, app, notices)
    copy_occt(libraries, notices)
    if prefix := os.environ.get("CONDA_PREFIX"):
        copy_conda_notices(Path(prefix), libraries, notices, manifest.parent)


if __name__ == "__main__":
    main()
