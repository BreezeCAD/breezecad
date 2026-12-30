#!/usr/bin/env bash
# Starts the APK on a device or emulator and checks that the program lives
# through its main paths, taking screenshots of each (they go to the
# pre-release android-build next to the APK):
#
#   1-home           the home page (phone layout: projects folder, new part)
#   2-part           the example part open: blocks 1–5, the strip, the cube button
#   3-turned         after a one-finger swipe (the view turns)
#   4-sketch         a sketch with the line tool: the drop cursor after a tap
#   5-sketch-line    after "OK" twice: a line drawn by the cursor
#   6-lefty-icons    left-handed, block 2 as icons only
#   7-tablet         the desktop layout forced (as on a tablet)
#   8-cube           the big view cube open
#
# The app is told what to do by the intent's "bz" extra (Application::RunTestCommands).
# A step that kills the app fails the run; its log and the system's errors are kept.
#
# Usage: smoke-apk.sh <app.apk> <out dir>
set -uo pipefail

APK=$(realpath "${1:?apk}")
OUT=$(realpath -m "${2:?out dir}")
PACKAGE=io.github.mikeverx.breezecad
ACTIVITY=$PACKAGE/.BreezeActivity
mkdir -p "$OUT"
failed=0

adb wait-for-device
adb install -r "$APK" || { echo "install failed"; exit 1; }
# The watchdog's notice permission (Android 13+) would cover the screenshots with a dialog.
adb shell pm grant $PACKAGE android.permission.POST_NOTIFICATIONS 2>/dev/null || true
adb logcat -c

size=$(adb shell wm size | sed -n 's/.*: \([0-9]*x[0-9]*\).*/\1/p' | tail -1)
w=${size%x*}; h=${size#*x}
[ "$w" -lt "$h" ] && { t=$w; w=$h; h=$t; }   # the app is landscape
density=$(adb shell wm density | sed -n 's/.*: \([0-9]*\).*/\1/p' | tail -1)
dp() { echo $(( $1 * density / 160 )); }      # dp → pixels
echo "screen ${w}x${h}, density $density"
# Blocks 1 and 2 (mobile/MobileLayout.cpp): 20 % of the width, at least 170 and 150 dp.
wdp=$(( w * 160 / density ))
b1=$(( wdp / 5 > 170 ? wdp / 5 : 170 )); b2=$(( wdp / 5 > 150 ? wdp / 5 : 150 ))
b1=$(dp $b1); b2=$(dp $b2)

alive() { adb shell pidof $PACKAGE | tr -d '\r'; }
shot() { sleep "${2:-2}"; adb exec-out screencap -p > "$OUT/$1.png"; }
start() {   # start <commands>: a fresh process with them
    adb shell am force-stop $PACKAGE
    adb shell am start -W -n $ACTIVITY ${1:+--es bz "$1"} >/dev/null
    # The first start unpacks the assets; a part is built on a thread (the
    # emulator draws in software): give it time, as long as it lives.
    for _ in $(seq 1 ${2:-20}); do
        sleep 1
        [ -n "$(alive)" ] || break
    done
}
check() {   # check <step>: the process still there
    if [ -z "$(alive)" ]; then
        echo "step $1: the app is gone"
        failed=1
    else
        echo "step $1: alive"
    fi
}

# 1. The home page.
start "" 25
shot 1-home
check home

# 2–3. The example part, then a one-finger swipe across the model (it turns).
start example 30
shot 2-part
check part
adb shell input swipe $((w / 2)) $((h / 2)) $((w / 2 + w / 8)) $((h / 2 + h / 10)) 400
shot 3-turned
check turned

# 4–5. A sketch with the line tool: a tap moves the cursor, OK sets a point;
# a second place and OK — a line. OK is the row's last button of block 1
# (left of the model); its place is found from the layout's proportions.
start sketch,line 25
cx=$((w / 2)); cy=$((h / 2))
adb shell input tap $cx $cy
shot 4-sketch 2
check sketch
ok_x=$(( b1 - $(dp 30) ))               # OK: block 1's row, nearest the model
ok_y=$(( h - $(dp 25) ))                # the row is block 1's bottom (18.10), its middle
adb shell input tap $ok_x $ok_y
adb shell input swipe $cx $cy $((cx + w / 10)) $((cy - h / 8)) 500
adb shell input tap $ok_x $ok_y
shot 5-sketch-line 2
check sketch-line

# 6. Left hand, block 2 as icons.
start example,lefty,icons 25
shot 6-lefty-icons
check lefty

# 7. The desktop layout, as on a tablet.
start example,desktop 25
shot 7-tablet
check tablet

# 8. The big cube: its button at the model's top right.
start example 25
right=$(( w - b2 ))
adb shell input tap $((right - $(dp 30))) $(dp 30)
shot 8-cube
check cube
# A face of the big cube — the view turns to it. The app logs where the
# panel is; the cube's middle is the panel's middle (ui/ViewCube.cpp), the
# front face a little left of it and down.
adb logcat -d -s BreezeCAD:* | tr -d '\r' > "$OUT/cube.log"
read -r px py ps < <(sed -n 's/.*Touch: cube panel at \([0-9]*\),\([0-9]*\) size \([0-9]*\).*/\1 \2 \3/p' "$OUT/cube.log" | tail -1)
if [ -n "${ps:-}" ]; then
    cs=$(( ps * 33 / 172 ))   # the cube's half edge (dp)
    adb shell input tap $(dp $(( px + ps / 2 - cs * 6 / 10 ))) $(dp $(( py + ps / 2 + cs / 2 )))
else
    echo "step cube-face: the cube panel's place is not in the log"
fi
shot 9-cube-face
check cube-face

# 10–12. Compact block 2 with a group's strip open; the settings on the phone;
# the layout editor (the author's mockups, 17.10.2026).
start example,strip 25
shot 10-tool-strip
check tool-strip
start example,settings 25
shot 11-settings
check settings
start example,layout 25
shot 12-layout-editor
check layout-editor

# 13–14. Real taps, as a finger does them (17.10: the author's «›» and the
# extrude field did nothing, while the test commands above opened them fine).
# The app logs where the first fold opener and the operation's fields are, in dp.
broken=0
adb logcat -d -s BreezeCAD:* > "$OUT/breezecad-1.log"   # steps 1–12: the log is cleared below
blog() { adb logcat -d "$@" -s BreezeCAD:* | tr -d '\r'; }
# A line in the log. grep -q would stop reading early and, with pipefail, the adb on the
# left of the pipe dies of SIGPIPE: the check failed with the line right there (20.10).
bhas() { blog | grep -c "$@" >/dev/null; }

# 13. A folding group's opener in block 2 (18.10: «Изменить» of the 3D tab) tapped: the group opens.
adb logcat -c
start example 25
read -r mx my ms < <(blog | sed -n 's/.*Touch: fold [^ ]* at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\).*/\1 \2 \3/p' | head -1)
if [ -n "${ms:-}" ]; then
    adb shell input tap $(dp $(( mx + ms / 2 ))) $(dp $(( my + ms / 2 )))
    shot 13-fold-tapped 3
    if bhas "Fold: open"; then
        echo "step fold-tap: the group opened ($(blog | grep -o 'Fold: .*' | tr '\n' ';'))"
    else
        echo "step fold-tap: FAILED — the group did not open ($(blog | grep -o 'Fold: .*' | tr '\n' ';'))"; broken=1
    fi
    # Tapped again: it folds back (and stays folded for the next steps).
    adb shell input tap $(dp $(( mx + ms / 2 ))) $(dp $(( my + ms / 2 )))
    sleep 2
    bhas "Fold: closed" && echo "step fold-tap: folded back" || { echo "step fold-tap: FAILED — did not fold back"; broken=1; }
else
    echo "step fold-tap: FAILED — no opener in the log"; broken=1
fi
check fold-tap

# 14. Extrude (a new part, an empty sketch: the example has no unused sketch): the field loses the focus it opens with (a tap on the model),
# then a tap on the field opens the numpad, and it is still open 3 s later.
adb logcat -c
start touchkeys,new,sketch,extrude 30
fieldat() { blog | sed -n 's/.*Touch: field distance at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\)x\([0-9]*\).*/\1 \2 \3 \4/p' | tail -1; }
adb shell input tap $((w / 2)) $((h / 3))
sleep 2
read -r fx fy fw fh < <(fieldat)   # where it is now, the layout settled
# Under block 1's bottom row (a low screen; the focus it opens with did not scroll to it — that
# depends on timing): scrolled into view with a finger first, as a person would.
hdp=$(( h * 160 / density ))
if [ -n "${fh:-}" ] && [ $(( fy + fh )) -gt $(( hdp - 56 )) ]; then
    adb shell input swipe $(dp $(( fx + fw / 2 ))) $(dp $(( hdp - 90 ))) $(dp $(( fx + fw / 2 ))) $(dp 70) 700
    sleep 2
    read -r fx fy fw fh < <(fieldat)
    echo "step extrude-field: scrolled block 1 (field now at $fx,$fy)"
fi
if [ -n "${fh:-}" ]; then
    adb shell input tap $(dp $(( fx + fw / 3 ))) $(dp $(( fy + fh / 2 )))
    shot 14-extrude-numpad 3
    seq=$(blog | grep -o 'Keyboard: [a-z]* [a-z]*' | tr '\n' ';')
    if [ "$(blog | grep -o 'Keyboard: typing [a-z]*' | tail -1)" = "Keyboard: typing on" ] &&
       [ "$(blog | grep -o 'Keyboard: numpad [a-z]*' | tail -1)" = "Keyboard: numpad on" ]; then
        echo "step extrude-field: the numpad is open (field at $fx,$fy; $seq)"
    else
        echo "step extrude-field: FAILED — the numpad is not open (field at $fx,$fy; $seq)"; broken=1
    fi
else
    echo "step extrude-field: FAILED — no field in the log"; broken=1
fi
check extrude-field

# 14a. The numpad's line (20.10): a tap at its start puts the caret before the value, "9" goes
# there and ↵ enters it — "10" becomes "910", not erased digit by digit from the end.
read -r nx ny nw nh nl < <(blog | sed -n 's/.*Touch: numpad at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\)x\([0-9]*\) line \([0-9]*\).*/\1 \2 \3 \4 \5/p' | tail -1)
if [ -n "${nl:-}" ]; then
    kh=$(( (nh - nl - 4) / 4 ))    # the keys: 7 columns, 4 rows under the line (mobile/Numpad.cpp)
    key() { echo "$(dp $(( nx + nw * ($1 * 2 + ${3:-1}) / 14 ))) $(dp $(( ny + nl + 4 + kh * $2 + kh / 2 )))"; }
    adb shell input tap $(dp $(( nx + 3 ))) $(dp $(( ny + nl / 2 )))
    sleep 1
    adb shell input tap $(key 2 0)          # 9
    sleep 1
    shot 14a-numpad-caret 1
    adb shell input tap $(key 5 3 2)        # ↵ (two columns wide)
    sleep 1
    entered=$(blog | sed -n 's/.*Numpad: enter "\(.*\)".*/\1/p' | tail -1)
    if bhas "Numpad: caret to 0" && [ "${entered:0:1}" = "9" ] && [ ${#entered} -gt 1 ]; then
        echo "step numpad-caret: the caret went to the start, entered \"$entered\""
    else
        echo "step numpad-caret: FAILED — $(blog | grep -o 'Numpad: .*' | tr '\n' ';')"; broken=1
    fi
else
    echo "step numpad-caret: FAILED — no numpad in the log"; broken=1
fi
check numpad-caret

# 14b. The extrude's choices are in the top island (18.10). In a new part no operation but
# «new body» can be chosen, and the emulator's view is narrow: the island is swiped sideways
# first (it scrolls), then the first item that can be chosen is tapped — the log says it took.
adb shell input tap $((w / 2)) $((h / 3))   # off the field: the numpad goes
sleep 2
read -r ix iy iw ih < <(blog | sed -n 's/.*Touch: choices ##island-choices at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\)x\([0-9]*\).*/\1 \2 \3 \4/p' | tail -1)
if [ -n "${iw:-}" ]; then
    adb shell input swipe $(dp $(( ix + iw - 12 ))) $(dp $(( iy + ih / 2 ))) $(dp $(( ix + 12 ))) $(dp $(( iy + ih / 2 ))) 600
    sleep 2
    read -r cid cix cx0 cy0 cs0 < <(blog | sed -n 's/.*Touch: choice \([a-z-]*\) \([0-9]*\) at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\).*/\1 \2 \3 \4 \5/p' | tail -1)
    if [ -n "${cs0:-}" ]; then
        adb shell input tap $(dp $(( cx0 + cs0 / 2 ))) $(dp $(( cy0 + 15 )))
        shot 14b-choice-tapped 3
        if bhas "Choice: $cid $cix"; then
            echo "step choice-tap: $cid set to $cix (after a swipe)"
        else
            echo "step choice-tap: FAILED — no «Choice: $cid $cix» ($(blog | grep -o 'Choice: .*' | tr '\n' ';'))"; broken=1
        fi
    else
        echo "step choice-tap: FAILED — nothing to choose in the island after the swipe"; broken=1
    fi
else
    echo "step choice-tap: FAILED — no choice island in the log"; broken=1
fi
check choice-tap

# 14c. A dimension tapped while another one is typed (20.10): its name goes into the field.
adb logcat -c
start touchkeys,new,sketch,dims 25
sleep 3   # the view fits the rectangle first (the labels are logged where they end up)
read -r dx dy < <(blog | sed -n 's/.*Touch: dimension d1 at \([0-9-]*\),\([0-9-]*\).*/\1 \2/p' | tail -1)
if [ -n "${dy:-}" ] && [ "$(blog | grep -o 'Keyboard: numpad [a-z]*' | tail -1)" = "Keyboard: numpad on" ]; then
    adb shell input tap $(dp $dx) $(dp $dy)
    sleep 2
    shot 14c-dimension-name 1
    if bhas "Numpad: dimension d1 typed into the field"; then
        echo "step dimension-name: d1 went into the field"
    else
        echo "step dimension-name: FAILED — tapped $dx,$dy; $(blog | grep -o -E '(Numpad|Touch): .*' | tail -6 | tr '\n' ';')"; broken=1
    fi
else
    echo "step dimension-name: FAILED — no d1 label or no numpad ($(blog | grep -o -E 'Touch: dimension .*|Keyboard: numpad [a-z]*' | tr '\n' ';'))"; broken=1
fi
check dimension-name

# 14d. Exercise the sketch dimension calculator with a typed Android stylus
# event. Finger taps position the caret and confirm the entered value.
stylus_dimension() {
    local nx ny nw nh nl kh native_down native_up submitted
    adb logcat -c || return 2
    start touchkeys,phone,new,sketch,dims,stylus-probe 25
    read -r nx ny nw nh nl < <(blog | sed -n 's/.*Touch: numpad at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\)x\([0-9]*\) line \([0-9]*\).*/\1 \2 \3 \4 \5/p' | tail -1)
    if [ -z "${nl:-}" ] || [ "$(blog | grep -o 'Keyboard: numpad [a-z]*' | tail -1)" != 'Keyboard: numpad on' ]; then
        echo "step stylus-dimension: setup failed — no calculator for the sketch dimension"
        return 2
    fi
    kh=$(((nh - nl - 4) / 4))
    adb shell input tap "$(dp $((nx + 3)))" "$(dp $((ny + nl / 2)))" || return 2
    sleep 1
    if ! bhas 'Numpad: caret to 0'; then
        echo "step stylus-dimension: setup failed — the control tap did not move the caret"
        return 2
    fi
    if ! bash scripts/android/stylus-tap.sh "$(dp $((nx + nw * 5 / 14)))" \
        "$(dp $((ny + nl + 4 + kh / 2)))" > "$OUT/stylus-instrumentation.log" 2>&1; then
        cat "$OUT/stylus-instrumentation.log"
        echo "step stylus-dimension: setup failed — Android instrumentation"
        return 2
    fi
    shot 14d-stylus-dimension 1
    native_down=$(blog | sed -n 's/.*Touch: stylus probe down at \(.*\)/\1/p' | tail -1)
    native_up=$(blog | sed -n 's/.*Touch: stylus probe up at \(.*\)/\1/p' | tail -1)
    if [ -z "$native_down" ] || [ "$native_down" != "$native_up" ]; then
        echo "step stylus-dimension: setup failed — expected matching STYLUS DOWN and UP in the native Android handler"
        return 2
    fi
    adb shell input tap "$(dp $((nx + nw * 12 / 14)))" "$(dp $((ny + nl + 4 + kh * 3 + kh / 2)))" || return 2
    sleep 1
    submitted=$(blog | grep -o 'Numpad: enter "[^"]*"' | tail -1)
    if [ -z "$submitted" ]; then
        echo "step stylus-dimension: setup failed — the finger confirmation was not observed"
        return 2
    fi
    if [ "$submitted" != 'Numpad: enter "920"' ]; then
        echo "step stylus-dimension: FAILED — a stylus tip on 9 followed by confirmation yielded '$submitted' (expected 920)"
        return 1
    fi
    echo 'step stylus-dimension: an Android stylus tip changed calculator text from 20 to 920'
}
if ! stylus_dimension; then broken=1; fi
check stylus-dimension
blog > "$OUT/breezecad-stylus.log"

# 14d. Saving reaches the document (0.2.3.2: the projects folder kept an empty
# file, and opening it wiped the work). "Сохранить" into a document outside the
# app, the empty document of 0.2.3.1 opened again, a document that cannot be written.
adb logcat -c
start saveback 25
if bhas "Saveback: ok" && bhas "Project document identity: ok"; then
    echo "step saveback: saved, reopened, an empty document did not wipe the copy ($(blog | grep -o 'Saveback: .*' | tr '\n' ';'))"
else
    echo "step saveback: FAILED — $(blog | grep -o 'Saveback: .*' | tr '\n' ';')"; broken=1
fi
check saveback

# 14e. «Зажать», Ctrl, «Копировать», «Удалить» (22.10.2026). A line through the view's middle, the
# cursor's tip on it. The palm on; ✓ presses at the tip and holds; the drop dragged — the line follows; ✓
# lets go. ✕ clears the choice. Ctrl on; the tip to empty space; ✓ presses; dragged across the line — a box;
# ✓ lets go: the line chosen (added). The palm and Ctrl off. «Копировать», ✓ — the base point; the drop
# dragged, ✓ — a copy put there (it becomes the choice); ✕ — the clipboard off; «Удалить» deletes the copy.
adb logcat -c
start new,sketch,holdtest 25
sleep 2
row2=$(blog | sed -n 's/.*Touch: row2 ctrl at \([0-9-]*\),\([0-9-]*\) delete at \([0-9-]*\),\([0-9-]*\) hold at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\)x\([0-9]*\).*/\1 \2 \3 \4 \5 \6 \7 \8/p' | tail -1)
row1=$(blog | sed -n 's/.*Touch: row1 cancel at \([0-9-]*\),\([0-9-]*\) ok at \([0-9-]*\),\([0-9-]*\).*/\1 \2 \3 \4/p' | tail -1)
read -r px py < <(blog | sed -n 's/.*Touch: copy at \([0-9-]*\),\([0-9-]*\).*/\1 \2/p' | tail -1)
read -r fx fy < <(blog | sed -n 's/.*Touch: drop at \([0-9-]*\),\([0-9-]*\).*/\1 \2/p' | tail -1)
if [ -n "$row2" ] && [ -n "$row1" ] && [ -n "${fy:-}" ] && [ -n "${py:-}" ]; then
    read -r kx ky ex ey hx hy bw bh <<< "$row2"
    read -r cx cy ox oy <<< "$row1"
    tapc() { adb shell input tap $(dp $(( $1 + bw / 2 ))) $(dp $(( $2 + bh / 2 ))); sleep 1.5; }
    drag() { adb shell input swipe $(dp $1) $(dp $2) $(dp $3) $(dp $4) 900; sleep 1.5; }
    tapc $hx $hy                                  # the palm on
    tapc $ox $oy                                  # ✓: pressed on the line
    shot 14e-hold-on 1
    drag $fx $fy $(( fx + 40 )) $(( fy - 30 ))    # the line follows the tip
    tapc $ox $oy                                  # ✓: let go
    shot 14e-hold-moved 1
    tapc $cx $cy                                  # ✕: nothing chosen
    tapc $kx $ky                                  # Ctrl on
    drag $(( fx + 40 )) $(( fy - 30 )) $(( fx + 120 )) $(( fy + 60 ))   # the tip to empty space
    tapc $ox $oy                                  # ✓: pressed there — a box starts
    drag $(( fx + 120 )) $(( fy + 60 )) $(( fx - 40 )) $(( fy - 50 ))   # across the line
    shot 14e-box 1
    tapc $ox $oy                                  # ✓: let go — the line chosen
    tapc $hx $hy                                  # the palm off
    tapc $kx $ky                                  # Ctrl off
    tapc $px $py                                  # «Копировать»
    tapc $ox $oy                                  # ✓: the base point (where the tip is)
    drag $(( fx - 40 )) $(( fy - 50 )) $(( fx + 20 )) $(( fy + 30 ))    # elsewhere
    shot 14e-paste-ghost 1
    tapc $ox $oy                                  # ✓: a copy put there
    tapc $cx $cy                                  # ✕ (red): the clipboard off
    tapc $ex $ey                                  # «Удалить»: the copy just put (it is the choice)
    if bhas "Hold: armed" && bhas "Sketch: moved by" && bhas "Keys: Ctrl on" && bhas "Sketch: box chose, 1 chosen (added)" &&
       bhas "Hold: off" && bhas "Clipboard: copied 1 lines" && bhas "Sketch: pasted 1" && bhas "Clipboard: emptied" &&
       bhas "Sketch: 1 deleted"; then
        echo "step hold: pressed and dragged, a box with Ctrl, copied and pasted, the clipboard off, deleted ($(blog | grep -o -E '(Hold|Sketch|Keys|Clipboard): .*' | tr '\n' ';'))"
    else
        echo "step hold: FAILED — $(blog | grep -o -E '(Hold|Sketch|Keys|Clipboard|Touch: finger).*' | tail -24 | tr '\n' ';')"; broken=1
    fi
else
    echo "step hold: FAILED — no rows, copy or drop in the log"; broken=1
fi
check hold

adb logcat -d -s BreezeCAD:* > "$OUT/breezecad.log"
adb logcat -d '*:E' > "$OUT/errors.log"
grep -E "OpenGL ES|Window:|ERROR|WARN|test commands" "$OUT/breezecad.log" | head -20
echo "touch: $(tr -d '\r' < "$OUT/breezecad.log" | grep -o 'Touch: .*' | tail -12 | tr '\n' ';')"

# 15. "Back" on the home page (18.10: an edge swipe closed the app): the first only
# says "once more", the app stays in front; the second leaves. Then started again.
focused() { adb shell dumpsys window | grep -E 'mCurrentFocus|mFocusedApp' | grep -c "$PACKAGE"; }
adb logcat -c
start home 15   # "home": a test run — no first-start setup over the home page
adb shell input keyevent KEYCODE_BACK
sleep 1
if [ "$(focused)" -gt 0 ] && bhas "Back: once more"; then
    echo "step back-once: stayed, asked for a second"
else
    echo "step back-once: FAILED — focus $(focused), log: $(blog | grep -o 'Back: .*' | tr '\n' ';')"; broken=1
fi
adb shell input keyevent KEYCODE_BACK
sleep 3
if [ "$(focused)" -eq 0 ]; then
    echo "step back-twice: left"
else
    echo "step back-twice: FAILED — still in front"; broken=1
fi

# 16. Open Revolve from the phone ribbon, choose Angle, and use its calculator.
revolve_angle() {
    local ix iy iw ih cx cy cw fx fy fw fh panel_x panel_bottom
    local nx ny nw nh nl kh submitted
    adb logcat -c || return 2
    start touchkeys,phone,new,sketch,revolve-profile 25
    shot 16-revolve-entry 0
    # Fixed 160-dpi emulator layout: the second icon of Create on the right.
    adb shell input tap $((w - $(dp 92))) "$(dp 143)" || return 2
    shot 16-revolve-full 2
    read -r ix iy iw ih < <(blog | sed -n 's/.*Touch: choices ##island-choices at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\)x\([0-9]*\).*/\1 \2 \3 \4/p' | tail -1)
    if [ -z "${ih:-}" ]; then
        echo 'step revolve-angle: setup failed — Revolve island not found after tapping Create'
        return 2
    fi
    read -r cx cy cw < <(blog | sed -n 's/.*Touch: choice extent 1 at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\).*/\1 \2 \3/p' | tail -1)
    if [ -z "${cw:-}" ]; then
        adb shell input swipe "$(dp $((ix + iw - 12)))" "$(dp $((iy + ih / 2)))" \
            "$(dp $((ix + 12)))" "$(dp $((iy + ih / 2)))" 600 || return 2
        shot 16-revolve-choices 2
        read -r cx cy cw < <(blog | sed -n 's/.*Touch: choice extent 1 at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\).*/\1 \2 \3/p' | tail -1)
    fi
    if [ -z "${cw:-}" ]; then
        echo 'step revolve-angle: setup failed — Angle icon not reached'
        return 2
    fi
    adb shell input tap "$(dp $((cx + cw / 2)))" "$(dp $((cy + 15)))" || return 2
    shot 16-revolve-angle 2
    read -r fx fy fw fh < <(blog | sed -n 's/.*Touch: field angle at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\)x\([0-9]*\).*/\1 \2 \3 \4/p' | tail -1)
    read -r panel_x panel_bottom < <(blog | sed -n 's/.*Touch: row2 ctrl at \([0-9-]*\),\([0-9-]*\) .*/\1 \2/p' | tail -1)
    if ! bhas 'Choice: extent 1' || [ -z "${panel_bottom:-}" ]; then
        echo 'step revolve-angle: setup failed — Angle selection or panel geometry not observed'
        return 2
    fi
    if [ -z "${fh:-}" ]; then
        echo 'step revolve-angle: FAILED — Angle was selected without an angle field'
        return 1
    fi
    if [ "$fy" -lt 82 ] || [ $((fy + fh)) -gt "$panel_bottom" ]; then
        echo "step revolve-angle: FAILED — Angle field y=$fy..$((fy + fh)) is outside pane y=82..$panel_bottom dp"
        return 1
    fi
    adb shell input tap "$(dp $((fx + fw / 2)))" "$(dp $((fy + fh / 2)))" || return 2
    shot 16-revolve-keypad 2
    read -r nx ny nw nh nl < <(blog | sed -n 's/.*Touch: numpad at \([0-9-]*\),\([0-9-]*\) size \([0-9]*\)x\([0-9]*\) line \([0-9]*\).*/\1 \2 \3 \4 \5/p' | tail -1)
    if [ -z "${nl:-}" ] || [ "$(blog | grep -o 'Keyboard: numpad [a-z]*' | tail -1)" != 'Keyboard: numpad on' ]; then
        echo 'step revolve-angle: FAILED — the visible Angle field did not open the calculator'
        return 1
    fi
    kh=$(((nh - nl - 4) / 4))
    adb shell input tap "$(dp $((nx + nw / 2)))" "$(dp $((ny + nl / 2)))" || return 2
    sleep 1
    if ! bhas 'Numpad: caret to 2'; then
        echo 'step revolve-angle: setup failed — caret did not reach the end of initial 90'
        return 2
    fi
    for _ in 1 2; do
        adb shell input tap "$(dp $((nx + nw * 13 / 14)))" "$(dp $((ny + nl + 4 + kh / 2)))" || return 2
    done
    adb shell input tap "$(dp $((nx + nw / 14)))" "$(dp $((ny + nl + 4 + kh + kh / 2)))" || return 2
    adb shell input tap "$(dp $((nx + nw * 3 / 14)))" "$(dp $((ny + nl + 4 + kh + kh / 2)))" || return 2
    adb shell input tap "$(dp $((nx + nw * 12 / 14)))" "$(dp $((ny + nl + 4 + kh * 3 + kh / 2)))" || return 2
    shot 16-revolve-entered 2
    submitted=$(blog | grep -o 'Numpad: enter "[^"]*"' | tail -1)
    if [ -z "$submitted" ]; then
        echo 'step revolve-angle: setup failed — no confirmation from the calculator'
        return 2
    fi
    if [ "$submitted" != 'Numpad: enter "45"' ]; then
        echo "step revolve-angle: FAILED — expected 45 rather than $submitted"
        return 1
    fi
    echo 'step revolve-angle: Angle field visible and calculator submitted 45'
}
if [ "$w" -eq 640 ] && [ "$density" -eq 160 ] && [ "$h" -ge 320 ]; then
    if ! revolve_angle; then broken=1; fi
    check revolve-angle
    blog > "$OUT/breezecad-revolve.log"
else
    echo 'step revolve-angle: skipped — requires the 640px, 160dpi emulator layout'
fi



# System keyboard: exercise a real Android IME through the tree menu and Save.
ime_sample() {
    local kind=$1 target=$2 expected=${3:-} row
    for _ in $(seq 1 25); do
        row=$(blog | sed -n "s/.*IME smoke: $kind //p" | tail -1)
        if awk -v k="$kind" -v id="$target" '
            k=="field" {ok=($1==id && $2=="true" && $5+0>0)}
            k=="save-field" {ok=($1=="true" && $4+0>0)}
            END {exit !ok}
        ' <<< "$row" && [[ "$row" == *"$expected"* ]]; then
            printf '%s\n' "$row"
            return 0
        fi
        sleep 1
    done
    if [ -n "$expected" ]; then
        echo "IME smoke $kind FAILED: focused field did not retain typed text; last sample: $row" >&2
        return 1
    fi
    echo "IME smoke setup: no active $kind with a positive system IME inset: $row" >&2
    return 2
}

ime_visible() {
    local kind=$1 id=$2 sample display=${3:-400}
    sample=$(ime_sample "$kind" "$id") || return 2
    shot "17-ime-$kind" 0
    echo "IME smoke $kind: $sample"
    awk -v k="$kind" -v h="$display" '
        k=="field" {top=$3; bottom=$4; ime=$5}
        k=="save-field" {top=$2; bottom=$3; ime=$4}
        END {
            visible=h-ime;
            printf "IME smoke %s: field %.1f..%.1f dp; keyboard starts at %.1f dp\n", k, top, bottom, visible;
            exit !(top>=0 && bottom>top && bottom<=visible+1);
        }
    ' <<< "$sample" || { echo "IME smoke $kind FAILED: focused field intersects the visible keyboard"; return 1; }
    local marker=ImeProof
    if [[ "$sample" == *"$marker"* ]]; then
        echo "IME smoke $kind setup: marker already present before input"
        return 2
    fi
    adb shell input text "$marker" || return 2
    # Poll for the text itself: the previous active row can still be the latest log entry.
    sample=$(ime_sample "$kind" "$id" "$marker") || return $?
    echo "IME smoke $kind: field stayed visible and received text: $sample"
}

ime_checks() (
    local override show_ime target ox oy bw bh id x y seen menu action status=0
    override=$(adb shell wm size | tr -d '\r' | sed -n 's/^Override size: //p') || return 2
    show_ime=$(adb shell settings get secure show_ime_with_hard_keyboard | tr -d '\r') || return 2
    trap 'adb shell wm size "${override:-reset}" >/dev/null
        if [ "$show_ime" = null ]; then adb shell settings delete secure show_ime_with_hard_keyboard >/dev/null
        else adb shell settings put secure show_ime_with_hard_keyboard "$show_ime"; fi' EXIT
    if [ "${size%x*}" -lt "${size#*x}" ]; then target=400x960; else target=960x400; fi
    adb shell wm size "$target" || return 2
    adb shell settings put secure show_ime_with_hard_keyboard 1 || return 2
    adb logcat -c || return 2
    start touchkeys,phone,new,sketch,revolve-profile,extrude,ime-check 25
    read -r ox oy < <(blog | sed -n 's/.*Touch: row1 cancel at [0-9-]*,[0-9-]* ok at \([0-9-]*\),\([0-9-]*\).*/\1 \2/p' | tail -1)
    read -r bw bh < <(blog | sed -n 's/.*Touch: row2 ctrl at .* size \([0-9]*\)x\([0-9]*\).*/\1 \2/p' | tail -1)
    [ -n "${oy:-}" ] && [ -n "${bh:-}" ] || { echo 'IME smoke rename setup: no operation buttons'; return 2; }
    adb shell input tap "$(dp $((ox+bw/2)))" "$(dp $((oy+bh/2)))" || return 2
    shot 17-ime-tree 2
    read -r id x y < <(blog | sed -n 's/.*IME smoke: tree //p' | tail -1)
    if [ -z "${y:-}" ]; then
        # After accepting the distance the keypad closes and the tool narrows.
        # The first contour is deliberately selected through the ordinary panel.
        adb shell input tap "$(dp 73)" "$(dp 105)" || return 2
        sleep 1
        read -r ox oy < <(blog | sed -n 's/.*Touch: row1 cancel at [0-9-]*,[0-9-]* ok at \([0-9-]*\),\([0-9-]*\).*/\1 \2/p' | tail -1)
        read -r bw bh < <(blog | sed -n 's/.*Touch: row2 ctrl at .* size \([0-9]*\)x\([0-9]*\).*/\1 \2/p' | tail -1)
        [ -n "${oy:-}" ] && [ -n "${bh:-}" ] || return 2
        adb shell input tap "$(dp $((ox+bw/2)))" "$(dp $((oy+bh/2)))" || return 2
        shot 17-ime-tree 2
        read -r id x y < <(blog | sed -n 's/.*IME smoke: tree //p' | tail -1)
    fi
    if [ -z "${y:-}" ]; then
        echo 'IME smoke rename setup: no visible extrusion row'
        status=2
    else
        seen=$(blog | grep -c "IME smoke: rename $id ")
        adb shell input swipe "$(dp "$x")" "$(dp "$y")" "$(dp "$x")" "$(dp "$y")" 750 || return 2
        shot 17-ime-menu 2
        menu=$(blog | grep -c "IME smoke: rename $id ")
        if [ "$menu" -le "$seen" ]; then
            echo 'IME smoke rename setup: long press did not open Rename'
            status=2
        else
            read -r x y < <(blog | sed -n "s/.*IME smoke: rename $id //p" | tail -1)
            adb shell input tap "$(dp "$x")" "$(dp "$y")" || return 2
            ime_visible field "$id" || status=$?
        fi
    fi
    blog > "$OUT/breezecad-ime-rename.log"

    adb logcat -c || return 2
    if [ "${size%x*}" -lt "${size#*x}" ]; then target=330x960; else target=960x330; fi
    adb shell wm size "$target" || return 2
    start touchkeys,phone,new,sketch,revolve-profile,ime-check 25
    # Standard phone brow: save follows the logo.
    adb shell input tap "$(dp 64)" "$(dp 22)" || return 2
    ime_visible save-field '' 330 || status=$?
    local footer before
    footer=$(blog | sed -n 's/.*IME smoke: save-footer //p' | tail -1)
    before=$(awk '{print $7}' <<< "$footer")
    echo "IME smoke Save footer before scroll: $footer"
    if ! awk 'NF==7 && $1>0 && $2-$1<=180 {ok=1} END {exit !ok}' <<< "$footer"; then
        echo 'IME smoke Save FAILED: fixture did not create the short visible viewport'
        status=1
    fi
    if ! awk '$3>=$5-1 && $4<=$2-$1+1 {ok=1} END {exit !ok}' <<< "$footer"; then
        echo 'IME smoke Save FAILED: action row intersects the keyboard before scrolling'
        status=1
    fi
    if ! awk '$6>0 {ok=1} END {exit !ok}' <<< "$footer"; then
        echo 'IME smoke Save FAILED: the short IME viewport has no scroll range'
        status=1
    else
        adb shell input swipe "$(dp 480)" "$(dp 110)" "$(dp 480)" "$(dp 55)" 600 || return 2
        shot 18-ime-save-actions 2
        footer=$(blog | sed -n 's/.*IME smoke: save-footer //p' | tail -1)
        echo "IME smoke Save footer after scroll: $footer"
        if ! awk -v before="$before" '$7>before {ok=1} END {exit !ok}' <<< "$footer"; then
            echo 'IME smoke Save FAILED: the swipe did not scroll the dialog body'
            status=1
        fi
        if ! awk '$1>0 && $3>=$5-1 && $4<=$2-$1+1 {ok=1} END {exit !ok}' <<< "$footer"; then
            echo 'IME smoke Save FAILED: scrolling did not expose the action row above the keyboard'
            status=1
        fi
    fi
    adb shell input keyevent KEYCODE_BACK || return 2
    shot 18-ime-save-no-keyboard 2
    footer=$(blog | sed -n 's/.*IME smoke: save-footer //p' | tail -1)
    echo "IME smoke Save footer without keyboard: $footer"
    if ! awk 'NF==7 && $1==0 && $3>=$5-1 && $4<=$2 && $6==0 && $7==0 {ok=1} END {exit !ok}' <<< "$footer"; then
        echo 'IME smoke Save FAILED: normal dialog geometry did not return'
        status=1
    fi
    blog > "$OUT/breezecad-ime-save.log"

    adb logcat -c || return 2
    start touchkeys,phone,new,sketch,revolve-profile,ime-check 25
    adb shell input tap "$(dp 64)" "$(dp 22)" || return 2
    ime_sample save-field '' >/dev/null || return 2
    if ! adb shell dumpsys input_method | grep -F 'mInputShown=true' >/dev/null; then
        echo 'IME smoke Save setup: Android did not report a shown keyboard before Cancel'
        return 2
    fi
    footer=$(blog | sed -n 's/.*IME smoke: save-footer //p' | tail -1)
    local cancel_y
    cancel_y=$(awk '$1>0 && $4>$3 {print int(($3+$4)/2)}' <<< "$footer")
    [ -n "$cancel_y" ] || return 2
    adb shell input tap "$(dp 380)" "$(dp "$cancel_y")" || return 2
    local dismissed=0
    for _ in $(seq 1 10); do
        if bhas 'IME smoke: save-closed' && adb shell dumpsys input_method | grep -F 'mInputShown=false' >/dev/null; then
            dismissed=1
            break
        fi
        sleep 1
    done
    if [ "$dismissed" -eq 0 ]; then
        echo 'IME smoke Save FAILED: Cancel did not close the modal and dismiss the system keyboard'
        status=1
    else
        echo 'IME smoke Save: Cancel closed the modal and dismissed the system keyboard'
    fi
    blog > "$OUT/breezecad-ime-save-dismiss.log"
    for action in cancel ok; do
        sheet_ime_check "$action" || status=1
        blog > "$OUT/breezecad-ime-sheet-$action.log"
    done
    return "$status"
)
sheet_ime_check() {
    local action=$1 marker=SheetImeProof pid pending footer x from to ok_x cancel_x y tap_x expected
    adb logcat -c || return 2
    start touchkeys,phone,sheet-ime 10
    pid=$(alive)
    if [[ ! "$pid" =~ ^[0-9]+$ ]]; then
        echo "IME smoke sheet $action setup FAILED: no drawing process"
        return 2
    fi
    # Previous launches can still appear in logcat even after clearing its buffer.
    for _ in $(seq 1 15); do
        pending=$(blog "--pid=$pid" | sed -n 's/.*IME smoke: sheet-scroll //p' | tail -1)
        if [ -n "$pending" ] && adb shell dumpsys input_method | grep -F 'mInputShown=true' >/dev/null; then break; fi
        sleep 1
    done
    if [ -z "$pending" ] || ! adb shell dumpsys input_method | grep -F 'mInputShown=true' >/dev/null; then
        echo "IME smoke sheet $action setup FAILED: no system keyboard"
        return 2
    fi
    adb shell input text "$marker" || return 2
    for _ in $(seq 1 15); do
        pending=$(blog "--pid=$pid" | sed -n 's/.*IME smoke: sheet-scroll //p' | tail -1)
        if [[ "$pending" == *" $marker" ]]; then break; fi
        sleep 1
    done
    if [[ "$pending" != *" $marker" ]]; then
        echo "IME smoke sheet $action FAILED: title field did not receive the full marker"
        return 1
    fi
    read -r x from to _ <<< "$pending"
    for _ in $(seq 1 8); do
        footer=$(blog "--pid=$pid" | sed -n 's/.*IME smoke: sheet-footer //p' | tail -1)
        if [ -n "$footer" ]; then break; fi
        adb shell input swipe "$(dp "$x")" "$(dp "$from")" "$(dp "$x")" "$(dp "$to")" 400 || return 2
        sleep 0.5
    done
    if [ -z "$footer" ] || ! adb shell dumpsys input_method | grep -F 'mInputShown=true' >/dev/null; then
        echo "IME smoke sheet $action FAILED: action row unavailable while keyboard is shown"
        return 1
    fi
    read -r ok_x cancel_x y <<< "$footer"
    case "$action" in
        ok) tap_x=$ok_x; expected=$marker ;;
        cancel) tap_x=$cancel_x; expected=empty ;;
    esac
    adb shell input tap "$(dp "$tap_x")" "$(dp "$y")" || return 2
    for _ in $(seq 1 10); do
        if blog "--pid=$pid" | grep -F "IME smoke: sheet-closed $action $expected" >/dev/null &&
            adb shell dumpsys input_method | grep -F 'mInputShown=false' >/dev/null; then
            echo "IME smoke sheet $action: modal closed with expected title and system keyboard dismissed"
            return 0
        fi
        sleep 1
    done
    echo "IME smoke sheet $action FAILED: modal, title or system keyboard state did not match"
    return 1
}

if [ "$density" -eq 160 ]; then
    if ! ime_checks; then broken=1; fi
    check system-ime
fi


start "" 15
if [ $failed -ne 0 ] || [ -z "$(alive)" ]; then
    echo "the app died:"; grep -E "FATAL|DEBUG|libbreezecad|backtrace|#[0-9]+ pc|AndroidRuntime" "$OUT/errors.log" | head -60
    exit 1
fi
if [ $broken -ne 0 ]; then
    echo "a check failed (steps 13–17 above)"
    exit 1
fi
echo "smoke test passed"
