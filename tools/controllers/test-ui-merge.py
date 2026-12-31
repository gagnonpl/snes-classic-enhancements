#!/usr/bin/env python3
"""Host regression for the controller UI merger and boot staging.

Usage: python3 tools/controllers/test-ui-merge.py [stock-ui.tar.gz | UI directory]
Uses a user-supplied US stock dump, not bundled firmware resources.
The test executes a native host build of the merger and mocks only the
final install/bind-mount step. It does not modify the console.
"""
import copy
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PAYLOAD = ROOT / "hmods/controller-enhancements/etc/controller-config"
BOOT = ROOT / "hmods/controller-enhancements/etc/init.d/S03controllerconfig"
STOCK = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "clover-ui-resources.tar.gz"
FILES = ("init.json", "dependencies.json", "resources/defaultscene.scn",
         "resources/scripts/sys_menubaru.lua")


def child(node, name):
    return next(x for x in node["children"] if x["name"] == name)


def menu(scene):
    return child(child(child(child(scene["rootWorldNode"], "homemenu"),
                             "elements"), "menubar_upper"), "elements")


def digest(path):
    return hashlib.md5(path.read_bytes()).hexdigest()


with tempfile.TemporaryDirectory(prefix="controller-merge-test-") as scratch:
    tmp = Path(scratch)
    stock = tmp / "stock"
    libs = tmp / "libs"
    payload = tmp / "payload"
    work = tmp / "work"
    liveroot = tmp / "ui"
    live = liveroot / "snes-usa"
    squashfs = tmp / "squashfs"
    libs.mkdir()
    shutil.copytree(PAYLOAD, payload)
    if STOCK.is_file():
        with tarfile.open(STOCK, "r:*") as archive:
            for rel in FILES:
                entry = archive.getmember(rel)
                assert entry.isfile(), rel
                output = stock / rel
                output.parent.mkdir(parents=True, exist_ok=True)
                output.write_bytes(archive.extractfile(entry).read())
    else:
        for rel in FILES:
            output = stock / rel
            output.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(STOCK / rel, output)
    subprocess.run([os.environ.get("CC", "cc"), "-std=c99", "-O2", "-Wall", "-Wextra",
                    "-Werror", str(ROOT/"src/controllers/ui-merge.c"),
                    "-o", str(libs/"ui-merge")], check=True)
    for name in ("controller-remap.so", "nes-controls.so"):
        (libs/name).write_text("placeholder")
    for name in ("controller_config.lua", "controller-icon.png", "controller-icon-eur.png"):
        shutil.copyfile(ROOT/"src/controllers"/name, payload/name)

    def mock_boot():
        s = BOOT.read_text()
        s = s.replace("payload=/etc/controller-config", f"payload={payload}")
        s = s.replace("libs=/usr/lib/controller-config", f"libs={libs}")
        s = s.replace("work=/tmp/controller-ui-dev", f"work={work}")
        s = s.replace('stock="/var/squashfs$root"', f'stock="{squashfs}$root"')
        s = s.replace("/usr/share/ui/", f"{liveroot}/")
        (tmp/"boot").write_text(s)

        (payload/"install.sh").write_text(
            f'#!/bin/sh\nset -eu\n(cd "{live}" && md5sum -c "{work}/live.md5")\n'
            f'touch "{tmp}/installed"\n'
        )

    mock_boot()

    def reset(*, baseline=True):
        shutil.rmtree(work, ignore_errors=True)
        shutil.rmtree(live, ignore_errors=True)
        shutil.rmtree(squashfs, ignore_errors=True)
        (tmp/"installed").unlink(missing_ok=True)
        shutil.copytree(stock, live)
        if baseline:
            shutil.copytree(stock, Path(str(squashfs)+str(live)))

    def boot(ok=True):
        before = {rel: digest(live/rel) for rel in FILES}
        proc = subprocess.run(["sh", str(tmp/"boot"), "prepare"],
                              capture_output=True, text=True)
        assert (proc.returncode == 0) == ok, proc.stdout + proc.stderr
        assert (tmp/"installed").exists() == ok
        assert before == {rel: digest(live/rel) for rel in FILES}, "Changed original UI"
        return proc.stdout + proc.stderr

    # A clean UI still uses the exact existing recipe with no squashfs fallback.
    reset(baseline=False)
    log = boot()
    assert "Merging live" not in log
    assert digest(work/"controller-icon.png") == digest(payload/"controller-icon.png")
    expected = {}
    for line in (payload/"ui/patched.md5").read_text().splitlines():
        md5, name = line.split()
        assert digest(work/name) == md5, name
        expected[name] = json.loads((work/name).read_bytes())
    print("PASS stock path: exact existing output, without fallback")

    # Pretty-printed third-party modifications to all three JSON resources.
    reset()
    scenes = json.loads((live/FILES[2]).read_bytes())
    init = json.loads((live/FILES[0]).read_bytes())
    deps = json.loads((live/FILES[1]).read_bytes())
    extra = {"id":"another-mod", "name":"another_mod_node", "children":[]}
    scenes["rootWorldNode"]["children"].insert(0, extra)
    init["luaScripts"].insert(0, "/scripts/other-mod.lua")
    resource = {"id":"another-resource", "type":"TextureResource",
                "groupId":"336", "path":"/other.png"}
    deps["resources"].append(resource)
    for rel, obj in zip(FILES, [init, deps, scenes]):
        (live/rel).write_text(json.dumps(obj, indent=2))
    log = boot()
    assert log.count("Merging live ") == 3
    expected_live = copy.deepcopy(expected)
    expected_live["defaultscene.scn"]["rootWorldNode"]["children"].insert(0, extra)
    expected_live["init.json"]["luaScripts"].insert(0, "/scripts/other-mod.lua")
    expected_live["dependencies.json"]["resources"].insert(-3, resource)
    for group, entry in enumerate(expected_live["dependencies.json"]["resources"][-3:], 337):
        entry["groupId"] = str(group)
    for name, obj in expected_live.items():
        raw = (work/name).read_bytes()
        assert b"\n" not in raw and b"\r" not in raw, "Not compact JSON"
        assert json.loads(raw) == obj, name
    print("PASS modified path: all unrelated changes preserved, group IDs rebased")

    # Conflict with one of the existing button positions.
    reset()
    scenes = json.loads((live/FILES[2]).read_bytes())
    menu(scenes)["children"][0]["transform"][2] += 9
    (live/FILES[2]).write_text(json.dumps(scenes))
    assert "another mod changed a field" in boot(False)
    print("PASS overlapping scene edit refused")

    reset()
    scenes = json.loads((live/FILES[2]).read_bytes())
    menu(scenes)["children"].append(extra)
    (live/FILES[2]).write_text(json.dumps(scenes))
    assert "button list" in boot(False)
    print("PASS competing menu button refused")

    reset()
    deps = json.loads((live/FILES[1]).read_bytes())
    resource["path"] = "/sprites/controller-icon.png"
    deps["resources"].append(resource)
    (live/FILES[1]).write_text(json.dumps(deps))
    assert "resource path collision" in boot(False)
    print("PASS competing resource refused")

    reset()
    (live/FILES[3]).write_bytes(b"-- another mod's Lua")
    assert "Unsupported live menu script" in boot(False)
    print("PASS modified native Lua refused")

    reset(baseline=False)
    (live/FILES[2]).write_text("{}")
    assert "no matching stock recipe" in boot(False)
    print("PASS missing verified fallback refused")

    reset()
    (live/FILES[2]).write_text("{invalid")
    assert "invalid JSON" in boot(False)
    print("PASS invalid JSON refused")

    reset()
    (live/FILES[2]).write_text('{"rootWorldNode":{},"rootWorldNode":{}}')
    assert "duplicate object key" in boot(False)
    print("PASS ambiguous JSON refused")


    # The runtime icon follows the installed UI directory, not language or
    # asset hashes. Reuse the USA fixture under the other root names solely
    # to exercise this branch; these are not regional firmware tests.
    for region in ("snes-eur", "shvc"):
        shutil.rmtree(live)
        live = liveroot / region
        mock_boot()
        reset(baseline=False)
        boot()
        assert digest(work/"controller-icon.png") == digest(payload/"controller-icon-eur.png")
        print(f"PASS regional icon staging: {region}")
