#!/usr/bin/env bash
# Developer-only. Build and verify the two ARM helpers; no firmware is needed.
set -euo pipefail
export LC_ALL=C
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."
cc=${CC:-arm-linux-gnueabihf-gcc}

show_requirements() {
    echo "On Ubuntu/WSL:" >&2
    echo "  sudo apt install gcc-arm-linux-gnueabihf libc6-dev-armhf-cross binutils" >&2
}

missing=0
for tool in "$cc" readelf install mktemp grep sort tail; do
    if ! command -v "$tool" >/dev/null; then
        echo "Missing developer tool: $tool" >&2
        missing=1
    fi
done
if (( missing )); then
    show_requirements
    exit 1
fi

target=$("$cc" -dumpmachine) || {
    echo "Could not query compiler target: $cc" >&2
    exit 1
}
if [[ "$target" != arm*-*gnueabihf* ]]; then
    echo "Wrong compiler target: $target; expected 32-bit ARM Linux hard-float." >&2
    echo "Set CC to an ARM hard-float cross-compiler." >&2
    exit 1
fi

stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
echo "Compiling unblock-signals ($target)..."
if ! "$cc" -std=c99 -Wall -Wextra -Os -static -s \
    src/nes-integration/unblock-signals.c -o "$stage/unblock-signals"; then
    echo 'Static ARM helper compilation failed. Check compiler, ARM glibc headers and static libraries.' >&2
    show_requirements
    exit 1
fi
echo "Compiling kachi-playtime.so..."
# C99 + 32-bit time avoids __isoc23_fscanf and __clock_gettime64 on newer glibc.
if ! "$cc" -std=c99 -D_TIME_BITS=32 -Wall -Wextra -Os -s -fPIC -shared \
    -marm -Isrc/common -Wl,-z,defs \
    src/nes-integration/{kachi-playtime,kachi-rewind,kachi-frames}.c src/common/{pad,quick-slot}.c \
    -ldl -o "$stage/kachi-playtime.so"; then
    echo 'ARM shared library compilation failed. Check compiler, ARM glibc headers and libraries.' >&2
    show_requirements
    exit 1
fi
if ! bash tools/nes-integration/verify-helpers.sh "$stage/unblock-signals" "$stage/kachi-playtime.so"; then
    echo "Helper verification failed; previously built helpers have not been changed." >&2
    echo "Use an ARM hard-float toolchain whose glibc ABI is compatible with 2.23." >&2
    exit 1
fi

install -Dm755 "$stage/unblock-signals" hmods/nes-integration/bin/unblock-signals
install -Dm644 "$stage/kachi-playtime.so" hmods/nes-integration/usr/lib/kachi-playtime.so
echo "Built hmods/nes-integration/bin/unblock-signals and hmods/nes-integration/usr/lib/kachi-playtime.so"
