"""BC-S2/S4: реальные ПКМ-меню и линии при входе в новый/старый эскиз."""
import tempfile
from pathlib import Path

from _common import *


def editor_select(b):
    for _ in range(3):
        if b.state().get("sketch_tool") == "Выбор":
            return
        b.key("Escape")
        b.settle()
    check(b.state().get("sketch_tool") == "Выбор", "не вернулись к выбору")


def draw_line(b, p, q, style=None):
    if b.state().get("sketch_tool") != "Отрезок":
        b.click("sketch.line")
    if style:
        b.click(f"choice:line-style|{style}")
    b.click_sketch(*p)
    b.move_sketch(*q)
    b.click_sketch(*q)
    b.settle()
    editor_select(b)


def normal(l):
    return not l.get("construction") and not l.get("centerline")


def edit_named(b, name):
    b.click(f"tree:{name}", double=True)
    b.settle()
    check(b.state().get("mode") == "sketch", f"не открыт эскиз {name}")


def line_state(new):
    b = new()
    new_part(b)
    # Creating a new document finishes the active sketch; create the
    # alternate tab before editing, then switch without EndEditing.
    first_tab = next(d["index"] for d in b.run("app.documents") if d["active"])
    other_tab = b.run("app.new_part")["index"]
    b.settle()
    check(other_tab != first_tab, "вспомогательная вкладка не создана")
    b.run("app.activate", index=first_tab)
    b.settle()
    start_sketch_on_xy(b)
    first = last_sketch(b)
    draw_line(b, (-22, -9), (-7, -3), "Вспомогательная")
    draw_line(b, (-24, 8), (-9, 15))
    recorded = b.run("sketch.get", sketch=first["id"])
    check(len(recorded["lines"]) == 2 and all(l.get("construction") for l in recorded["lines"]),
          "в пределах одного эскиза тип линии не сохранился")
    finish_sketch(b)

    start_sketch_on_xy(b)
    second = last_sketch(b)
    draw_line(b, (3, -15), (16, -8))
    check(normal(b.run("sketch.get", sketch=second["id"])["lines"][0]),
          "новый эскиз продолжил вспомогательной вместо основной")
    draw_line(b, (10, 4), (23, 12), "Осевая")
    check(b.run("sketch.get", sketch=second["id"])["lines"][-1].get("centerline"),
          "выбор осевой не действовал в текущем эскизе")
    finish_sketch(b)

    edit_named(b, first["name"])
    draw_line(b, (7, -21), (21, -19))
    edited = b.run("sketch.get", sketch=first["id"])
    check(len(edited["lines"]) == 3 and edited["lines"][:2] == recorded["lines"] and normal(edited["lines"][-1]),
          "повторное редактирование не сбросило тип или изменило прежние линии")
    b.key("ctrl+z")
    b.settle()
    check(b.run("sketch.get", sketch=first["id"])["lines"] == recorded["lines"], "отмена изменила прежние линии")
    b.key("ctrl+y")
    b.settle()
    check(b.run("sketch.get", sketch=first["id"])["lines"] == edited["lines"], "повтор не вернул линию")

    # Returning to a sketch in a different document tab is another boundary.
    b.click("sketch.line")
    b.click("choice:line-style|Вспомогательная")
    b.run("app.activate", index=other_tab)
    b.settle()
    check(b.state().get("mode") == "model", "не переключились на заранее созданную вкладку")
    b.run("app.activate", index=first_tab)
    b.settle()
    state = b.state()
    check(state.get("mode") == "sketch" and state.get("sketch", {}).get("name") == first["name"],
          "app.activate не вернул ещё открытый эскиз")
    draw_line(b, (7, 22), (21, 19))
    check(normal(b.run("sketch.get", sketch=first["id"])["lines"][-1]), "тип линии протёк при переключении вкладок")
    finish_sketch(b)


def line_from(b, sketch, line_id):
    return next(l for l in b.run("sketch.get", sketch=sketch)["lines"] if l["id"] == line_id)


def right_line(b, sk, line):
    b.click_sketch(*mid(line_from(b, sk, line)), button=3)
    b.settle()
    check(b.state().get("popup_open"), "ПКМ по прямой не открыл контекстное меню")


def contexts(new):
    b = new()
    new_part(b)
    s = b.run("sketch.create", name="Контекст")
    sk = s["id"]
    b.run("sketch.add", sketch=sk, items=[
        {"type": "line", "from": [-34, -22], "to": [-14, -11], "dimensions": False},
        {"type": "line", "from": [4, -27], "to": [23, -15], "dimensions": False},
        {"type": "line", "from": [13, 14], "to": [28, 27], "dimensions": False},
        {"type": "circle", "center": [-24, 18], "radius": 4, "dimensions": False},
    ])
    edit_named(b, "Контекст")
    before = b.run("sketch.get", sketch=sk)
    a, d, e = (l["id"] for l in before["lines"])
    right_line(b, sk, a)
    check(b.find("menu:Горизонтальность") and b.find("menu:Вертикальность"), "нет осевых ограничений")
    check(not b.find("menu:Параллельность"), "парные команды при выборе одной линии")
    b.click("menu:Горизонтальность")
    b.settle()
    after = b.run("sketch.get", sketch=sk)
    check(any(c["type"] == "horizontal" and c["refs"] == [a] for c in after["constraints"]),
          "ПКМ не создал ограничение горизонтальности")
    l = line_from(b, sk, a)
    check(abs(l["from"][1] - l["to"][1]) < 1e-6, "ограничение не выровняло линию")
    b.key("ctrl+z")
    b.settle()
    check(b.run("sketch.get", sketch=sk)["constraints"] == before["constraints"], "отмена ПКМ не восстановила зависимости")
    b.key("ctrl+y")
    b.settle()
    check(b.run("sketch.get", sketch=sk)["constraints"] == after["constraints"], "повтор ПКМ не восстановил зависимости")

    b.click_sketch(*mid(line_from(b, sk, d)))
    b.click_sketch(*mid(line_from(b, sk, e)), held=("Control_L",))
    right_line(b, sk, e)
    for label in ("Параллельность", "Перпендикулярность", "На одной прямой"):
        check(b.find(f"menu:{label}"), f"не показано парное ограничение {label}")
    b.click("menu:Параллельность")
    b.settle()
    parallel = b.run("sketch.get", sketch=sk)
    check(any(c["type"] == "parallel" and set(c["refs"]) == {d, e} for c in parallel["constraints"]),
          "парное ограничение ПКМ не добавлено")

    b.click_sketch(-28, 18, button=3)  # окружность, а не её центр
    b.settle()
    check(not b.find("menu:Горизонтальность") and not b.find("menu:Параллельность"),
          "выравнивание линии доступно для окружности")
    b.key("Escape")
    b.settle()

    # Lock both endpoints of a tilted line: adding horizontal must be refused
    # without a new history step or changes to its position.
    locked = line_from(b, sk, d)
    for endpoint in (locked["start"], locked["end"]):
        b.run("sketch.constrain", sketch=sk, type="fix", refs=[endpoint])
    b.settle()
    locked_before = b.run("sketch.get", sketch=sk)
    right_line(b, sk, d)
    b.click("menu:Горизонтальность")
    b.settle()
    got = b.run("sketch.get", sketch=sk)
    check(got["lines"] == locked_before["lines"] and got["constraints"] == locked_before["constraints"],
          "противоречивое ограничение изменило эскиз")
    finish_sketch(b)
    with tempfile.TemporaryDirectory(prefix="sketch-feedback-") as directory:
        path = str(Path(directory) / "context.bzc")
        b.run("doc.save", path=path)
        b.run("doc.close", discard_changes=True)
        b.run("app.open", path=path)
        b.settle()
        reopened = b.run("sketch.get", sketch=sk)
        check(reopened["lines"] == got["lines"] and reopened["constraints"] == got["constraints"],
              "ограничения ПКМ не пережили сохранение и открытие")


def run(new):
    line_state(new)
    contexts(new)
