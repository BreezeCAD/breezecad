"""A refused assembly Save As keeps the edited part and links until retry."""
from math import pi
from pathlib import Path
from tempfile import TemporaryDirectory

from _asm import check, comp, make_plate


def check_edit(b):
    b.run("assembly.edit_in_place", component=1)
    b.settle()
    volume = b.run("part.properties")["volume_mm3"]
    check(abs(volume - (80 * 50 - 2 * pi * 4**2) * 17) < 1e-5, f"wrong part volume: {volume}")
    b.run("assembly.return_to_assembly")
    b.settle()


def run(new):
    with TemporaryDirectory(prefix="asm-save-retry-") as root:
        source, dest = Path(root) / "source", Path(root) / "copy"
        source.mkdir()
        dest.mkdir()
        part = Path(make_plate(new(), source, t=13))
        original, target = source / "source.bzc", dest / "copy.bzc"
        b = new()
        b.run("assembly.new")
        b.run("assembly.place", file=str(part))
        b.run("doc.save", path=str(original))
        baseline = original.read_bytes(), part.read_bytes()
        link = comp(b, 1)["file"]
        b.run("assembly.edit_in_place", component=1)
        b.run("part.set_parameter", name="d5", value=17)
        b.settle()
        b.run("assembly.return_to_assembly")
        b.settle()
        target.mkdir()
        check("error" in b.try_run("doc.save", path=str(target)), "save into directory succeeded")
        check(comp(b, 1)["file"] == link, "failure retargeted the edited part")
        check_edit(b)
        check(list(dest.iterdir()) == [target], "failed copy left files behind")
        target.rmdir()
        b.run("doc.save", path=str(target))
        b.run("doc.close", discard_changes=True)
        check(baseline == (original.read_bytes(), part.read_bytes()), "source files changed")
        b = new()
        b.run("app.open", path=str(target))
        b.settle()
        check_edit(b)
        b.run("doc.close", discard_changes=True)
