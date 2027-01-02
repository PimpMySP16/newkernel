#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check f_uac2.c's bandwidth, bInterval and feature-unit channel math
against a trusted Linux 6.12.120 drivers/usb/gadget/function/f_uac2.c.

Usage: python3 tests/uac2-bandwidth.py [--arm] PATH/TO/f_uac2.c PATH/TO/u_uac2.h
"""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile


def definitions(source, names):
    for name in names:
        # matched by function/struct name, not by its exact return type or
        # storage class: a fix may change one of those without renaming it
        start = source.index(name)
        start = source.rindex("\n", 0, start) + 1
        brace = source.index("{", start)
        depth = 0
        end = brace
        while True:
            if source[end] == "{":
                depth += 1
            elif source[end] == "}":
                depth -= 1
                if depth == 0:
                    end += 1
                    break
            end += 1
        if source[end:end + 1] == ";":
            end += 1
        line = source.count("\n", 0, start) + 1
        yield f'#line {line} "f_uac2.c"\n{source[start:end]}\n'


def macro(source, name):
    # Follows the line continuation ('\\' at a line's end) that a multi-line
    # macro such as FUIN_EN() uses.
    m = re.search(rf"^#define {re.escape(name)}\b.*$", source, re.M)
    if not m:
        return None
    lines = [m.group(0)]
    end = m.end()
    while lines[-1].endswith("\\"):
        start = end + 1  # past the newline at the end of the line before
        end = source.index("\n", start)
        lines.append(source[start:end])
    return "\n".join(lines) + "\n"


def macros(source, names):
    # A name missing from source is one this driver version does not have yet
    # (UAC2_MAX_FU_CHANNELS before the fix this test checks for).
    return "".join(found for name in names if (found := macro(source, name)))


def snapshot(root):
    return {p: hashlib.sha256(p.read_bytes()).digest() if p.is_file() else None
            for p in root.rglob("*")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("driver", type=Path)
    parser.add_argument("header", type=Path)
    parser.add_argument("--arm", action="store_true", help="use arm-linux-gnueabihf-gcc and qemu-arm")
    args = parser.parse_args()
    compiler = ["arm-linux-gnueabihf-gcc", "-static"] if args.arm else ["cc"]
    runner = ["qemu-arm"] if args.arm else []
    source = args.driver.read_text()
    header = args.header.read_text()

    opts_start = header.index("struct f_uac2_opts {")
    opts_end = header.index("\n};", opts_start) + len("\n};")
    opts_struct = header[opts_start:opts_end] + "\n"

    body = "".join((
        macros(source, ("UAC2_CHANNEL_MASK", "UAC2_MAX_FU_CHANNELS", "EPIN_EN", "EPOUT_EN",
                        "FUIN_EN", "FUOUT_EN", "p_channels", "p_chconfig")),
        *definitions(source, (
            "get_max_srate(", "get_max_bw_for_bint(", "set_ep_max_packet_size_bint(",
            "build_fu_desc(", "afunc_validate_opts(",
        )),
    ))
    with tempfile.TemporaryDirectory(prefix="uac2-bandwidth-") as scratch:
        root = Path(scratch)
        (root / "uac2-opts.h").write_text(opts_struct)
        (root / "uac2-under-test.h").write_text(body)
        subprocess.run([*compiler, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-parameter", "-Wno-unused-function",
                        "-Wno-unused-but-set-variable", "-Wno-sign-compare", "-Wno-type-limits", "-I", root,
                        Path(__file__).resolve().with_suffix(".c"), "-o", "check"], cwd=root, check=True)
        before = snapshot(root)
        result = subprocess.run([*runner, "./check"], cwd=root, timeout=30)
        if snapshot(root) != before:
            raise SystemExit("UAC2 test modified the sandbox")
        raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
