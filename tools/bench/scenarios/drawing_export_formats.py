"""The document command must never write STEP under a drawing extension."""
from pathlib import Path
from tempfile import TemporaryDirectory

from _asm import check, make_plate


def run(new):
    with TemporaryDirectory(prefix="drawing-export-") as tmp:
        root = Path(tmp)
        b = new()
        plate = make_plate(b, root)
        b.run("app.open", path=plate)
        for ext in ("dxf", "unknown"):
            dest = root / ("plate." + ext)
            reply = b.try_run("doc.export", path=str(dest))
            check("error" in reply and not dest.exists(), f"unexpected export to {ext}: {reply}")
        step = root / "plate.stp"
        b.run("doc.export", path=str(step))
        check(step.read_bytes().startswith(b"ISO-10303-21"), "STP alias changed")
        b.run("doc.close", discard_changes=True)

        fixture = Path(__file__).resolve().parents[3] / "tests/data/drawings/v1/a3-dimensions.bzd"
        b.run("app.open", path=str(fixture))
        b.settle()
        for filename, args in [("drawing.DXF", {}), ("explicit.dxf", {"format": "dxf"})]:
            dest = root / filename
            reply = b.run("doc.export", path=str(dest), **args)
            lines = [line.strip() for line in dest.read_bytes().splitlines()]
            check(reply["format"] == "dxf" and b"ENTITIES" in lines and b"LINE" in lines and lines[-1] == b"EOF",
                  f"invalid drawing DXF: {reply}")
        pdf = root / "drawing.pdf"
        b.run("doc.export", path=str(pdf))
        check(pdf.read_bytes().startswith(b"%PDF-"), "PDF regression")
        b.run("doc.close", discard_changes=True)
