"""An XML parser must recover the actual component name in a 3MF export."""
from pathlib import Path
from tempfile import TemporaryDirectory
from xml.etree import ElementTree
from zipfile import ZipFile

from _asm import check, make_plate


def run(new):
    with TemporaryDirectory(prefix="asm-3mf-") as root:
        plate = make_plate(new(), root, name="A&B")
        b = new()
        b.run("assembly.new")
        item = b.run("assembly.place", file=plate)
        check("&" in item["name"], "test requires an ampersand in the component name")
        dest = Path(root) / "result.3mf"
        b.run("doc.export", path=str(dest))
        with ZipFile(dest) as archive:
            model = ElementTree.fromstring(archive.read("3D/3dmodel.model"))
        names = [obj.attrib["name"] for obj in model.findall(".//{*}object")]
        check(names == [item["name"]], f"3MF names changed: {names}")
        b.run("doc.close", discard_changes=True)
