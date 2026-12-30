#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the load averages of a trusted Linux 6.12.120 pelt.c against plain division.

Usage: python3 tests/pelt-divide.py [--arm] PATH/TO/pelt.c
The functions run unchanged, for each of the 1024 dividers and all sums next to a
multiple of it, and for sums that don't fit 32 bits. The file needs patch 0198.
"""
import argparse
import hashlib
import subprocess
import tempfile
from pathlib import Path

ENTRIES = ("static __always_inline u32 pelt_mult(", "static __always_inline unsigned long pelt_div(",
           "static __always_inline void\n___update_load_avg(", "static __always_inline void\n___update_util_avg(")


def definitions(source):
    # Keep the actual kernel bodies, with line numbers for compiler diagnostics.
    for entry in ENTRIES:
        if entry not in source:
            raise SystemExit(f"pelt.c has no '{entry}': patch 0198 is missing")
        start = source.index(entry)
        end = source.index("\n}\n", start) + 3
        line = source.count("\n", 0, start) + 1
        yield f'#line {line} "pelt.c"\n{source[start:end]}\n'


def snapshot(root):
    return {p: hashlib.sha256(p.read_bytes()).digest() if p.is_file() else None
            for p in root.rglob("*")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--arm", action="store_true", help="use arm-linux-gnueabihf-gcc and qemu-arm")
    args = parser.parse_args()
    compiler = ["arm-linux-gnueabihf-gcc", "-static"] if args.arm else ["cc"]
    runner = ["qemu-arm"] if args.arm else []
    with tempfile.TemporaryDirectory(prefix="pelt-divide-") as scratch:
        root = Path(scratch)
        (root / "pelt-under-test.h").write_text("".join(definitions(args.source.read_text())))
        subprocess.run([*compiler, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", root,
                        Path(__file__).resolve().with_suffix(".c"), "-o", "check"], cwd=root, check=True)
        before = snapshot(root)
        result = subprocess.run([*runner, "./check"], cwd=root, timeout=300)
        if snapshot(root) != before:
            raise SystemExit("load average test modified the sandbox")
        raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
