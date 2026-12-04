# Карта зависимостей BreezeCAD для Refact

Проверенная основа: `Pre-next` `f9b9f56da2c5e2fc27c40172b9c9a8398b65712b`. Это снимок исходной структуры, а не утверждение о `next` или о состоянии будущих правок. При изменении маршрута обновлять эту карту в том же PR. Общее описание предметной области см. в [ARCHITECTURE.md](../ARCHITECTURE.md).

## Как читать

Стрелка `A → B` означает зависимость **потребителя A** от **поставщика B**. В таблице разделены прямые связи целей CMake и фактически встреченные прямые включения заголовков. Это разные графы: наличие заголовка в коде не делает его владельца прямым звеном линковки, а связь целей может не требовать прямых включений.

| Область и владелец | Прямые внутренние цели CMake | Прямые внутренние include |
|---|---|---|
| `core`: идентификаторы, математика, строки, ошибки | — | — |
| `sketch`: 2D-сущности, связи, решатель | `core` | `core` |
| `sheetmetal`: правила гиба, плоская выкройка, DXF | `core` | `core` |
| `document`: дерево операций, параметры, команды и undo, BZC | `core, sketch, sheetmetal` | `core, sketch, sheetmetal` |
| `drawing`: модель и файл чертежа, раскладка листа, PDF | `core, document` | `core, document` |
| `assembly`: компоненты, ограничения, решатель, BZA и связанные файлы | `core, document` | `core, document` |
| `kernel`: тела, история построения, выбор геометрических ссылок, OCCT | `document, assembly, sheetmetal` | `assembly, core, document, sheetmetal, sketch` |
| `modules`: хост, загрузчик, C ABI | `core, kernel` | `core, kernel` |
| `platform`: системный ввод, окно и файловые адаптеры | `core` | `core` |
| `render`: вьюпорт, выбор, отображение | `core, kernel` | `core, document, kernel` |
| `ui`: виджеты и тема ImGui | `core` | `core` |
| `app`: оболочка, сеансы, действия, редакторы, сценарии и оркестрация | `core, document, drawing, assembly, kernel, modules, render, ui, platform` | Все остальные области `src/` |

Источники: [подключение каталогов](../../src/CMakeLists.txt), файлы `CMakeLists.txt` внутри каждого каталога `src/<область>`. В таблицу не входят внешние цели, системные SDK, сторонние библиотеки и платформенные флаги; ключевые границы: OCCT в `kernel/render`, ImGui в `ui/app`, системные адаптеры в `platform`. Цели `app/platform/render/ui` подключаются при соответствующей настольной или мобильной сборке. Прямых циклов между областями в измеренном include-графе нет. Нельзя из этого делать вывод об отсутствии циклов между файлами внутри области, о скрытых включениях или о графе вызовов.

## Маршруты: от операции до результата

Файлы и имена функций здесь важнее номеров строк: после структурной правки путь можно найти через `git grep -n`.

### Сохранение детали и сборки

1. **Выбор цели.** Настольный диалог входит в [`Workspace::Save`](../../src/app/Workspace.cpp), публичная команда `doc.save` входит из [DocumentCommands.cpp](../../src/app/scripting/DocumentCommands.cpp), мобильный вход описан в [MobileLayout.cpp](../../src/app/mobile/MobileLayout.cpp). Общий `Workspace::SaveTo` отклоняет файл другой открытой вкладки до записи; после мобильного `SettledDocument` проверяет и изменившийся путь.
2. **Подготовка и запись.** [`SaveAssemblyWithParts`](../../src/app/assembly/InPlace.cpp) управляет операцией целиком. `WriteAssemblyParts` пишет изменённые детали и готовит ссылки, а `GatherBeside` собирает файлы возле нового BZA. Сериализаторы [AssemblyFile.cpp](../../src/assembly/AssemblyFile.cpp) и [BzcFile.cpp](../../src/document/BzcFile.cpp) не владеют состоянием вкладок.
3. **Публикация.** После записи сборки и `platform::FileWritten` функция `AdoptSavedPartPaths` применяет готовые ссылки к открытой сборке, истории и деталям, затем `SaveTo` помечает саму сборку сохранённой. На desktop удаляются новые копии при отказе по возможности; для обычного Save `PartWriteRollback` восстанавливает прежние детали при ошибке записи. Ошибка самого восстановления возвращает путь к резервной копии. Android SAF пишет у провайдера отдельно и этим путём не защищён. Для одиночной детали и чертежа остаётся [`Session::WriteFile`](../../src/app/Session.cpp).
4. **Автосохранение отдельно.** [Autosave.cpp](../../src/app/Autosave.cpp) читает текущий индекс, пишет следующий слот и применяет новый индекс из отдельного временного каталога. Только после этого сеанс запоминает номер сохранённой ревизии. [Operations.cpp](../../src/app/Operations.cpp) восстанавливает сеанс и решает, как закрывать изменённую вкладку. Обычное сохранение этот маршрут не проверяет.

### Чертёж

[DrawingEditor.cpp](../../src/app/drawing/DrawingEditor.cpp) применяет действия через [`DrawingState::Change`](../../src/app/drawing/DrawingState.cpp). Там же снимки `Undo/Redo`. [`DrawingViews::ModelFile`](../../src/app/drawing/DrawingViews.cpp) разрешает ссылку на документ модели; хранение и формат принадлежат [DrawingFile.cpp](../../src/drawing/DrawingFile.cpp). Когда меняется путь чертежа, проверять текущий документ, историю и повторное открытие: одинаковое относительное имя не доказывает тождество модели.

### Перестроение и публикация формы

Редактор либо команда передаёт изменение в [`Session::Execute` / `CommitInPlaceEdit`](../../src/app/Session.cpp). `Document` владеет параметрами, деревом и началом грязного диапазона. [`Model::RebuildSlice`](../../src/kernel/Model.cpp) владеет обходом истории, статусами и вызовами геометрии, а файлы `src/kernel/occt/` реализуют отдельные операции. Сеанс планирует синхронное и фоновое перестроение; оконный кадр в [Application.cpp](../../src/app/Application.cpp) вызывает `RebuildIfNeeded`, а [`Viewport::Sync`](../../src/render/Viewport.cpp) показывает результат по ревизии. Для приёмки отделять завершение потока от права опубликовать результат актуального запроса.

Для выдавливания до плоскости `Model::RebuildSlice` получает рабочую плоскость или грань и передаёт их в [`MakeExtrusion`](../../src/kernel/occt/Extrude.cpp). Для прямых стенок `StraightReachToPlane` рассчитывает путь по профилям и направлению; обрезка оставляет материал до целевой плоскости. Это не ветка уклона стенок или построения до кривой грани.

### UI и ввод

Действия ленты и клавиш регистрирует [AppActions.cpp](../../src/app/AppActions.cpp); редакторы находятся в `src/app/features/`, `src/app/sketch/` и других тематических каталогах. В мобильном сценарии [AndroidInput.cpp](../../src/app/android/AndroidInput.cpp) переводит системные указатели, [`TouchInput::Route1`](../../src/app/mobile/TouchInput.cpp) маршрутизирует их, а [Numpad.cpp](../../src/app/mobile/Numpad.cpp) рисует и регистрирует клавиши. Общий виджет не гарантирует общего маршрута для пальца и стилуса. Не протаскивать правила документа из ядра в ImGui, если они должны применяться и к командному входу.

## Воспроизведение графа

На базе: 501 отслеживаемый файл исходников под `src/`, 973 прямые межмодульные директивы, 32 уникальные пары. Запустить из корня нужного снимка:

```bash
git rev-parse HEAD
git grep -n -A3 'target_link_libraries' -- 'src/*/CMakeLists.txt'
python3 - <<'PY'
from collections import Counter
import os, re, subprocess

extensions = {'.c', '.cc', '.cpp', '.h', '.hpp', '.mm', '.m', '.swift', '.java'}
files = {
    os.fsdecode(p)
    for p in subprocess.check_output(['git', 'ls-files', '-z', 'src']).split(b'\0')
    if p and os.path.splitext(os.fsdecode(p))[1] in extensions
}
pattern = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
edges = Counter()
for source in sorted(files):
    owner = source.split('/')[1]
    with open(source, encoding='utf-8', errors='replace') as stream:
        for header in pattern.findall(stream.read()):
            for root in (os.path.dirname(source), 'src'):
                target = os.path.normpath(os.path.join(root, header))
                if target not in files:
                    continue
                dependency = target.split('/')[1]
                if owner != dependency:
                    edges[owner, dependency] += 1
                break
print(f'{len(files)} исходников, {sum(edges.values())} включений, {len(edges)} пар')
for (owner, dependency), count in sorted(edges.items()):
    print(f'{owner} → {dependency}: {count}')
PY
```

Метод проверяет только строковые `#include "…"`, разрешимые относительно файла или `src/`. Условные ветки не вычисляются; макросные включения, `<…>`, генерация, фактическое разрешение CMake и граф линковщика вне охвата. При сомнении проверять конкретный пресет и `compile_commands.json`.

## Правило сопровождения

- До изменения назвать вход, владельца инварианта, наблюдаемый результат и что остаётся неизменным при отказе. Не вводить параллельный механизм, пока не проверен существующий.
- Если меняются связи, показать новые/убранные стрелки и зачем они нужны. Если меняется путь выполнения, обновить ссылку и границу между подготовкой, записью, публикацией и отказом. Платформенный обход обозначать отдельно.
- Структурный перенос отделять от исправления поведения; у обоих есть проверяемый результат. Для критичной правки независимый контролёр проходит по штатному входу на итоговом SHA и пробует собственный контрпример.
- Для холодного чтения выдавать сценарий и вход, но не эту карту. Сравнить найденный читателем путь с картой только после его ответа: так мы проверяем читаемость исполнения, а не способность следовать подсказкам.
