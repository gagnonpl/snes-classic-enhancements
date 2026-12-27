#!/usr/bin/env python3
"""Regenerate the firmware-independent UI copy/insert recipe from a local dump."""
import argparse
from collections import defaultdict
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src/controllers"
DEFAULT = ROOT / "hmods/controller-enhancements/etc/controller-config/ui"
FILES = {
    "init.json": "init",
    "dependencies.json": "dependencies",
    "resources/defaultscene.scn": "defaultscene",
}
STOCK_FILES = (*FILES, "resources/scripts/sys_menubaru.lua")

def md5(data):
    return hashlib.md5(data).hexdigest()

def recipe(source, target):
    # Index short, aligned slices, then copy the longest useful native span.
    # "C" refers to bytes in the console's own stock resource; "L" contains
    # changed data. No complete scene or firmware resource is packaged.
    if b"\n" in source or b"\n" in target or b"\r" in source or b"\r" in target:
        raise ValueError("Expected compact, single-line resources")
    if not source.isascii() or not target.isascii():
        raise ValueError("Expected ASCII JSON (non-ASCII characters escaped)")
    size = 24
    index = defaultdict(list)
    for i in range(0, len(source)-size+1, 8):
        index[source[i:i+size]].append(i)
    ops = []
    literal = bytearray()
    pos = 0
    while pos < len(target):
        best = None
        length = 0
        for start in index.get(target[pos:pos+size], [])[:64]:
            n = size
            limit = min(len(source)-start, len(target)-pos)
            # Compare large spans, then narrow to the exact matching length.
            while n+256 <= limit and source[start+n:start+n+256] == target[pos+n:pos+n+256]:
                n += 256
            while n < limit and source[start+n] == target[pos+n]:
                n += 1
            if n > length:
                best, length = start, n
            if length == len(target)-pos:
                break
        if best is None:
            literal.append(target[pos])
            pos += 1
            continue
        if literal:
            ops.append(b"L " + literal)
            literal.clear()
        ops.append(f"C {best+1} {length}".encode())
        pos += length
    if literal:
        ops.append(b"L " + literal)
    # Round-trip independently of the console's awk implementation.
    result = bytearray()
    for op in ops:
        if op.startswith(b"L "):
            result.extend(op[2:])
        else:
            _, offset, count = op.split()
            i, n = int(offset)-1, int(count)
            result.extend(source[i:i+n])
    if result != target:
        raise ValueError("Delta round-trip failed")
    return b"\n".join(ops) + b"\n"

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("stock", nargs="?", type=Path, default=ROOT / "clover-ui-resources.tar.gz")
    ap.add_argument("--output", type=Path, default=DEFAULT)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        stock = args.stock
        if stock.is_file():
            # Only copy the four required regular files. Never unpack paths
            # or links supplied by an archive into the repository.
            with tarfile.open(stock, "r:*") as tar:
                stock = tmp / "stock"
                for name in STOCK_FILES:
                    entry = tar.getmember(name)
                    if not entry.isfile():
                        raise ValueError(f"Expected regular archive member: {name}")
                    dst = stock / name
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    dst.write_bytes(tar.extractfile(entry).read())
        prepared = tmp / "prepared"
        subprocess.run([sys.executable, str(SRC/"prepare-controller-ui.py"), str(stock), str(prepared)], check=True)
        output = tmp / "ui"
        output.mkdir()
        checks = []
        for name, key in FILES.items():
            original = (stock/name).read_bytes()
            patched = (prepared/Path(name).name).read_bytes()
            (output/(key+".delta")).write_bytes(recipe(original, patched))
            checks.append(f"{md5(patched)}  {Path(name).name}\n")
        (output/"patched.md5").write_text("".join(checks))
        for name in ("stock.md5", "controller-icon.json"):
            shutil.copy2(prepared/name, output/name)
        args.output.mkdir(parents=True, exist_ok=True)
        # Share the scene, icon and US/EU dependency recipe between profiles.
        # Keep the original USA recipe at the root for existing builds.
        init_hash = md5((stock/"init.json").read_bytes())
        primary = init_hash == "b1835de274cae8465996916f09ed1f93"
        dest = args.output if primary else args.output / init_hash
        dest.mkdir(parents=True, exist_ok=True)
        for p in output.iterdir():
            if not primary and p.name in ("defaultscene.delta", "controller-icon.json", "dependencies.delta"):
                common = args.output / p.name
                if common.is_file() and common.read_bytes() == p.read_bytes():
                    continue
                if p.name != "dependencies.delta":
                    raise ValueError("Generate the USA 2.0.13/14 recipe first; common resource mismatch")
            shutil.copy2(p, dest/p.name)
        print(f"UI recipe written to {dest}")

if __name__ == "__main__":
    main()
