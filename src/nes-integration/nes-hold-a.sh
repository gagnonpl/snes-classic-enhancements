#!/bin/sh
# Only bind the launcher after all staged resources have been verified.
set -eu
export LC_ALL=C
work=/tmp/nes-rewind-ui
launcher=/usr/bin/clover-ui
script=/etc/nes-integration/nes-hold-a.lua
hash() { md5sum "$1" | cut -d ' ' -f 1; }
json_hash() { tr -d "\\r\\n" < "$1" | md5sum | cut -d " " -f 1; }

# Both consumers supply a private directory with real, writable JSON files.
# Do not follow links into the firmware when replacing staged files.
prepare_ui() {
    cd "$1"
    for file in init.json dependencies.json resources/defaultscene.scn; do
        [ -f "$file" ] && [ ! -L "$file" ] || return 1
    done
    [ ! -e resources/scripts/nes-hold-a.lua ] && [ ! -L resources/scripts/nes-hold-a.lua ] || return 1
    cp "$script" resources/scripts/nes-hold-a.lua
    sed 's|],"worldUnitsPerMeter":|,"/scripts/nes-hold-a.lua"],"worldUnitsPerMeter":|' init.json > init.tmp
    # Saved slots advertise Hold A for rewind; floating slots advertise Y/A
    # for save. The yellow prompt distinguishes Save from Press and Hold.
    sed -e 's/icon_A_resume\.png","refCount":1}/icon_A_resume.png","refCount":3}/' \
        -e 's/icon_A_light\.png","refCount":5}/icon_A_light.png","refCount":6}/' \
        -e 's/ff9fb46c-ad68-46f6-9e87-7108e2080773","refCount":451}/ff9fb46c-ad68-46f6-9e87-7108e2080773","refCount":454}/' \
        -e 's/9db70803-c729-4933-899a-3903a70e522a","refCount":52}/9db70803-c729-4933-899a-3903a70e522a","refCount":55}/' \
        dependencies.json > deps.tmp
    # Work on the verified compact scene structure. Clone only the native
    # glyph/label nodes; give every new node and component a distinct ID.
    awk -v region="${2:-snes-usa}" '
    function clone(node, prefix) {
        if (gsub(/"id":"[0-9a-f]+-/, "\"id\":\"" prefix "-", node) != 2) exit 1
        return node
    }
    function hud(s, mode, item, button, labelid, caption, suffix, serial,    base,pos,start,rest,splitAt,stopAt,x,label,a,closeLabel) {
        base = index(s, "\"name\":\"" mode "\"")
        if (!base) exit 1
        pos = index(substr(s,base), "\"name\":\"" item "\"")
        if (!pos) exit 1
        pos += base - 1
        rest = substr(s,pos)
        start = index(rest, "\"children\":[")
        if (!start) exit 1
        start += length("\"children\":[")
        pos += start - 1
        rest = substr(s,pos)
        splitAt = index(rest, ",{\"id\":\"")
        stopAt = index(rest, "],\"scriptType\":\"sys_hud\"")
        if (!splitAt || stopAt <= splitAt) exit 1
        x = substr(rest,1,splitAt-1)
        label = substr(rest,splitAt+1,stopAt-splitAt-1)
        a = clone(x,"a5498c1" serial)
        closeLabel = clone(label,"da2f536" serial)
        if (!sub(/"hud_1_sprite"/, "\"hud_3_sprite\"", a)) exit 1
        if (!sub(button, "icon_A_resume.png", a)) exit 1
        if (!sub(/"hud_2_label"/, "\"hud_4_label\"", closeLabel)) exit 1
        if (!sub(labelid, suffix, closeLabel)) exit 1
        if (!sub(labelid, caption, label)) exit 1
        sub(/"wrapWidth":120/, "\"wrapWidth\":240", label)
        return substr(s,1,pos-1) x "," label "," a "," closeLabel substr(rest,stopAt)
    }
    function prompt(s,    start,sep,last,rest,y,label,a,slash) {
        # Exact IDs identify the single yellow prompt in the floating card.
        start = index(s, "{\"id\":\"50428761-e74d-4b4e-8183-b53311d3634f\"")
        if (!start) exit 1
        rest = substr(s,start)
        sep = index(rest, ",{\"id\":\"f9528918-f67e-4523-96a3-b4f4a02ef8f6\"")
        # Final label closes immediately before the parent children array.
        last = index(rest, "],\"scriptType\":\"WorldNode\",\"properties\":{}}]")
        if (!sep || last <= sep) exit 1
        last += length("],\"scriptType\":\"WorldNode\",\"properties\":{}}")
        y = substr(rest,1,sep-1)
        label = substr(rest,sep+1,last-sep-1)
        if (!sub(/"size":\[36,36\]/, "\"size\":[30,30]", y)) exit 1
        if (!sub(/"wordWrap":true/, "\"wordWrap\":false", label)) exit 1
        a = clone(y,"af6a6412")
        slash = clone(label,"af6a6413")
        if (!sub(/"name":"icon"/, "\"name\":\"icon_a\"", a)) exit 1
        if (!sub(/icon_Y_light[.]png/, "icon_A_light.png", a)) exit 1
        if (!sub(/"name":"label"/, "\"name\":\"hold_slash\"", slash)) exit 1
        if (!sub(/@sys_resume_hud_Register/, "/", slash)) exit 1
        sub(/"alignment":"Left"/, "\"alignment\":\"Center\"", slash)
        # Reasonable initial positions before the Lua refresh measures text.
        sub(/"transform":\[1,0,0,0,1,0\]/, "\"transform\":[1,0,-85,0,1,0]", y)
        sub(/"transform":\[1,0,0,0,1,0\]/, "\"transform\":[1,0,-45,0,1,0]", a)
        sub(/"transform":\[1,0,18,0,1,0\]/, "\"transform\":[1,0,-65,0,1,5]", slash)
        sub(/"transform":\[1,0,18,0,1,0\]/, "\"transform\":[1,0,36,0,1,5]", label)
        return substr(s,1,start-1) y "," label "," a "," slash substr(rest,last)
    }
    {
        # The Japanese HUD font does not contain the full Latin alphabet.
        # Use the stock Japanese replay term and explicitly label the A hold.
        if (region == "shvc")
            s = hud($0,"hud_locked","hud_item4_rollBack","icon_X_resume[.]png","@sys_resume_hud_Rollback","リプレイ または","長押し",1)
        else
            s = hud($0,"hud_locked","hud_item4_rollBack","icon_X_resume[.]png","@sys_resume_hud_Rollback","Rewind (or hold",")",1)
        s = hud(s,"hud_float","hud_item3_register","icon_Y_resume[.]png","@sys_resume_hud_Register","/","@sys_resume_hud_Register",2)
        print prompt(s)
    }
    ' resources/defaultscene.scn > scene.tmp
    grep -Fq '"/scripts/nes-hold-a.lua"' init.tmp
    grep -Fq 'icon_A_resume.png","refCount":3}' deps.tmp
    grep -Fq 'icon_A_light.png","refCount":6}' deps.tmp
    grep -Fq 'icon_X_resume.png","refCount":2}' deps.tmp
    grep -Fq 'ff9fb46c-ad68-46f6-9e87-7108e2080773","refCount":454}' deps.tmp
    grep -Fq '9db70803-c729-4933-899a-3903a70e522a","refCount":55}' deps.tmp
    [ "$(grep -o 'icon_X_resume.png' scene.tmp | wc -l)" -eq 2 ]
    [ "$(grep -o 'icon_A_resume.png' scene.tmp | wc -l)" -eq 3 ]
    [ "$(grep -o '"name":"hold_slash"' scene.tmp | wc -l)" -eq 1 ]
    mv init.tmp init.json
    mv deps.tmp dependencies.json
    mv scene.tmp resources/defaultscene.scn
}

case "${1:-start}" in
    prepare-controller)
        # Called by S03 after it has verified the active stock UI.
        if [ -f /usr/share/ui/shvc/init.json ]; then
            prepare_ui /tmp/controller-ui-dev/ui shvc
        else
            prepare_ui /tmp/controller-ui-dev/ui
        fi
        exit 0 ;;
    start) ;;
    *) exit 0 ;;
esac

exec >>/tmp/nes-hold-a.log 2>&1
skip() { echo "Skipping Hold A: $*"; exit 0; }
[ ! -e /var/lib/clover/disable-nes-hold-a ] || skip disabled
[ -f "$script" ] || skip "missing Lua script"
[ -x /bin/clover-kachikachi ] && grep -q '^# NES rewind v2' /bin/clover-kachikachi &&
    /bin/clover-kachikachi --check-rewind || skip "unsupported emulator or stale helpers"
[ "$(hash "$launcher")" = aef9e31b9b77f291413e5c1cdcbbb3a9 ] || skip "different launcher"
[ ! -e /var/lib/clover/ui/init.json ] || skip "custom UI already active"
root=
for r in snes-usa snes-eur shvc; do
    [ -f "/usr/share/ui/$r/init.json" ] || continue
    [ -z "$root" ] || skip "multiple SNES UI roots"
    root="/usr/share/ui/$r"
done
[ -n "$root" ] || skip "missing stock SNES UI"
region=${root##*/}
init_hash=$(hash "$root/init.json")
deps_hash=a2c8d5885ba7d650300aae9d4f8d9695
pad_hash=be81df1464b881831e6741ed7d2b1ad9
patched_deps=46ceadfc28f80b84976caa4218029391
patched_scene=2457ae42fb1a15c94b61d6d92868358b
case "$region:$init_hash" in
    snes-usa:b1835de274cae8465996916f09ed1f93)
        patched_init=bd5b4f8a50c04929a4e13db4df0bc38f ;;
    snes-usa:008f604320373287bfb86ce2aa391fa7)
        patched_init=ab1b205812ad38d9b46443d3ed38f73a
        pad_hash=2bd62d6108d2142f2e2dd52b318598cc ;;
    snes-eur:4e73933783cb0513abf6f1dea635ba3f)
        patched_init=e523d2a31dd0e14a9bc06f9f97f014bc ;;
    snes-eur:fe4671569ab21bcd6826a130e970462b)
        patched_init=0d6fc82b7d48a07357796d22b01811a7
        pad_hash=2bd62d6108d2142f2e2dd52b318598cc ;;
    shvc:ad7be206b07f14a1051510c41bbac3c8)
        patched_init=891111bfc3386a4a5285629092029e45
        deps_hash=539f2cc6757e388cfd1de29196aacffb
        patched_deps=68e859cf1ab7c25c5ddd586e2bd4b0d6
        patched_scene=e3fb210014cf8953616e037caf58f2d4 ;;
    *) skip "unrecognized $region UI $init_hash" ;;
esac
if awk -v p="$launcher" '$5==p {found=1} END {exit !found}' /proc/self/mountinfo; then
    skip "launcher already mounted"
fi
(cd "$root" && md5sum -c - <<SUMS
$init_hash  init.json
$deps_hash  dependencies.json
c69cce6da91495e50367848f54e33fb3  resources/defaultscene.scn
ca5156a1e25b47fa5a41ed4188ba3e98  resources/scripts/sys_resume_lockmode.lua
500fb2b4fb0ca1044ac5ff5d9881b2b7  resources/scripts/sys_resume_floating_card.lua
04b0f20f20b6cb19d9fed463d0787a65  resources/scripts/sys_resumedatalist.lua
$pad_hash  resources/scripts/app/clover_pad.lua
63146bec01c164fb93e3730f936fab69  resources/scripts/gui/gui.lua
SUMS
) || skip "unrecognized Clover resources"
mkdir -m 755 "$work" || skip "already staged"
ui="$work/ui"
mkdir -p "$ui/resources/scripts"
for f in "$root"/*; do
    case "${f##*/}" in resources|init.json|dependencies.json) continue ;; esac
    ln -s "$f" "$ui/"
done
for f in "$root"/resources/*; do
    case "${f##*/}" in scripts|defaultscene.scn) continue ;; esac
    ln -s "$f" "$ui/resources/"
done
for f in "$root"/resources/scripts/*; do ln -s "$f" "$ui/resources/scripts/"; done
cp "$root"/init.json "$root"/dependencies.json "$ui/"
cp "$root/resources/defaultscene.scn" "$ui/resources/"
prepare_ui "$ui" "$region"
[ "$(json_hash init.json)" = "$patched_init" ] || skip "unexpected script list"
[ "$(json_hash dependencies.json)" = "$patched_deps" ] || skip "unexpected dependency count"
[ "$(json_hash resources/defaultscene.scn)" = "$patched_scene" ] || skip "unexpected scene"
sed '/^bootapp_path=""/a\
nes_hold_ui=/nonexistent\
[ "$UI" != snes-usa ] || nes_hold_ui=/tmp/nes-rewind-ui/ui
s|^for b in "/var/lib/clover/ui" |for b in "/var/lib/clover/ui" "$nes_hold_ui" |' "$launcher" | sed "s/!= snes-usa ]/!= $region ]/" > "$work/launcher"
grep -Fq 'for b in "/var/lib/clover/ui" "$nes_hold_ui" ' "$work/launcher"
sh -n "$work/launcher"
chmod 755 "$work/launcher"
cd /
mount --bind "$work/launcher" "$launcher"
echo "Hold A overlay installed"
