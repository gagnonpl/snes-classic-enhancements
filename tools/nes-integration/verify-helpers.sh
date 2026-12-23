#!/usr/bin/env bash
# Both helpers must run on the Mini's 32-bit ARM hard-float glibc 2.23 ABI.
set -euo pipefail
export LC_ALL=C
if (( $# != 2 )); then
    echo "Usage: $0 UNBLOCK_SIGNALS PLAYTIME_SO" >&2
    exit 2
fi
command -v readelf >/dev/null || { echo 'Install binutils first.' >&2; exit 1; }
for helper in "$@"; do
    [[ -s "$helper" ]] || { echo "Missing helper: $helper" >&2; exit 1; }
    info=$(readelf -h "$helper")
    if ! grep -qE 'Class: *ELF32' <<< "$info" ||
       ! grep -qE 'Machine: *ARM *$' <<< "$info" ||
       ! grep -q 'hard-float ABI' <<< "$info"; then
        echo "Not an ARM32 hard-float ELF: $helper" >&2
        exit 1
    fi
done
if readelf -l "$1" | grep -q 'INTERP'; then
    echo 'unblock-signals must be statically linked.' >&2
    exit 1
fi
if ! readelf -h "$2" | grep -qE 'Type: *DYN'; then
    echo 'kachi-playtime.so must be a shared object.' >&2
    exit 1
fi
versions=$(readelf -V "$2" | grep -oE 'Name: GLIBC_[^[:space:]]+' || true)
while read -r name version; do
    [[ -n "$version" ]] || continue
    version=${version#GLIBC_}
    if [[ ! "$version" =~ ^[0-9]+(\.[0-9]+)+$ ]] ||
       [[ "$(printf '%s\n' "$version" 2.23 | sort -V | tail -n 1)" != 2.23 ]]; then
        echo "Unsupported glibc requirement: GLIBC_$version" >&2
        exit 1
    fi
done <<< "$versions"
echo "ARM helpers passed architecture and glibc checks."
