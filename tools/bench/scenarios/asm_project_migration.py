"""Packaged CLI, then the same GUI readback and exports as the #235 control."""
import hashlib
import json
import os
import subprocess
from zipfile import ZipFile

from _asm import check
import asm_m8_iso4032 as control


def invoke(*args, ok=True):
    result = subprocess.run([os.environ["BZ_BIN"], *args], capture_output=True,
                            timeout=90, text=True, env={**os.environ, "BZ_SCREENSHOT": "probe.ppm:10"})
    print("migrator", args, result.returncode, result.stdout, result.stderr[-500:], flush=True)
    check((result.returncode == 0) == ok, "unexpected migration exit status")
    report = json.loads(result.stdout)
    check(report["ok"] == ok and (ok or report["error"]), "missing outcome")
    return report


def recipe(path):
    with ZipFile(path) as archive:
        return json.loads(archive.read("document.json"))


def rewrite(path, document):
    with ZipFile(path) as archive:
        entries = {name: archive.read(name) for name in archive.namelist()}
    entries["document.json"] = json.dumps(document).encode()
    with ZipFile(path, "w") as archive:
        for name, data in entries.items():
            archive.writestr(name, data)


def migrate(shaft, nut, pair):
    originals = [shaft, nut, pair]
    reference = [recipe(p) for p in originals]
    for part in (shaft, nut):
        data = recipe(part)
        thread = data["features"][-1]
        check(thread["type"] == "thread" and thread.pop("profile") == "metric60", "bad fixture")
        rewrite(part, data)

    def hashes():
        return {p: hashlib.sha256(p.read_bytes()).hexdigest() for p in originals}

    before = hashes()
    root = pair.parent
    output = root / "Новая копия"
    entries = set(root.iterdir())
    analysis = invoke("--project-analyze", pair)
    check(analysis["changes"] == 2 and hashes() == before and set(root.iterdir()) == entries,
          "analysis changed the source or missed a thread")
    report = invoke("--project-migrate", pair, output)
    check(report["changes"] == 2 and hashes() == before, "source changed during migration")
    copied = [output / p.name for p in originals]
    check([recipe(p) for p in copied] == reference, "changed more than the two profiles")
    again = output / "repeat"
    check(invoke("--project-migrate", copied[-1], again)["changes"] == 0, "rule ran twice")
    check(hashes() == before and not again.exists(), "unexpected rewrite")
    for p in originals:
        p.rename(p.with_suffix(".offline"))
    return copied


def run(new):
    control.run(new, migrate)
