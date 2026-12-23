#!/usr/bin/env bash
# Extract and fingerprint the Kachikachi payload from user-supplied NES/Famicom Mini firmware images.
# Requires squashfs-tools and GNU coreutils (e.g. Ubuntu/WSL).
set -euo pipefail
export LC_ALL=C

if (( $# == 0 )); then
    echo "Usage: $0 IMAGE.hsqs [IMAGE.hsqs ...]" >&2
    echo "Optional: OUT_DIR=/path/to/new/output-directory" >&2
    exit 2
fi
command -v unsquashfs >/dev/null || { echo 'Install squashfs-tools first.' >&2; exit 1; }

out=${OUT_DIR:-nes-firmware-probe}
if [[ -e "$out" ]]; then
    echo "Output directory already exists: $out (choose a new OUT_DIR)." >&2
    exit 1
fi
for image in "$@"; do
    [[ -f "$image" && -r "$image" ]] || { echo "Cannot read firmware: $image" >&2; exit 1; }
done
mkdir -p -- "$out"
report="$out/firmwares.tsv"
printf 'Firmware\tFirmware_MD5\tKachikachi_MD5\tLauncher_MD5\tPayload_MD5\n' > "$report"
failed=0
for image in "$@"; do
    name=${image##*/}
    dest="$out/$name"
    if [[ -e "$dest" ]]; then
        echo "Duplicate firmware filename: $name" >&2
        failed=1
        continue
    fi
    echo "Extracting $image ..." >&2
    if ! unsquashfs -no-progress -d "$dest" "$image" \
        usr/bin/kachikachi usr/bin/clover-kachikachi usr/share/kachikachi >&2; then
        echo "Extraction failed: $image" >&2
        failed=1
        continue
    fi
    missing=0
    for f in usr/bin/kachikachi usr/bin/clover-kachikachi \
        usr/share/kachikachi/fds_bios.bin usr/share/kachikachi/tv_overlay_hi.png \
        usr/share/kachikachi/tv_overlay_lo.png; do
        if [[ ! -s "$dest/$f" || -L "$dest/$f" ]]; then
            echo "Missing or unexpected payload file: $name/$f" >&2
            missing=1
        fi
    done
    if (( missing )); then
        failed=1
        continue
    fi
    if [[ -n $(find "$dest/usr/share/kachikachi" -type l -print -quit) ]]; then
        echo "Unexpected resource symlink: $name" >&2
        failed=1
        continue
    fi
    (
        cd "$dest"
        { printf '%s\0' usr/bin/kachikachi usr/bin/clover-kachikachi
          find usr/share/kachikachi -type f -print0; } | sort -z | xargs -0 -r md5sum
    ) > "$dest/payload-files.md5"
    md5() { md5sum < "$1" | cut -d ' ' -f 1; }
    printf '%s\t%s\t%s\t%s\t%s\n' \
        "$name" "$(md5 "$image")" "$(md5 "$dest/usr/bin/kachikachi")" \
        "$(md5 "$dest/usr/bin/clover-kachikachi")" \
        "$(md5 "$dest/payload-files.md5")" >> "$report"
    if command -v readelf >/dev/null; then
        readelf -h -l -d -V "$dest/usr/bin/kachikachi" > "$dest/elf-info.txt" || true
    fi
done
cat "$report"
printf '\nFull payload groups (identical hash = identical extracted regular files):\n'
awk -F '\t' 'NR>1 { print $5 "  " $1 }' "$report" | sort
printf '\nReport: %s\n' "$report"
exit "$failed"
