#!/bin/sh
# Runtime installation shared by the developer build and the hmod.
# Reboot to remove all bind mounts.
set -eu
work=/tmp/controller-ui-dev
root=/usr/share/ui/snes-usa
cd "$work"
test -s controller-remap.so
test -s controller_config.lua
test -s init.json
test -s defaultscene.scn
test -s stock.md5
test -s dependencies.json
test -s controller-icon.png
test -s controller-icon.json
canoe_path=$(command -v canoe-shvc)
[ "$(md5sum "$canoe_path" | cut -d ' ' -f 1)" = 3a9abc86ebb61283dd461adcf87284ee ] || {
    echo "Unsupported Canoe binary. No mounts installed." >&2
    exit 1
}
[ ! -e /var/lib/clover/ui/init.json ] || {
    echo "Custom Clover UI already active. No mounts installed." >&2; exit 1
}
[ "$(md5sum /usr/bin/clover-canoe-shvc | cut -d ' ' -f 1)" = be072eb15d6dcc1eb95ffe90c6926b9d ] || {
    echo "Unsupported Canoe launcher. No mounts installed." >&2; exit 1
}
# Reuse the NES launcher's UI directory if its verified overlay is active.
ui_target=/usr/bin/clover-ui
if [ -d /tmp/nes-rewind-ui/ui ] && [ -f /etc/init.d/S02nesholda ] &&
   grep -Fq 'nes_hold_ui=/tmp/nes-rewind-ui/ui' /usr/bin/clover-ui; then
    ui_target=/tmp/nes-rewind-ui/ui
elif [ "$(md5sum /usr/bin/clover-ui | cut -d ' ' -f 1)" != aef9e31b9b77f291413e5c1cdcbbb3a9 ]; then
    echo "Unsupported Clover launcher. No mounts installed." >&2; exit 1
fi
paths="$ui_target /usr/bin/clover-canoe-shvc"
# Only add the optional policy to a compatible NES launcher.
nes=0
if [ -x /bin/clover-kachikachi ] && [ -x /bin/clover-kachikachi.orig ] &&
   grep -q '^# NES rewind v2' /bin/clover-kachikachi &&
   /bin/clover-kachikachi --check-rewind; then
    test -s nes-controls.so
    nes=1
    paths="$paths /bin/clover-kachikachi"
fi
for target in $paths; do
    if awk -v p="$target" '$5==p {found=1} END {exit !found}' /proc/self/mountinfo; then
        echo "Already mounted: $target. Reboot first." >&2;exit 1
    fi
done
(cd "$root" && md5sum -c "$work/stock.md5")
[ ! -e "$work/ui" ] || { echo "Remove stale $work/ui or reboot";exit 1; }
mkdir -p "$work/ui/resources/scripts" "$work/ui/resources/sprites"
for f in "$root"/*; do
    name=${f##*/}
    case "$name" in init.json|dependencies.json|resources) continue;; esac
    ln -s "$f" "$work/ui/$name"
done
for f in "$root"/resources/*; do
    name=${f##*/}
    case "$name" in defaultscene.scn|scripts|sprites) continue;; esac
    ln -s "$f" "$work/ui/resources/$name"
done
for f in "$root"/resources/scripts/*; do
    ln -s "$f" "$work/ui/resources/scripts/${f##*/}"
done
for f in "$root"/resources/sprites/*; do
    # Never copy over a symlink into the original firmware directory.
    case "${f##*/}" in controller-icon.png|controller-icon.json) continue;; esac
    ln -s "$f" "$work/ui/resources/sprites/${f##*/}"
done
cp controller-icon.png controller-icon.json "$work/ui/resources/sprites/"
cp dependencies.json "$work/ui/dependencies.json"
cp init.json "$work/ui/init.json"
cp defaultscene.scn "$work/ui/resources/defaultscene.scn"
cp controller_config.lua "$work/ui/resources/scripts/controller_config.lua"
if [ "$ui_target" = /usr/bin/clover-ui ]; then
    # Keep native launcher fallback and only shadow the tested SNES USA UI.
    sed 's|^for b in "/var/lib/clover/ui"|for b in "$controller_ui_path" "/var/lib/clover/ui"|' /usr/bin/clover-ui |
        sed '/^bootapp_path=""/a\controller_ui_path=/nonexistent\n[ "$UI" != snes-usa ] || controller_ui_path=/tmp/controller-ui-dev/ui' > "$work/launcher"
    grep -Fq 'for b in "$controller_ui_path" "/var/lib/clover/ui"' "$work/launcher"
    sh -n "$work/launcher"
    chmod 755 "$work/launcher"
    ui_source="$work/launcher"
else
    sh /etc/init.d/S02nesholda prepare-controller
    ui_source="$work/ui"
fi
# Add preload only to the real emulator launch, leaving the UI and other processes untouched.
sed '/^exec canoe-shvc /i\export CLOVER_CONTROLLER_PLATFORM=snes\nexport LD_PRELOAD="libdl.so.2:/tmp/controller-ui-dev/controller-remap.so${LD_PRELOAD:+:$LD_PRELOAD}"' /usr/bin/clover-canoe-shvc > "$work/canoe"
grep -Fq 'CLOVER_CONTROLLER_PLATFORM=snes' "$work/canoe"
if [ "$nes" = 1 ]; then
    sed '/^exec \/bin\/unblock-signals /i\export CLOVER_CONTROLLER_PLATFORM=nes\nexport LD_PRELOAD="/tmp/controller-ui-dev/nes-controls.so${LD_PRELOAD:+:$LD_PRELOAD}"' /bin/clover-kachikachi > "$work/kachi"
    grep -Fq 'CLOVER_CONTROLLER_PLATFORM=nes' "$work/kachi"
    sh -n "$work/kachi"
    chmod 755 "$work/kachi"
fi
sh -n "$work/canoe"
chmod 755 "$work/canoe"
mounted=""
rollback() { for t in $mounted; do umount "$t" || echo "Could not unmount $t; reboot required" >&2; done; }
trap rollback EXIT
mount --bind "$ui_source" "$ui_target"
mounted="$ui_target $mounted"
mount --bind "$work/canoe" /usr/bin/clover-canoe-shvc
mounted="/usr/bin/clover-canoe-shvc $mounted"
if [ "$nes" = 1 ]; then
    mount --bind "$work/kachi" /bin/clover-kachikachi
    mounted="/bin/clover-kachikachi $mounted"
fi
trap - EXIT
echo "Installed. Launch a game and return to reload Clover UI."
