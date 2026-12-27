<p align="center"><img src="docs/images/banner.png" alt="BreezeCAD — free parametric CAD" width="100%"></p>

<p align="center">
  <b><a href="https://github.com/BreezeCAD/breezecad/releases/tag/v0.2.6.2-beta">BreezeCAD 0.2.6.2 Beta — download:</a></b>
  <a href="https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-windows.zip"><b>Windows</b></a> ·
  <a href="https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-macos.zip"><b>macOS (experimental)</b></a> ·
  <a href="https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-linux.tar.gz"><b>Linux</b></a> ·
  <a href="https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-android-arm64-v8a.apk"><b>Android</b></a> ·
  <a href="https://github.com/BreezeCAD/breezecad/releases/tag/modules"><b>Modules</b></a> ·
  <a href="#build-from-source">Build from source</a> ·
  <a href="docs/ARCHITECTURE.md">Architecture</a> ·
  <a href="README.ru.md">Русский</a>
</p>

<p align="center">
  <img alt="License MPL-2.0" src="https://img.shields.io/badge/license-MPL--2.0-1D4ED8">
  <img alt="Platforms" src="https://img.shields.io/badge/platforms-Windows%20·%20Linux%20·%20macOS-1B1F24">
  <img alt="Status" src="https://img.shields.io/badge/status-early%20preview-E5484D">
</p>

**BreezeCAD** is a free, offline parametric CAD for parts you print, mill or
order. Sketch, constrain, extrude, drill and thread — in a familiar
Inventor-like ribbon that starts in a second and runs on an 8 GB laptop with
integrated graphics.

<p align="center"><img src="docs/images/model-light.png" alt="A flange with a counterbored hole pattern and an M30 thread" width="100%"></p>

## Why

- **Offline, always.** No account, no cloud, no telemetry. Your files stay yours.
- **Light.** One small download; opens instantly on modest hardware.
- **Familiar.** Ribbon, feature tree and dialogs work the way Inventor and
  КОМПАС-3D users expect; mouse and shortcut presets for both.
- **Open.** MPL-2.0. Read the code, change it, ship your own modules.

## What it does today

| Sketch | Model |
| --- | --- |
| Lines, arcs, circles, ellipses, splines, rectangles, slots, polygons, text | Extrude and revolve (join, cut, intersect), drag handles |
| Constraints and dimensions with a live solver, degrees of freedom | Holes: simple, counterbore, countersink |
| Trim, extend, split, fillet, offset, move, rotate, scale, mirror, patterns | Fillet, chamfer, loft, sweep, coil |
| Project body edges into the sketch | **Modelled ISO metric threads** on shafts and in holes |
| | Work planes and axes, rectangular / circular patterns, mirror |
| | Section view, measure, mass properties, **interference check** |
| | Export STEP, STL, 3MF · own `.bzc` file format |

<table>
<tr>
<td width="50%"><img src="docs/images/sketch.png" alt="A fully dimensioned sketch"><br><sub>Sketch with tangencies and driving dimensions</sub></td>
<td width="50%"><img src="docs/images/thread.png" alt="Thread panel"><br><sub>Thread: click a shaft or a hole, the size is detected (M30×3.5)</sub></td>
</tr>
<tr>
<td width="50%"><img src="docs/images/model-dark.png" alt="Dark theme"><br><sub>Light and dark themes, interface scale for any screen</sub></td>
<td width="50%" valign="top">

**Status.** Early preview: the part modeller is usable, assemblies and
drawings are not there yet. Expect rough edges — and please
[report them](https://github.com/BreezeCAD/breezecad/issues).

**Languages.** The interface is Russian today; translations are plain JSON
catalogs — see [`translations/`](translations/README.md).

</td>
</tr>
</table>

## On a phone (Android, beta)

The whole modeller on an Android phone, laid out for the thumbs: commands on the
right, the tree and the tool's settings on the left, a drop-shaped cursor whose tip
never hides the point you work on, and a numpad for values. Get
[`BreezeCAD-android-arm64-v8a.apk`](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-android-arm64-v8a.apk) (ARM 64-bit, Android 9+): open the link on the
phone, allow installing from that source; a new build installs over the old one.

<p align="center"><img src="docs/images/android-model.png" alt="BreezeCAD on an Android phone: a flange in the 3D view" width="100%"></p>

<table>
<tr>
<td width="50%"><img src="docs/images/android-hole.png" alt="Editing a hole on the phone"><br><sub>An operation open: its modes as icons over the view, ✓ turns green when it is ready</sub></td>
<td width="50%"><img src="docs/images/android-sketch.png" alt="Sketching with the drop cursor"><br><sub>Sketching with the drop cursor: drag the round end, the tip draws</sub></td>
</tr>
</table>

## Download

The newest numbered beta is **[BreezeCAD 0.2.6.2 Beta](https://github.com/BreezeCAD/breezecad/releases/tag/v0.2.6.2-beta)** (26 December 2026). Offline installers, portable Windows/Linux packages and two Android APKs are available. [SHA-256 checksums](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/SHA256SUMS.txt).

| System | Download | Status |
| --- | --- | --- |
| Windows 10/11, x86_64 | [ZIP](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-windows.zip) · [Offline installer](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-Setup-offline.exe) | 0.2.6.2 Beta |
| Linux x86_64 | [tar.gz](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-linux.tar.gz) · [Offline installer](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-Setup-linux-offline) | 0.2.6.2 Beta |
| Android 9+ | [ARM64](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-android-arm64-v8a.apk) · [x86_64](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-android-x86_64.apk) | 0.2.6.2 Beta; physical ARM testing ongoing |
| macOS 15+ (Apple Silicon) | [ZIP](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-macos.zip) · [DMG](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/BreezeCAD-macos.dmg) · [SHA-256](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.2-beta/SHA256SUMS-macos.txt) | 0.2.6.2 Beta (experimental) |

[Development builds (next)](https://github.com/BreezeCAD/breezecad/releases/tag/next-build) are separate from numbered beta releases.

**Experimental macOS build.** The app is signed ad hoc and has no Apple
notarization. Gatekeeper rejects the package under its default policy. The
first rendered frame on a physical Mac has yet to be verified.
[0.2.6.1 Beta ZIP](https://github.com/BreezeCAD/breezecad/releases/download/v0.2.6.1-beta/BreezeCAD-macos.zip) remains available as a fallback.

Separate diagnostic `BreezeCAD-beta-*` builds, when available, are intended for beta testing and keep logs only on your computer.

Touchpads work on all three systems: two fingers pan (Shift: orbit), pinch
zooms; on a Mac also turning two fingers, smart zoom and force click.
Everything is in **Settings → Тачпад**.

### Tested hardware

The weakest computer a tester has run BreezeCAD on stably:

| | |
| --- | --- |
| Device | 14″ laptop, HD or Full HD screen |
| Processor | 6th-generation Intel Core i5 (i5-6200U / i5-6300U, 2 cores, 4 threads) |
| Graphics | integrated Intel HD Graphics 520 |
| Memory | 8 GB DDR4 |
| Storage | SSD |

No discrete graphics card needed. If BreezeCAD runs for you on something
weaker, tell us and it goes in the table.

The latest numbered release with its notes is on the [Releases](https://github.com/BreezeCAD/breezecad/releases/tag/v0.2.6.2-beta) page.

### Modules

Modules add features and are downloaded separately — only the ones you
need. Every module, what it does and its file for each system are on the
**[BreezeCAD modules](https://github.com/BreezeCAD/breezecad/releases/tag/modules)** page. Install one in **Settings → Модули →
«Установить модуль…»** or drop the `.bzmod` file onto the program's window.

| Module | What it does |
| --- | --- |
| [MCP server for Claude](https://github.com/BreezeCAD/bz-module-mcp#readme) | Claude builds in the open BreezeCAD: sketches, features, assemblies, a picture of the model — 65 tools |

## Build from source

Requires a C++20 compiler, CMake ≥ 3.24, Ninja, OpenCASCADE (7.6+ or 8), GLFW 3
and OpenGL 3.3.

```sh
# Debian / Ubuntu
sudo apt install build-essential cmake ninja-build libocct-*-dev libglfw3-dev libgl1-mesa-dev libxi-dev
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug          # tests
./build/linux-debug/bin/breezecad
```

```sh
# macOS (Apple silicon), Homebrew
brew install cmake ninja glfw opencascade
cmake --preset macos -DCMAKE_PREFIX_PATH="$(brew --prefix)"
cmake --build --preset macos
ctest --preset macos
./build/macos/bin/breezecad
```

Windows CI builds use MSYS2 / UCRT64; the packages for all three systems
(`scripts/package-*.sh`) — the exact steps are in
[`.github/workflows/build.yml`](.github/workflows/build.yml).

## Contributing

Start with [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — modules, data flow
and step-by-step recipes for adding a sketch tool, a model operation or a
setting. Then [`CONTRIBUTING.md`](CONTRIBUTING.md) for the rules and the commit
format. Bugs and ideas: [issues](https://github.com/BreezeCAD/breezecad/issues).

## Project contributors

BreezeCAD was founded and is led by Mikhail Verkholashin with support from contributors and beta testers. Special thanks to the AI development assistants: **Gipi (ChatGPT / Codex, OpenAI)** for implementation, code review, bug fixes, testing and release preparation; **Claude (Anthropic)** for major early development and architectural contributions.

[Project contributors](https://breezecad.ru/en/people.html).

## License

[Mozilla Public License 2.0](LICENSE). Changes to BreezeCAD files come back to
the project; your own modules built on top can stay closed.

Created by **MikeVerx**. Geometry by [Open CASCADE Technology](https://dev.opencascade.org),
interface by [Dear ImGui](https://github.com/ocornut/imgui).

<sub>Autodesk Inventor is a trademark of Autodesk, Inc.; КОМПАС-3D is a trademark of ASCON. They are mentioned only to describe familiar workflows; BreezeCAD is an independent project, not affiliated with or endorsed by them, and uses none of their code, icons or files.</sub>
