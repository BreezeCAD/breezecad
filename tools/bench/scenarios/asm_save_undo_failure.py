"""A failed write in a different tab must leave assembly undo and redo usable."""
from pathlib import Path
from tempfile import TemporaryDirectory

from _asm import check, make_plate


def run(new):
    with TemporaryDirectory(prefix="asm-save-undo-") as root:
        folder = Path(root)
        part = Path(make_plate(new(), folder, t=13))
        assembly = folder / "plate-assembly.bzc"
        b = new()
        b.run("assembly.new")
        cid = b.run("assembly.place", file=str(part), at=[0, 0, 0])["id"]
        b.run("doc.save", path=str(assembly))
        before = part.read_bytes()
        b.run("assembly.edit_in_place", component=cid)
        b.run("part.set_parameter", name="d5", value=17)
        b.settle()
        b.run("assembly.return_to_assembly")
        b.settle()

        def thickness(expected):
            # Measure the two actual faces. Display bounds can include meshing deflection.
            def plane_z(sign):
                plane, = b.run("assembly.faces", component=cid, kind="plane", normal=[0, 0, sign])["faces"]
                return plane["point"][2]

            actual = plane_z(1) - plane_z(-1)
            print(f"plate thickness {actual:.6f} mm, expected {expected}", flush=True)
            check(abs(actual - expected) < 1e-4, f"expected {expected} mm, got {actual}")

        thickness(17)
        b.run("app.new_part")
        busy = b.try_run("doc.save", path=str(part))
        print("busy path", busy, flush=True)
        check("error" in busy and part.read_bytes() == before, "overwrote a busy part")
        b.run("doc.save", path=str(folder / "free.bzc"))
        b.run("doc.close")
        b.run("app.activate", index=0)
        b.settle()
        b.key("ctrl+s")
        b.settle()
        saved = part.read_bytes(), assembly.read_bytes()
        check(saved[0] != before and not b.state()["modified"], "Ctrl+S did not save the assembly and its part")

        # Refuse the real writer's temporary file without changing file permissions.
        b.run("app.new_part")
        blocker = Path(str(part) + ".saving")
        blocker.mkdir()
        refused = b.try_run("doc.save", path=str(part))
        print("writer refusal", refused, flush=True)
        check("error" in refused and str(folder) in refused["error"], f"expected a write failure: {refused}")
        blocker.rmdir()
        check(saved == (part.read_bytes(), assembly.read_bytes()), "failed write changed the saved files")
        b.run("app.activate", index=0)
        b.settle()
        print("undo", b.run("doc.undo"), flush=True)
        b.settle()
        thickness(13)
        print("redo", b.run("doc.redo"), flush=True)
        b.settle()
        thickness(17)
        check(saved == (part.read_bytes(), assembly.read_bytes()), "undo or redo wrote to disk")
