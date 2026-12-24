#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Android 11's shell input command leaves the pointer tool type unset. Use
# instrumentation in the emulator to send a typed stylus tip to the foreground app.
set -euo pipefail
x=${1:?x coordinate}
y=${2:?y coordinate}
sdk=${ANDROID_HOME:?Android SDK}
android_jar="$sdk/platforms/android-30/android.jar"
build_tools=$(find "$sdk/build-tools" -mindepth 2 -maxdepth 2 -name d8 -printf '%h\n' | sort -V | tail -1)
if [ ! -f "$android_jar" ] || [ -z "$build_tools" ]; then
    echo "Android 30 platform and build tools are required" >&2
    exit 2
fi

work=$(mktemp -d)
package=io.github.mikeverx.breezecad.stylusprobe
installed=0
cleanup() {
    if [ "$installed" -eq 1 ]; then adb uninstall "$package" >/dev/null || true; fi
    rm -rf -- "$work"
}
trap cleanup EXIT
mkdir -p "$work/classes" "$work/dex"
cat > "$work/AndroidManifest.xml" <<'XML'
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="io.github.mikeverx.breezecad.stylusprobe">
    <uses-sdk android:minSdkVersion="30" android:targetSdkVersion="30" />
    <application android:label="BreezeCAD CI stylus probe" />
    <instrumentation android:name=".Tap"
        android:targetPackage="io.github.mikeverx.breezecad.stylusprobe" />
</manifest>
XML
cat > "$work/Tap.java" <<'JAVA'
package io.github.mikeverx.breezecad.stylusprobe;

import android.app.Activity;
import android.app.Instrumentation;
import android.app.UiAutomation;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.MotionEvent;

public final class Tap extends Instrumentation {
    private Bundle arguments;

    @Override
    public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        this.arguments = arguments;
        start();
    }

    @Override
    public void onStart() {
        final Bundle result = new Bundle();
        try {
            final MotionEvent.PointerProperties pointer = new MotionEvent.PointerProperties();
            pointer.id = 0;
            pointer.toolType = MotionEvent.TOOL_TYPE_STYLUS;
            final MotionEvent.PointerCoords point = new MotionEvent.PointerCoords();
            point.x = Float.parseFloat(arguments.getString("x"));
            point.y = Float.parseFloat(arguments.getString("y"));
            point.size = 1;
            final UiAutomation automation = getUiAutomation();
            final long down = SystemClock.uptimeMillis();
            send(automation, down, MotionEvent.ACTION_DOWN, pointer, point, 1);
            SystemClock.sleep(40);
            send(automation, down, MotionEvent.ACTION_UP, pointer, point, 0);
            result.putString("stream", "stylus DOWN and UP injected");
            finish(Activity.RESULT_OK, result);
        } catch (RuntimeException error) {
            result.putString("stream", error.toString());
            finish(Activity.RESULT_CANCELED, result);
        }
    }

    private static void send(UiAutomation automation, long downTime, int action,
                             MotionEvent.PointerProperties pointer,
                             MotionEvent.PointerCoords point, float pressure) {
        point.pressure = pressure;
        MotionEvent event = MotionEvent.obtain(downTime, SystemClock.uptimeMillis(), action, 1,
                new MotionEvent.PointerProperties[] {pointer}, new MotionEvent.PointerCoords[] {point},
                0, 0, 1, 1, 0, 0, InputDevice.SOURCE_STYLUS, 0);
        try {
            if (!automation.injectInputEvent(event, true))
                throw new IllegalStateException("Android rejected the stylus event");
        } finally {
            event.recycle();
        }
    }
}
JAVA
javac -source 8 -target 8 -cp "$android_jar" -d "$work/classes" "$work/Tap.java"
"$build_tools/d8" --lib "$android_jar" --min-api 30 --output "$work/dex" \
    "$work/classes/io/github/mikeverx/breezecad/stylusprobe/Tap.class"
"$build_tools/aapt" package -f -I "$android_jar" -M "$work/AndroidManifest.xml" -F "$work/unsigned.apk"
(cd "$work/dex" && zip -q "$work/unsigned.apk" classes.dex)
"$build_tools/zipalign" -f 4 "$work/unsigned.apk" "$work/aligned.apk"
keytool -genkeypair -noprompt -keystore "$work/probe.jks" -storepass android -keypass android \
    -alias probe -keyalg RSA -keysize 2048 -validity 1 -dname 'CN=BreezeCAD CI Probe' >/dev/null 2>&1
"$build_tools/apksigner" sign --ks "$work/probe.jks" --ks-pass pass:android \
    --out "$work/stylus.apk" "$work/aligned.apk"
adb install "$work/stylus.apk"
installed=1
# Raw output includes the final result code even when the probe reports a stream.
result=$(adb shell am instrument -w -r -e x "$x" -e y "$y" "$package/.Tap" | tr -d '\r')
printf '%s\n' "$result"
grep -qx 'INSTRUMENTATION_CODE: -1' <<< "$result"
