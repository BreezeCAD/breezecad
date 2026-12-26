#!/usr/bin/env bash
# Interactive cold-start acceptance on a disposable emulator. Uses the normal UI.
# Usage: bash scripts/android/cold-start-apk.sh <serial> <apk> <source SHA> <evidence dir>
set -euo pipefail

if [[ $# -ne 4 || ! -t 0 ]]; then
    echo "Usage in an interactive terminal: $0 <serial> <apk> <source SHA> <evidence dir>" >&2
    exit 2
fi
serial=$1
apk=$(realpath "$2")
source_sha=$3
out=$(realpath -m "$4")
package=io.github.mikeverx.breezecad
activity=$package/.BreezeActivity
marker=ColdStartImeProof
adb_device=(adb -s "$serial")

fail() {
    echo "Cold-start check failed: $*" >&2
    exit 1
}

[[ "$source_sha" =~ ^[0-9a-f]{40}$ && -s "$apk" ]] || fail "provide the full source SHA and a non-empty APK"
[[ $("${adb_device[@]}" shell getprop ro.kernel.qemu | tr -d '\r') == 1 ]] || fail "use a disposable emulator"
# API 37 once reported boot complete before Package Manager could install an APK.
package_service_ready() {
    local result
    for _ in $(seq 1 30); do
        if [[ $("${adb_device[@]}" shell getprop sys.boot_completed | tr -d '\r') == 1 ]] &&
           result=$("${adb_device[@]}" shell pm path android 2>/dev/null) &&
           [[ "$result" == package:* ]]; then
            return 0
        fi
        sleep 1
    done
    return 1
}
package_service_ready || fail "Android or Package Manager did not become ready"
installed=$("${adb_device[@]}" shell pm list packages -u "$package" | tr -d '\r')
[[ -z "$installed" ]] || fail "use an emulator with no existing BreezeCAD package"
mkdir -- "$out" || fail "choose a new evidence directory"

api=$("${adb_device[@]}" shell getprop ro.build.version.sdk | tr -d '\r')
[[ "$api" =~ ^[0-9]+$ ]] || fail "could not read Android API level"
{
    printf 'expected_source_sha=%s\nserial=%s\napi=%s\n' "$source_sha" "$serial" "$api"
    printf 'abi=%s\n' "$("${adb_device[@]}" shell getprop ro.product.cpu.abi | tr -d '\r')"
    printf 'build=%s\n' "$("${adb_device[@]}" shell getprop ro.build.fingerprint | tr -d '\r')"
    sha256sum "$apk"
} | tee "$out/identity.txt"

app_pid=
record_exit() {
    local status=$?
    if [[ -n "$app_pid" ]]; then
        "${adb_device[@]}" logcat -d --pid="$app_pid" -v threadtime > "$out/app.log" || true
    fi
    "${adb_device[@]}" shell dumpsys activity exit-info "$package" > "$out/exit-info.txt" || true
    "${adb_device[@]}" logcat -d -b crash -t 200 > "$out/crash.log" || true
    printf '%s\n' "$status" > "$out/status.txt"
}
trap record_exit EXIT

prompt() {
    printf '\n%s\nPress Enter once you have verified the screen. Abort on any mismatch.\n' "$1"
    read -r
}

pid() {
    "${adb_device[@]}" shell pidof "$package" | tr -d '\r'
}

foreground() {
    local state
    state=$("${adb_device[@]}" shell dumpsys activity activities)
    grep -Eq '(topResumedActivity|mResumedActivity|ResumedActivity:).*io\.github\.mikeverx\.breezecad/[^ ]*BreezeActivity' <<< "$state"
}

wait_activity() {
    local expected=$1
    for _ in $(seq 1 15); do
        [[ $(pid) == "$app_pid" ]] || fail "app process changed or exited"
        if foreground; then
            [[ "$expected" == foreground ]] && return 0
        else
            [[ "$expected" == background ]] && return 0
        fi
        sleep 1
    done
    fail "activity did not enter $expected"
}

snapshot() {
    local stage=$1
    "${adb_device[@]}" shell dumpsys activity activities > "$out/$stage-activities.txt"
    "${adb_device[@]}" exec-out screencap -p > "$out/$stage.png"
}

start_app() {
    local stage=$1
    "${adb_device[@]}" shell am start -W -a android.intent.action.MAIN -c android.intent.category.LAUNCHER -n "$activity" 2>&1 \
        | tee "$out/$stage-start.txt"
    grep -q '^Status: ok' "$out/$stage-start.txt" || fail "launcher did not start the activity"
}

check_notification() {
    local expected=$1 permissions
    permissions=$("${adb_device[@]}" shell dumpsys package "$package")
    printf '%s\n' "$permissions" > "$out/notifications-$expected.txt"
    grep -Eq "android.permission.POST_NOTIFICATIONS: granted=$expected.*USER_SET" <<< "$permissions" \
        || fail "notification permission was not explicitly set to $expected"
}

"${adb_device[@]}" install --no-incremental "$apk" 2>&1 | tee "$out/install.txt"
grep -qx 'Success' "$out/install.txt" || fail "package manager did not confirm installation"
package_state=$("${adb_device[@]}" shell dumpsys package "$package")
printf '%s\n' "$package_state" > "$out/package.txt"
grep -Eq 'versionName=0\.2\.6\.2-android\.[0-9]+' <<< "$package_state" || fail "installed version is not 0.2.6.2"

start_app cold
app_pid=$(pid) || fail "app exited before reaching the home screen"
[[ "$app_pid" =~ ^[0-9]+$ ]] || fail "app process not found"
if (( api >= 33 )); then
    prompt "Deny the notification request. If the onboarding appears, complete and close it. Confirm that BreezeCAD reaches its home screen."
    check_notification false
else
    prompt "If the onboarding appears, complete and close it. Confirm the home screen. Android API $api has no notification runtime prompt."
fi
wait_activity foreground
snapshot home

prompt "Create a new part, add and accept a simple sketch, then tap Save. Open the project-folder picker and cancel it. Confirm that the same document and Save dialog remain open with no selected project folder."
wait_activity foreground
snapshot folder-cancelled

prompt "Open the project-folder picker again. Select a new empty test folder and grant access. Type $marker using the system keyboard, save, close the part, then reopen $marker.bzc from that folder using the system picker."
wait_activity foreground
snapshot reopened

"${adb_device[@]}" logcat -d --pid="$app_pid" -v threadtime > "$out/save-reopen.log"
grep -Fq "Save: $marker.bzc into the projects folder" "$out/save-reopen.log" || fail "full marker was not saved through the dialog"
grep -Eq "Opened .*/$marker\.bzc([[:space:]]|$)" "$out/save-reopen.log" || fail "saved marker was not reopened from disk"

"${adb_device[@]}" shell input keyevent KEYCODE_HOME
wait_activity background
snapshot background
start_app resume
wait_activity foreground
prompt "Confirm that the reopened part is still visible and responds to a gesture after returning from Home."
snapshot resumed

if (( api >= 33 )); then
    prompt "In Android Settings, allow BreezeCAD notifications and return to BreezeCAD. Verify that the reopened part is still visible."
    check_notification true
    wait_activity foreground
    snapshot notifications-restored
fi
echo "Cold-start acceptance completed for API $api, PID $app_pid"
