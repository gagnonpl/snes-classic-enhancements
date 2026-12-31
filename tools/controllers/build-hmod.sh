#!/usr/bin/env bash
# Package prebuilt helpers and the checked-in UI delta. No firmware or compiler.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
module="$repo/hmods/controller-enhancements"
src="$repo/src/controllers"
out=${1:-$repo/hmods/button-mapping-quicksave.hmod}
[[ $# -le 1 && "$out" == *.hmod && ! -d "$out" ]] || {
    echo "Usage: $0 [OUTPUT.hmod]" >&2; exit 2
}
libs="$module/usr/lib/controller-config"
bash "$here/verify-helpers.sh" "$libs/controller-remap.so" "$libs/nes-controls.so" "$libs/ui-merge"
stage=$(mktemp -d)
chmod 755 "$stage"
tmpout=""
trap 'rm -rf "$stage"; if [[ -n "$tmpout" ]]; then rm -f "$tmpout"; fi' EXIT
install -Dm644 "$module/readme.md" "$stage/readme.md"
install -Dm755 "$module/etc/init.d/S03controllerconfig" "$stage/etc/init.d/S03controllerconfig"
for f in stock.md5 patched.md5 init.delta dependencies.delta defaultscene.delta controller-icon.json; do
    install -Dm644 "$module/etc/controller-config/ui/$f" "$stage/etc/controller-config/ui/$f"
done
for profile in "$module/etc/controller-config/ui/"*/; do
    [[ -d "$profile" ]] || continue
    name=${profile%/}; name=${name##*/}
    [[ "$name" =~ ^[0-9a-f]{32}$ ]] || continue
    for f in stock.md5 patched.md5 init.delta; do
        install -Dm644 "$profile/$f" "$stage/etc/controller-config/ui/$name/$f"
    done
    if [[ -f "$profile/dependencies.delta" ]]; then
        install -Dm644 "$profile/dependencies.delta" "$stage/etc/controller-config/ui/$name/dependencies.delta"
    fi
done
for f in controller_config.lua controller-icon.png controller-icon-eur.png; do
    install -Dm644 "$src/$f" "$stage/etc/controller-config/$f"
done
install -Dm755 "$src/install.sh" "$stage/etc/controller-config/install.sh"
for f in controller-remap.so nes-controls.so; do
    install -Dm644 "$libs/$f" "$stage/usr/lib/controller-config/$f"
done
install -Dm755 "$libs/ui-merge" "$stage/usr/lib/controller-config/ui-merge"
tmpout=$(mktemp "$(dirname "$out")/.controller-config.XXXXXXXX")
tar --owner=0 --group=0 --numeric-owner -czf "$tmpout" -C "$stage" .
chmod 644 "$tmpout"
mv -f "$tmpout" "$out"
tmpout=""
echo "Created $out"
