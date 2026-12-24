#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
set -euo pipefail

program=$(realpath "$1")
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd)
proof="$root/shots/mikeview"
scratch=$(mktemp -d)
app_pid=
cleanup() {
  if [[ -n "$app_pid" ]]; then
    kill -- "-$app_pid" 2>/dev/null || true
    wait "$app_pid" 2>/dev/null || true
  fi
  rm -rf -- "$scratch"
}
trap cleanup EXIT

mkdir -p "$proof" "$scratch/stage/mikeview-ci" "$scratch/config/breezecad"
cp -a "$(dirname -- "$program")" "$scratch/app"
mkdir -p "$scratch/app/module"
c++ -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared \
  -I"$root/src" -isystem "$root/third_party/nlohmann" "$root/tests/visual/mikeview/probe.cpp" \
  -o "$scratch/stage/mikeview-ci/libbz-mikeview-ci.so"
cat > "$scratch/stage/mikeview-ci/module.json" <<'JSON'
{"id":"mikeview-ci","name":"MikeView CI probe","version":"0.1.0","abiVersion":1,"library":"bz-mikeview-ci","enabledByDefault":false,"requirements":{"os":["linux"]}}
JSON
python3 -m zipfile -c "$scratch/app/module/mikeview-ci.bzmod" "$scratch/stage/mikeview-ci"
printf '%s\n' '{"graphics":0,"liveView":false}' > "$scratch/config/breezecad/settings.json"
installed="$scratch/app/module/mikeview-ci/libbz-mikeview-ci.so"
setsid xvfb-run -a -s '-screen 0 1280x900x24' env -u LD_LIBRARY_PATH \
  XDG_CONFIG_HOME="$scratch/config" LIBGL_ALWAYS_SOFTWARE=1 BZ_NO_SPLASH=1 \
  BZ_MIKEVIEW_PROBE_OUTPUT="$proof" "$scratch/app/$(basename -- "$program")" \
  > "$proof/app.log" 2>&1 &
app_pid=$!

for ((i = 0; i < 180; ++i)); do
  [[ ! -s "$proof/passed.json" && ! -s "$proof/failed.json" ]] || break
  kill -0 "$app_pid" 2>/dev/null || break
  sleep 0.5
done
if [[ -s "$proof/failed.json" ]]; then
  cat "$proof/failed.json"
  tail -n 40 "$proof/app.log"
  if [[ -s "$proof/scene.json" ]]; then
    python3 "$root/tests/visual/mikeview/check.py" "$proof"
  fi
  exit 1
fi
if [[ ! -s "$installed" || ! -s "$proof/passed.json" ]]; then
  tail -n 25 "$proof/app.log"
  exit 1
fi

python3 "$root/tests/visual/mikeview/check.py" "$proof"
