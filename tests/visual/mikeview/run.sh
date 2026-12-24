#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
set -euo pipefail

program=$(realpath "$1")
expected="$2"
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd)
proof="$root/shots/mikeview"
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT

mkdir -p "$proof" "$scratch/stage/mikeview-ci"
cp -a "$(dirname -- "$program")" "$scratch/app"
rm -rf -- "$scratch/app/modules" "$scratch/app/module"
mkdir -p "$scratch/app/module"
c++ -std=c++20 -O2 -Wall -Wextra -Werror -fPIC -shared \
  -I"$root/src" -isystem "$root/third_party/nlohmann" "$root/tests/visual/mikeview/probe.cpp" \
  -o "$scratch/stage/mikeview-ci/libbz-mikeview-ci.so"
cat > "$scratch/stage/mikeview-ci/module.json" <<'JSON'
{"id":"mikeview-ci","name":"MikeView CI probe","version":"0.1.0","abiVersion":1,"library":"bz-mikeview-ci","enabledByDefault":false,"requirements":{"os":["linux"]}}
JSON
cp "$root/LICENSE" "$scratch/stage/mikeview-ci/LICENSE"
python3 - "$scratch" <<'PY'
from pathlib import Path
from sys import argv
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

root = Path(argv[1])
with ZipFile(root / "app/module/mikeview-ci.bzmod", "w") as package:
    for source in sorted((root / "stage/mikeview-ci").iterdir()):
        entry = ZipInfo("mikeview-ci/" + source.name)
        entry.compress_type = ZIP_DEFLATED
        package.writestr(entry, source.read_bytes())
PY
(cd "$scratch/app/module" && sha256sum mikeview-ci.bzmod) > "$proof/package.sha256"
git rev-parse HEAD > "$proof/checkout.txt"

target="$scratch/app/$(basename -- "$program")"
if [[ "$expected" == bridge-diagnostic ]]; then
  if ! command -v gdb >/dev/null; then
    sudo apt-get install -y -qq gdb
  fi
  # Same CI build and packaged libraries, with symbol names preserved for GDB.
  cp "$root/build/linux-release/bin/breezecad" "$target"
  patchelf --set-rpath '$ORIGIN/lib' "$target"
  target="$scratch/app/mikeview-gdb"
  cat > "$target" <<'GDB'
#!/usr/bin/env bash
args=(-nx --batch -ex 'set pagination off' -ex 'set disable-randomization off'
      -ex 'set debuginfod enabled off' -ex 'handle SIGSEGV stop print nopass' -ex run -ex 'bt 40')
exec gdb "${args[@]}" --args "$(dirname -- "$0")/breezecad"
GDB
  chmod +x "$target"
  expected=bridge
fi
status=0
timeout 150 xvfb-run -a -s '-screen 0 1600x1000x24 -dpi 96' env -u LD_LIBRARY_PATH \
  python3 -u "$root/tests/visual/mikeview/drive.py" "$target" "$proof" "$scratch/work" "$expected" || status=$?
if [[ -s "$proof/scene.json" ]]; then
  python3 "$root/tests/visual/mikeview/check.py" "$proof" || status=$?
else
  status=1
fi
if ((status)); then
  tail -n 60 "$proof/app.log" || true
fi
exit "$status"
