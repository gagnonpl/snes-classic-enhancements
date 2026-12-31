#!/usr/bin/env bash
# Developer build; no firmware or UI export required.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
src="$repo/src/controllers"
common="$repo/src/common"
out=${1:-$repo/hmods/controller-enhancements/usr/lib/controller-config}
cc=${CC:-arm-linux-gnueabihf-gcc}
command -v "$cc" >/dev/null || { echo "Set CC to an ARM hard-float cross-compiler." >&2; exit 1; }
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
flags=(-std=c99 -D_TIME_BITS=32 -Os -Wall -Wextra -marm -fPIC -shared "-I$common" -Wl,-z,defs)
"$cc" "${flags[@]}" "$src"/{controller-remap,canoe-quicksave}.c "$common"/{pad,quick-slot}.c -ldl -o "$stage/controller-remap.so"
"$cc" "${flags[@]}" "$src/controller-remap.c" -o "$stage/nes-controls.so"
# A standalone, statically linked helper avoids requiring Python, jq or a
# newer dynamic glibc on the Mini. Only the modified-UI path executes it.
"$cc" -std=c99 -Os -Wall -Wextra -marm -static -no-pie -s \
    "$src/ui-merge.c" -o "$stage/ui-merge"
bash "$here/verify-helpers.sh" "$stage/controller-remap.so" "$stage/nes-controls.so" "$stage/ui-merge"
install -Dm644 "$stage/controller-remap.so" "$out/controller-remap.so"
install -Dm644 "$stage/nes-controls.so" "$out/nes-controls.so"
install -Dm755 "$stage/ui-merge" "$out/ui-merge"
echo "Built controller helpers in $out"
