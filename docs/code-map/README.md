# Карта исходников BreezeCAD

Снимок ветки `next` на коммите [`fa6b0d7`](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b), построен **Graphify 0.9.132** статическим разбором кода, без внешнего ИИ. Сборку BreezeCAD, тесты и workflow не запускали и не меняли.

**723 файла · 14 319 узлов · 40 493 связи · 503 группы.** 82% связей помечены Graphify как извлечённые, 18% как выведенные. Это карта для поиска, не доказательство того, что все вызовы происходят в рантайме.

## Где искать

| Зона | Код |
|---|---|
| Окно приложения, редакторы, команды | [src/app](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/app), [src/ui](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/ui) |
| Эскиз, ограничения и история операций | [src/sketch](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/sketch), [src/document](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/document) |
| Точная геометрия, OCCT и листовой металл | [src/kernel](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/kernel), [src/sheetmetal](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/sheetmetal) |
| Сборки, положение деталей, связи | [src/assembly](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/assembly), [src/app/assembly](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/app/assembly) |
| 3D-вид, подсветка, выбор и отрисовка | [src/render](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/render), [src/app/viewport](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/app/viewport) |
| Чертежи, виды, экспорт | [src/drawing](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/drawing) |
| Платформы, веб и подключаемые модули | [src/platform](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/platform), [src/web](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/web), [src/modules](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/src/modules) |
| Проверки, сценарии и инструменты | [tests](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/tests), [tools](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/tools), [scripts](https://github.com/BreezeCAD/breezecad/tree/fa6b0d76ca65654587d4a7d53489c9bb4b14ca5b/scripts) |

- [Отчёт Graphify](GRAPH_REPORT.md): группы связанных сущностей и самые заметные узлы.
- [Граф JSON в gzip](graph.json.gz): полный машинный индекс для локальных запросов.
- SHA-256 архива: `521b716be10f24cc62c6eafca4517ac54763dd4854061874f63d0e13daca952f`.

## Как пользоваться

Открой исходники на SHA снимка. Распакуй граф в `graphify-out/graph.json` рядом с исходниками, затем запускай команды из корня:

```bash
mkdir -p graphify-out
gzip -dc /path/to/graph.json.gz > graphify-out/graph.json
graphify def SetHoveredBody
graphify callers SetHoveredBody
graphify query "assembly hover selection" --budget 1500
```

Контрольный запрос нашёл объявление в `src/render/Viewport.h:127` и вызов в `src/app/assembly/AssemblyUi.cpp:1662`. Анализ также отметил пропуск графа в `Viewport.cpp`; уточняй важные связи по исходнику и обновляй снимок при смене SHA.

## Границы и обновление

Исходный набор: 519 файлов в `src`, 103 в `tests`, 53 в `tools`, 48 в `scripts`. Выбраны исходники и скрипты, без зависимостей сторонних разработчиков, сгенерированных файлов, тестовых данных и бинарных моделей. Внешние репозитории модулей не вошли. Четыре файла отмечены частичным разбором: `DrawingDxf.h`, `DrawingFile.h`, `DrawingPdf.h` и `Viewport.cpp`; ещё 56 файлов не дали символов. Отсутствие ребра не доказывает отсутствия вызова.

Для обновления взять чистый снимок нужного SHA, повторить статический `graphify update .` на том же наборе файлов, перепроверить контрольные запросы и заменить все три файла одной правкой. Не добавлять рабочие кэши, метаданные профиля или приватные данные.
