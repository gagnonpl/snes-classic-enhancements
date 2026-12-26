#!/usr/bin/env bash
# Package a verified firmware with the already-built module helpers. No compiler is used.
set -euo pipefail
export LC_ALL=C
fail() { echo "ERROR: $*" >&2; exit 1; }
if (( $# < 1 || $# > 2 )); then
    echo "Usage: $0 NES-FIRMWARE.hsqs [OUTPUT.hmod]" >&2
    exit 2
fi
for tool in tar install find sort xargs mktemp realpath md5sum awk cut; do
    command -v "$tool" >/dev/null || fail "Missing packaging tool: $tool"
done
tools=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd -- "$tools/../.." && pwd)
module="$repo/hmods/nes-integration"
[[ -f "$1" && -r "$1" ]] || fail "Cannot read firmware: $1"
image=$(realpath -- "$1")
out=$(realpath -m -- "${2:-$repo/hmods/nes-integration.hmod}")
[[ "$out" == *.hmod && ! -d "$out" ]] || fail "Output must be a .hmod file."
[[ -d "$(dirname -- "$out")" ]] || fail "Output directory does not exist."
[[ "$image" != "$out" ]] || fail "Input and output cannot be the same file."
md5() { md5sum < "$1" | cut -d ' ' -f 1; }
hash=$(md5 "$image")
firmware=$(awk -v hash="$hash" '$1 == hash {print $2}' "$tools/supported-firmwares.md5")
[[ -n "$firmware" ]] || fail "Unsupported firmware MD5: $hash (see supported-firmwares.md5)"
expected_payload=$(awk -v fw="$firmware" '$2 == fw {print $1}' "$tools/supported-payloads.md5")
[[ "$expected_payload" =~ ^[0-9a-f]{32}$ ]] || fail "Missing payload checksum for $firmware"
echo "Verified firmware: $firmware ($hash)"
command -v unsquashfs >/dev/null || fail 'Install squashfs-tools first.'
for helper in bin/unblock-signals usr/lib/kachi-playtime.so; do
    [[ -f "$module/$helper" && -s "$module/$helper" ]] ||
        fail "Missing prebuilt helper: $module/$helper. Use a complete release; developers can run $tools/build-helpers.sh."
done

stage=$(mktemp -d)
tmpout=""
trap 'rm -rf -- "$stage"; if [[ -n "$tmpout" ]]; then rm -f -- "$tmpout"; fi' EXIT
echo "Extracting Kachikachi and its resources..."
unsquashfs -no-progress -d "$stage/extracted" "$image" \
    usr/bin/kachikachi usr/bin/clover-kachikachi usr/share/kachikachi
# Require all known files and reject unexpected links or special files.
for f in usr/bin/kachikachi usr/bin/clover-kachikachi \
    usr/share/kachikachi/fds_bios.bin usr/share/kachikachi/tv_overlay_hi.png \
    usr/share/kachikachi/tv_overlay_lo.png; do
    [[ -f "$stage/extracted/$f" && -s "$stage/extracted/$f" && ! -L "$stage/extracted/$f" ]] ||
        fail "Missing or invalid firmware file: $f"
done
[[ -z $(find "$stage/extracted/usr/share/kachikachi" ! -type d ! -type f -print -quit) ]] ||
    fail "Unexpected resource type in firmware."
(
    cd "$stage/extracted"
    { printf '%s\0' usr/bin/kachikachi usr/bin/clover-kachikachi
      find usr/share/kachikachi -type f -print0; } | sort -z | xargs -0 -r md5sum
) > "$stage/payload.md5"
[[ "$(md5 "$stage/payload.md5")" == "$expected_payload" ]] ||
    fail 'Extracted payload does not match the tested firmware.'
echo "Verified extracted payload."

# Explicit file list, not the whole repo: no build scripts, ROMs or full firmware
# are copied into the archive. Hakchi generates the uninstall manifest.
pkg="$stage/package"
mkdir -p "$pkg/bin" "$pkg/usr/lib" "$pkg/usr/share"
install -m644 "$module/readme.md" "$pkg/readme.md"
if [[ "$firmware" == dp-nes-release-* || "$firmware" == dp-hvc-release-* ]]; then
    LC_ALL=C grep -aFq 'kachi_rewind_abi_v2' "$module/usr/lib/kachi-playtime.so" ||
        fail "Stale NES helper. Run bash tools/nes-integration/build-helpers.sh first."
    install -Dm755 "$repo/src/nes-integration/nes-hold-a.sh" "$pkg/etc/init.d/S02nesholda"
    install -Dm644 "$repo/src/nes-integration/nes-hold-a.lua" "$pkg/etc/nes-integration/nes-hold-a.lua"
fi
install -m755 "$module/bin/clover-kachikachi" "$pkg/bin/clover-kachikachi"
install -m755 "$module/bin/unblock-signals" "$pkg/bin/unblock-signals"
install -m644 "$module/usr/lib/kachi-playtime.so" "$pkg/usr/lib/kachi-playtime.so"
install -m755 "$stage/extracted/usr/bin/kachikachi" "$pkg/bin/kachikachi"
install -m755 "$stage/extracted/usr/bin/clover-kachikachi" "$pkg/bin/clover-kachikachi.orig"
cp -R "$stage/extracted/usr/share/kachikachi" "$pkg/usr/share/"
find "$pkg/usr/share/kachikachi" -type d -exec chmod 755 {} +
find "$pkg/usr/share/kachikachi" -type f -exec chmod 644 {} +

tmpout=$(mktemp -- "$(dirname -- "$out")/.kachikachi-hmod.XXXXXXXX")
tar --owner=0 --group=0 --numeric-owner -czf "$tmpout" -C "$pkg" .
chmod 644 "$tmpout"
mv -f -- "$tmpout" "$out"
tmpout=""
echo "Created: $out"
echo "This hmod contains Nintendo firmware files for your own local use; do not redistribute it."
