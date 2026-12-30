#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# CI: does the window still update once a document is open? Pictures of the
# real X screen (not of the program's OpenGL buffer, which looked right even
# while the screen was frozen): one on the home page, one after a new part
# opened (BZ_TEST_NEW_PART). They must differ. Before the fix of 2026-10 the
# second showed the home page again: on Linux the window froze on the last
# picture before the first 3D render.
#
# Usage: ci-document-screen.sh <program> <display number>
set -u
program="${1:?program}"
display=":${2:?display number}"

# Issue 171: profile the stock executable on one public part, then check the
# document through the packaged application. Preserve every over-budget exit.
profile_cube() {
  work=$(mktemp -d) || exit 1
  mkdir "$work/part" || exit 1
  cp "tests/data/regression/Кубик монолит - угол 3.bzc" "$work/part/" || exit 1
  bench=build/linux-release/bin/bz_openbench
  sha256sum "$bench" "$work/part/"*.bzc || exit 1
  failed=0
  for attempt in 1 2 3; do
    LD_LIBRARY_PATH="$(dirname "$program")/lib" timeout 90 "$bench" "$work/part"
    status=$?
    echo "bz_openbench run $attempt, exit $status"
    if [ "$status" -ne 0 ]; then failed=1; fi
  done
  # The runner has X11 runtime libraries but no Xlib.h. Keep the two XTest
  # dependencies and the tool inside this job, without installing system packages.
  if ! command -v xdotool >/dev/null; then
    (cd "$work" && apt-get download xdotool libxdo3 libxtst6 &&
      for pkg in *.deb; do dpkg-deb -x "$pkg" . || exit 1; done) || exit 1
  fi
  PATH="$work/usr/bin:$PATH" BZ_BIN="$program" timeout 300 xvfb-run -a -s "-screen 0 1600x1000x24" \
    env LD_LIBRARY_PATH="$work/usr/lib/x86_64-linux-gnu:$work/usr/lib" \
    bash -c 'BZ_BENCH_DISPLAY="$DISPLAY" python3 tools/bench/run.py --work "$1" cube_open_geometry' \
    _ "$work" || failed=1
  return "$failed"
}

mkdir -p shots
Xvfb "$display" -screen 0 1600x1000x24 > /dev/null 2>&1 &
xvfb=$!
sleep 2
DISPLAY="$display" XDG_CONFIG_HOME="$PWD/cfg-document" BZ_NO_SPLASH=1 BZ_TEST_NEW_PART=6 \
  env -u LD_LIBRARY_PATH "$program" > document.log 2>&1 &
app=$!
sleep 4
DISPLAY="$display" import -window root -depth 8 shots/home-screen.ppm
sleep 8
DISPLAY="$display" import -window root -depth 8 shots/document-screen.ppm
kill "$app" 2> /dev/null
kill "$xvfb" 2> /dev/null
changed=$(python3 - shots/home-screen.ppm shots/document-screen.ppm <<'PY'
import sys
def read(path):
    data = open(path, "rb").read()
    fields, pos = [], 0
    while len(fields) < 4:
        while data[pos:pos + 1].isspace(): pos += 1
        if data[pos:pos + 1] == b"#": pos = data.index(b"\n", pos) + 1; continue
        end = pos
        while not data[end:end + 1].isspace(): end += 1
        fields.append(data[pos:end]); pos = end
    w, h = int(fields[1]), int(fields[2])
    return w, h, data[pos + 1:pos + 1 + w * h * 3]
w, h, a = read(sys.argv[1]); _, _, b = read(sys.argv[2])
changed = sum(1 for i in range(0, len(a), 3) if a[i:i + 3] != b[i:i + 3]) / (w * h)
print(f"{changed * 100:.1f}")
PY
)
opened=$(grep -c "OpenGL after the 3D view" document.log)
echo "screen changed by ${changed:-?}% after the part opened (3D renders logged: $opened)"
python3 scripts/ppm2png.py shots/document-screen.ppm shots/document-screen.png --crop 400,250,800,500 --half --gray \
  --chunk 4000 --annotate "document screen"
if [ "$opened" -gt 0 ] && python3 -c "import sys; sys.exit(0 if float('${changed:-0}') >= 5 else 1)"; then
  echo "::notice title=Document screen::the window shows the open part (${changed}% of the screen changed)"
  profile_cube
else
  echo "::warning title=Document screen::the screen did not change after a part opened (${changed:-?}%, 3D renders: $opened): frozen window? $(tail -3 document.log | tr '\n' ' ' | cut -c1-300)"
  exit 1
fi

# Each desktop input, tooltip and scale case needs a fresh window and config.
set -eo pipefail
python3 scripts/i18n/extract.py
if ! grep -Fq '"Программная отрисовка на процессоре": ""' translations/template.json; then
    echo "::error title=FPS tooltip setup::the interface string was not extracted"
    exit 2
fi
if ! command -v xdotool >/dev/null || ! command -v tesseract >/dev/null; then
    sudo apt-get install -y -qq xdotool tesseract-ocr tesseract-ocr-eng
fi
run_desktop_case() {
    local scenario=$1 screen=${2:-1600x1000} setting=${3:-}
    xvfb-run -a -s "-screen 0 ${screen}x24 -dpi 96" bash -s -- "$program" "$scenario" "$setting" <<'BASH'
set -euo pipefail
program=$1
scenario=$2
setting=$3
config=$(mktemp -d)
cleanup() {
    if [ -n "${app:-}" ]; then
        kill "$app" 2>/dev/null || true
        wait "$app" 2>/dev/null || true
    fi
    rm -rf -- "$config"
}
trap cleanup EXIT
if [ -n "$setting" ]; then
    mkdir -p "$config/breezecad"
    printf '{"language":"en","theme":"light","uiScale":%s}\n' "$setting" > "$config/breezecad/settings.json"
    export BZ_NO_TOUCHPAD=1
fi
if [ "$scenario" = fps-renderer ]; then
    export LIBGL_ALWAYS_SOFTWARE=1
fi
title='^BreezeCAD$'
if [ "$scenario" = desktop-scale-small-document ]; then
    mkdir -p "$config/probe"
    export BZ_PROBE_DIR="$config/probe" BZ_TEST_NEW_PART=2
    title=' — BreezeCAD$'
fi
XDG_CONFIG_HOME="$config" BZ_NO_SPLASH=1 \
    env -u LD_LIBRARY_PATH "$program" > "shots/$scenario.log" 2>&1 &
app=$!
window=$(timeout 30 xdotool search --sync --all --onlyvisible --pid "$app" --name "$title")
xdotool windowmove "$window" 0 0
if [ "$scenario" = desktop-scale-small-document ]; then
    # Shrink the window with a real part open on a synthetic 5K monitor.
    xdotool windowsize --sync "$window" 800 500
    sleep 2
    printf '%s\n' '{"id":"small-client","op":"state"}' > "$config/probe/request.tmp"
    mv "$config/probe/request.tmp" "$config/probe/request.json"
    for _ in $(seq 1 60); do
        if [ -f "$config/probe/reply.json" ]; then break; fi
        sleep 0.1
    done
    if [ ! -f "$config/probe/reply.json" ]; then
        echo "::error title=Desktop scale viewport setup::UI probe did not answer"
        exit 2
    fi
    cp "$config/probe/reply.json" shots/desktop-scale-small-document.json
    import -window "$window" shots/desktop-scale-small-document.png
    python3 - shots/desktop-scale-small-document.json <<'PY'
import json
import sys

with open(sys.argv[1], encoding="utf-8") as stream:
    reply = json.load(stream)
state = reply.get("state", {})
size = state.get("viewport_size")
if (not reply.get("ok") or reply.get("id") != "small-client"
        or state.get("display") != [800, 500] or state.get("home")
        or state.get("documents") != 1 or not size):
    print(f"::error title=Desktop scale viewport setup::unexpected application state {state}")
    sys.exit(2)
width, height = size
print(f"Desktop scale document viewport: {width:.1f}x{height:.1f} in an 800x500 client")
if width < 320 or height < 250:
    sys.exit("::error title=Desktop scale viewport regression::Auto leaves too little space for the document viewport")
print("::notice title=Desktop scale viewport::Auto preserves a usable 3D view after shrinking the window")
PY
    exit 0
fi
if [[ "$scenario" == desktop-scale-* ]]; then
    # Keep the client size fixed across the five synthetic displays.
    xdotool windowsize "$window" 1200 700
    sleep 2
    import -window "$window" "shots/$scenario.png"
    # The left edge of the header is clear of controls. Its first colour change
    # is the horizontal divider at the bottom of the header.
    convert "shots/$scenario.png" -crop 1x90+4+0 +repage -depth 8 rgb:- |
        python3 -c '
import sys
data = sys.stdin.buffer.read()
background = data[6:9]
for y in range(25, 85):
    if max(abs(a - b) for a, b in zip(data[3*y:3*y+3], background)) >= 6:
        print(y + 1)
        break
else:
    sys.exit("could not identify the desktop header divider")
'
    exit 0
fi
xdotool windowsize "$window" 1440 900
xdotool windowfocus --sync "$window"

if [ "$scenario" = fps-renderer ]; then
    sleep 1
    if ! grep -Ei '^.*Graphics:.*(llvmpipe|softpipe|Microsoft Basic Render Driver)' shots/fps-renderer.log; then
        echo "::warning title=FPS tooltip setup::did not identify a software renderer in the app's OpenGL log"
        exit 2
    fi
    # Match the absolute pointer sequence used by scripts/ui-test/ui.sh.
    xdotool getwindowgeometry --shell "$window"
    if [ "$(xdotool getwindowfocus -f)" != "$window" ]; then
        echo "::warning title=FPS tooltip setup::BreezeCAD does not have X11 input focus"
        exit 2
    fi
    xdotool mousemove 1249 23
    sleep 0.3
    xdotool mousemove 1250 23
    sleep 1
    pointer=$(xdotool getmouselocation --shell)
    printf '%s\n' "$pointer"
    if ! grep -qx 'X=1250' <<< "$pointer" || ! grep -qx 'Y=23' <<< "$pointer"; then
        echo "::warning title=FPS tooltip setup::the X11 pointer is outside the expected location"
        exit 2
    fi
    import -window "$window" shots/fps-tooltip.png
    tesseract shots/fps-tooltip.png stdout -l eng --psm 11 > shots/fps-tooltip.txt
    cat shots/fps-tooltip.txt
    readback=$(tr '\r\n\t' '   ' < shots/fps-tooltip.txt)
    if ! grep -Eiq 'Frame[[:space:]]+time' <<< "$readback"; then
        echo "::warning title=FPS tooltip setup::the current frame-time tooltip could not be read"
        exit 2
    fi
    if ! grep -Eiq 'Software[[:space:]]+rendering' <<< "$readback"; then
        echo "::error title=FPS tooltip regression::software renderer active but the visible frame-time tooltip has no software-rendering notice"
        exit 1
    fi
    echo "::notice title=FPS tooltip::software-rendering notice visible with a software renderer"
    exit 0
fi

# XTest exercises actual X11 clicks, without claiming physical device coverage.
wait_for_title() {
    local expected=$1 title
    for _ in $(seq 1 40); do
        title=$(xdotool getwindowname "$window") || return 1
        case "$expected:$title" in
            home:BreezeCAD|part:*' — BreezeCAD') return 0 ;;
        esac
        sleep 0.1
    done
    echo "Expected $expected; observed window title: $title"
    return 1
}

# For a 1440 x 900 window at 1x, the HomeScreen.cpp button is centered
# at x=340, y=211. The startup screenshot makes a miss auditable.
wait_for_title home
sleep 2
import -window "$window" shots/ubuntu-clicks-home.png
failed=0
for attempt in $(seq 1 6); do
    xdotool mousemove --window "$window" 340 211
    sleep 1.2
    xdotool click 1
    if wait_for_title part; then
        echo "ubuntu-clicks: click $attempt/6 opened a part"
    else
        echo "::error title=Ubuntu startup click::click $attempt/6 did not open a part"
        import -window "$window" "shots/ubuntu-clicks-failed-$attempt.png"
        failed=1
        continue
    fi
    if [ "$attempt" -eq 1 ]; then
        import -window "$window" shots/ubuntu-clicks-part.png
    fi
    # The keyboard close is a control; a failure here says nothing about click delivery.
    xdotool key ctrl+w
    if ! wait_for_title home; then
        echo "::warning title=Ubuntu startup click control::could not return to home via Ctrl+W"
        import -window "$window" shots/ubuntu-clicks-close-control.png
        exit 2
    fi
done
exit "$failed"
BASH
}
run_desktop_case ubuntu-clicks
run_desktop_case fps-renderer 1600x1000 1.25

normal=$(run_desktop_case desktop-scale-normal 1600x900 0)
wide=$(run_desktop_case desktop-scale-wide 2400x1350 0)
compact=$(run_desktop_case desktop-scale-compact 1320x730 0)
manual100=$(run_desktop_case desktop-scale-manual100 2400x1350 1)
manual125=$(run_desktop_case desktop-scale-manual125 2400x1350 1.25)
echo "Desktop scale header pixels: normal=$normal wide=$wide compact=$compact manual100=$manual100 manual125=$manual125"
if [ "$manual100" -lt 38 ] || [ "$manual100" -gt 42 ] || [ "$((manual125 - manual100))" -lt 8 ]; then
    echo "::error title=Desktop scale setup::could not distinguish the manual 100% and 125% controls"
    exit 2
fi
if [ "$wide" -lt "$((normal + 4))" ] || [ "$compact" -lt "$((manual100 + 1))" ]; then
    echo "::error title=Desktop scale regression::auto scale did not respond to synthetic screen space"
    exit 1
fi
echo "::notice title=Desktop scale::the visible home header follows Auto and preserves manual scale"

run_desktop_case desktop-scale-small-document 5120x2880 0

# Use the packaged application, a fresh display and a separate work directory per run.
bench_dir=$(mktemp -d)
trap 'rm -rf -- "$bench_dir"' EXIT
run_assembly_scenario() {
    local scenario=$1 work=$2 limit=$3
    BZ_BIN="$program" timeout "$limit" xvfb-run -a -s "-screen 0 1600x1000x24" \
        env -u LD_LIBRARY_PATH bash -c 'BZ_BENCH_DISPLAY="$DISPLAY" python3 -u tools/bench/run.py --work "$1" "$2"' _ "$bench_dir/$work" "$scenario"
}

run_assembly_scenario asm_mesh_readback mesh 180
for attempt in 1 2 3; do
    echo "Assembly joint acceptance, run $attempt of 3"
    run_assembly_scenario asm_product_joints "attempt-$attempt" 360
done
run_assembly_scenario asm_save_component_target save 120
run_assembly_scenario asm_save_busy_tab busy 120
if [[ "${GITHUB_EVENT_NAME:-}" == pull_request ]]; then
    run_assembly_scenario asm_drawing_bom drawing-bom 240
    run_assembly_scenario asm_save_picker save-picker 120
    run_assembly_scenario asm_save_as_retry save-retry 120
    run_assembly_scenario asm_m8_iso4032 m8 240
fi
