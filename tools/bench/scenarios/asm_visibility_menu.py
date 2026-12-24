"""Alt+V and the viewport context menu must only toggle the selected instance."""
from pathlib import Path
from tempfile import TemporaryDirectory

from _asm import check, make_plate


def run(new):
    with TemporaryDirectory(prefix="visibility-") as work:
        path = make_plate(new(), Path(work))
        b = new(settings={"uiScale": 1.0}, size=(1440, 900))
        b.run("assembly.new")
        first, second = [b.run("assembly.place", file=path, at=[x, 0, 0])["id"] for x in (0, 100)]
        b.settle()
        b.run("assembly.edit_in_place", component=first)
        b.run("assembly.return_to_assembly")

        def verify(label, visible):
            b.settle()
            parts = b.run("assembly.components")["components"]
            state = {p["id"]: p["visible"] for p in parts}
            print(label, state, flush=True)
            b.shot_png(label)
            check(state == {first: visible, second: True}, f"{label}: wrong instance or visibility")

        verify("both", True)
        for visible in (False, True):
            b.key("alt+v")
            verify("key-show" if visible else "key-hide", visible)
        for visible in (False, True):
            # Packaged builds have no ImGui item hooks. At 1x, row six in
            # ViewportPanel::ContextMenu follows the 10 px pad and five 28 px rows.
            x, y = 600, 300
            b.click_at(x, y, button=3)
            check(b.state()["popup_open"], "right click did not open a popup")
            b.shot_png("show-menu" if visible else "hide-menu")
            b.click_at(x + 65, y + 10 + 5 * 28 + 7)
            verify("menu-show" if visible else "menu-hide", visible)
        b.run("doc.close", discard_changes=True)
