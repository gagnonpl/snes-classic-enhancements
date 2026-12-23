#!/usr/bin/env python3
"""Host-side tests; no Nintendo firmware or ARM runtime required."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def md5(path):
    return hashlib.md5(path.read_bytes()).hexdigest()


def write_exec(path, content):
    path.write_text(content)
    path.chmod(0o755)


def test_helpers(temp):
    cc = os.environ.get("HOST_CC", "cc")
    helper = temp / "unblock-signals"
    so = temp / "kachi-playtime.so"
    run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror",
         str(ROOT / "src/nes-integration/unblock-signals.c"), "-o", str(helper)])
    run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
         str(ROOT / "src/nes-integration/kachi-playtime.c"), "-o", str(so)])
    import signal
    def block_signals():
        signal.pthread_sigmask(signal.SIG_BLOCK,
                               {signal.SIGINT, signal.SIGQUIT, signal.SIGTERM})
    run([str(helper), "/usr/bin/python3", "-c",
         "import signal; assert not ({signal.SIGINT, signal.SIGQUIT, signal.SIGTERM} & signal.pthread_sigmask(signal.SIG_BLOCK, []))"],
        preexec_fn=block_signals)
    # A non-emulator process must not create a state.time file.
    outfile = temp / "test-time"
    env = dict(os.environ, LD_PRELOAD=str(so), KACHI_SAVE_TIME=str(outfile))
    run(["/bin/true"], env=env)
    assert not outfile.exists()
    # A dummy executable named kachikachi should load and accumulate playtime.
    dummy = temp / "kachikachi"
    (temp / "dummy.c").write_text("#include <unistd.h>\nint main(void) { sleep(1); return 0; }\n")
    run([cc, str(temp / "dummy.c"), "-o", str(dummy)])
    oldtime = temp / "old-time"
    oldtime.write_text("123")
    env["KACHI_LOAD_TIME"] = str(oldtime)
    run([str(dummy)], env=env)
    assert int(outfile.read_text()) >= 124
    return so


def test_wrapper(temp, so):
    mockbin = temp / "mockbin"
    mockbin.mkdir()
    capture = temp / "capture.json"
    log = temp / "launch.log"
    mock = mockbin / "unblock-signals"
    write_exec(mock, """#!/usr/bin/python3
import json, os, sys
with open(os.environ['CAPTURE'], 'w') as f:
    json.dump({'args': sys.argv[1:], 'loadtime': os.environ.get('KACHI_LOAD_TIME'),
               'savetime': os.environ.get('KACHI_SAVE_TIME')}, f)
""")
    write_exec(mockbin / "timeout",
               '#!/bin/sh\n[ "$1" = "-t" ] && shift\nexec /usr/bin/timeout "$@"\n')
    write_exec(mockbin / "sleep", "#!/bin/sh\nexit 0\n")
    wrapper = temp / "wrapper"
    wrapper.write_text((ROOT / "hmods/nes-integration/bin/clover-kachikachi").read_text()
                       .replace("/tmp/kachikachi-launch.log", str(log))
                       .replace("/bin/unblock-signals", str(mock))
                       .replace("/usr/lib/kachi-playtime.so", str(so)))
    env = dict(os.environ, PATH=str(mockbin)+":"+os.environ["PATH"], CAPTURE=str(capture))
    input_dir = temp / "input with spaces"
    input_dir.mkdir()
    (input_dir / "0.break").write_bytes(b"fake")
    outdir = temp / "output" / "rollback"
    timefile = outdir.parent / "state.time"
    loadtime = input_dir / "state.time"
    loadtime.write_text("123")
    basic = ["rom with spaces.nes", "--volume", "75", "--save-data-backing-file",
             "sram", "--save-screenshot-on-quit", "thumb.png"]
    for mode, graphic in [("pixel-perfect", "ppu"),
                          ("crt-filter", "crt720"), ("keep-aspect-ratio", "gpu720")]:
        readfd, writefd = os.pipe()
        try:
            os.write(writefd, b"12345678")
            args = basic + [
                "--title-code", "CLV-TEST", "--video-mode", mode,
                "--decorative-frame-path", "frame", "--wait-transition-fd", str(readfd),
                "--start-transition-fd", "2", "--finish-transition-fd", "3",
                "--rollback-mode", "record", "--load-time-path", str(loadtime),
                "--save-time-path", str(timefile), "--rollback-input-dir", str(input_dir),
                "--rollback-output-dir", str(outdir),
            ]
            run(["/bin/sh", str(wrapper)] + args, env=env, pass_fds=(readfd,))
            result = json.loads(capture.read_text())
            assert result["args"] == ["/bin/clover-kachikachi.orig"] + basic + [
                "--load-state-file", str(input_dir/"0.break"),
                "--save-on-quit", str(outdir/"0.break"),
                "--graphic-filter", graphic, "--dim-screen-after", "300",
            ]
            assert result["loadtime"] == str(loadtime)
            assert result["savetime"] == str(timefile)
            assert "Transition ready" in log.read_text()
        finally:
            os.close(readfd)
            os.close(writefd)
    native = basic + ["--graphic-filter", "ppu", "--dim-screen-after", "300"]
    run(["/bin/sh", str(wrapper)] + native, env=env)
    assert json.loads(capture.read_text())["args"] == ["/bin/clover-kachikachi.orig"] + native
    assert subprocess.run(["/bin/sh", str(wrapper), "--video-mode"], env=env).returncode == 2


def test_builder(temp):
    # Exercise the real packager against synthetic fixtures. Mock the external
    # extractor, not the MD5 or tar logic. ARM inspection is developer-only.
    repo = temp / "repo"
    shutil.copytree(ROOT, repo)
    mockbin = temp / "pack-mockbin"
    mockbin.mkdir()
    fixture = temp / "fixture"
    files = [
        "usr/bin/kachikachi", "usr/bin/clover-kachikachi",
        "usr/share/kachikachi/fds_bios.bin", "usr/share/kachikachi/tv_overlay_hi.png",
        "usr/share/kachikachi/tv_overlay_lo.png",
    ]
    for f in files:
        path = fixture / f
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("synthetic fixture " + f)
    image = temp / "renamed firmware.hsqs"
    image.write_text("synthetic firmware")
    (repo / "tools/nes-integration/supported-firmwares.md5").write_text(md5(image) + "  test.hsqs\n")
    manifest = "".join(md5(fixture / f) + "  " + f + "\n" for f in sorted(files))
    (repo / "tools/nes-integration/supported-payloads.md5").write_text(
        hashlib.md5(manifest.encode()).hexdigest() + "  test.hsqs\n")
    for f in ["hmods/nes-integration/bin/unblock-signals", "hmods/nes-integration/usr/lib/kachi-playtime.so"]:
        path = repo / f
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("synthetic helper")
    write_exec(mockbin / "unsquashfs",
               '#!/bin/sh\nset -e\ntest "$1" = -no-progress\ntest "$2" = -d\ncp -a "$FIXTURE" "$3"\n')
    env = dict(os.environ, FIXTURE=str(fixture), PATH=str(mockbin)+":"+os.environ["PATH"])
    out = temp / "test.hmod"
    cmd = ["bash", str(repo / "tools/nes-integration/build-hmod.sh"), str(image), str(out)]
    run(cmd, env=env)
    expected = {"readme.md", "bin/clover-kachikachi", "bin/clover-kachikachi.orig",
                "bin/kachikachi", "bin/unblock-signals", "usr/lib/kachi-playtime.so",
                *[f for f in files if f.startswith("usr/share/")]}
    with tarfile.open(out) as tar:
        archived = {m.name.removeprefix("./"): m for m in tar.getmembers() if m.isfile()}
        assert set(archived) == expected
        assert archived["bin/kachikachi"].mode == 0o755
        assert archived["usr/lib/kachi-playtime.so"].mode == 0o644
        assert all(m.uid == 0 and m.gid == 0 for m in archived.values())
    original = out.read_bytes()
    # Packaging must not invoke readelf or a compiler, even if they are present.
    marker = temp / "unexpected-tool-invocation"
    write_exec(mockbin / "readelf", '#!/bin/sh\ntouch "$MARKER"\nexit 1\n')
    write_exec(mockbin / "arm-linux-gnueabihf-gcc", '#!/bin/sh\ntouch "$MARKER"\nexit 1\n')
    env["MARKER"] = str(marker)
    run(cmd, env=env)
    assert not marker.exists()
    original = out.read_bytes()
    helper = repo / "hmods/nes-integration/bin/unblock-signals"
    helper.unlink()
    assert subprocess.run(cmd, env=env).returncode != 0
    assert original == out.read_bytes()
    assert not marker.exists()
    helper.write_text("synthetic helper")
    (fixture / files[-1]).write_text("bad")
    assert subprocess.run(cmd, env=env).returncode != 0
    image.write_text("unknown image")
    assert subprocess.run(cmd, env=env).returncode != 0
    assert original == out.read_bytes()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as d:
        temp = Path(d)
        so = test_helpers(temp)
        test_wrapper(temp, so)
        test_builder(temp)
    print("All host-side tests passed.")
