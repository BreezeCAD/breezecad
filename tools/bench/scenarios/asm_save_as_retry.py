"""A refused assembly Save As keeps the edited part and links until retry."""
from pathlib import Path
from tempfile import TemporaryDirectory

from _asm import check, comp, make_plate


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
        check(abs(comp(b, 1)["box"]["max"][2] - 17) < 1e-5, "edit lost on refusal")
        check(list(dest.iterdir()) == [target], "failed copy left files behind")
        target.rmdir()
        b.run("doc.save", path=str(target))
        b.run("doc.close", discard_changes=True)
        check(baseline == (original.read_bytes(), part.read_bytes()), "source files changed")
        b = new()
        b.run("app.open", path=str(target))
        b.settle()
        check(abs(comp(b, 1)["box"]["max"][2] - 17) < 1e-5, "retry lost the edit")
        b.run("doc.close", discard_changes=True)
