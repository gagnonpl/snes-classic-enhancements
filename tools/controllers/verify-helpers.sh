#!/usr/bin/env bash
# Refuse host binaries or helpers requiring a newer glibc on the Mini.
set -euo pipefail
export LC_ALL=C
[[ $# = 3 ]] || { echo "Usage: $0 CONTROLLER_REMAP_SO NES_CONTROLS_SO UI_MERGE" >&2; exit 2; }
for lib in "$1" "$2"; do
    [[ -s "$lib" ]] || { echo "Missing helper: $lib" >&2; exit 1; }
    header=$(readelf -h "$lib")
    if ! grep -q 'Class: *ELF32' <<<"$header" ||
       ! grep -q 'Machine: *ARM *$' <<<"$header" ||
       ! grep -q 'Type: *DYN' <<<"$header" ||
       ! grep -q 'hard-float ABI' <<<"$header"; then
        echo "Expected an ARM32 hard-float shared object: $lib" >&2; exit 1
    fi
    versions=$(readelf -V "$lib" | grep -oE 'Name: GLIBC_[^[:space:]]+' || true)
    while read -r _ name; do
        [[ -n "$name" ]] || continue
        version=${name#GLIBC_}
        if [[ ! "$version" =~ ^[0-9]+(\.[0-9]+)+$ ]] ||
           [[ "$(printf '%s\n' "$version" 2.23 | sort -V | tail -n 1)" != 2.23 ]]; then
            echo "Unsupported $name in $lib (requires glibc 2.23 compatibility)" >&2; exit 1
        fi
    done <<<"$versions"
done
exports() { readelf --dyn-syms --wide "$1" | awk '$5=="GLOBAL" && $7!="UND" {print $8}'; }
canoe=$(exports "$1")
nes=$(exports "$2")
for symbol in canoe_profiles_abi_v1 clover_controller_settings_v1 SDL_PollEvent SDL_GameControllerGetButton SDL_GameControllerClose; do
    grep -qx "$symbol" <<<"$canoe" || { echo "Missing $symbol in Canoe helper" >&2; exit 1; }
done
grep -qx clover_controller_settings_v1 <<<"$nes" || { echo "Missing NES settings provider" >&2; exit 1; }
if grep -q '^SDL_' <<<"$nes"; then
    echo "NES policy must not export SDL hooks" >&2; exit 1
fi
merge=$3
[[ -s "$merge" ]] || { echo "Missing UI merger; run build-helpers.sh first" >&2; exit 1; }
header=$(readelf -h "$merge")
if ! grep -q 'Class: *ELF32' <<<"$header" ||
   ! grep -q 'Machine: *ARM *$' <<<"$header" ||
   ! grep -q 'Type: *EXEC' <<<"$header" ||
   ! grep -q 'hard-float ABI' <<<"$header"; then
    echo "Expected a static ARM32 hard-float executable: $merge" >&2; exit 1
fi
if readelf -l "$merge" | grep -qE 'INTERP|DYNAMIC'; then
    echo "UI merger must not require a dynamic loader: $merge" >&2; exit 1
fi
# If the toolchain declares a Linux ABI minimum, the Mini's 3.4 kernel
# must meet it. This protects static builds made with newer toolchains.
kernel_abi=$(readelf -n "$merge" | sed -n 's/.*OS: Linux, ABI: //p' | head -n 1)
if [[ -n "$kernel_abi" && "$(printf '%s\n' "$kernel_abi" 3.4.113 | sort -V | tail -n 1)" != 3.4.113 ]]; then
    echo "UI merger requires Linux $kernel_abi, newer than the Mini's kernel" >&2; exit 1
fi
echo "Controller helpers passed architecture, symbol, static-link and glibc checks."
