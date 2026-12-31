#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check how a trusted Linux 6.12.120 sound/usb/midi.c takes USB MIDI packets apart.

Usage: python3 tests/usb-midi-receive.py [--arm] PATH/TO/midi.c
The functions of the driver run unchanged. Random transfers must reach each port
complete and in order, whether or not packets are handed over together. A reader
with time stamps must get every packet on its own.
"""
import argparse
import hashlib
import subprocess
import tempfile
from pathlib import Path

ENTRIES = (
    "static const uint8_t snd_usbmidi_cin_length[]", "static void snd_usbmidi_input_data(",
    "static void snd_usbmidi_packet_input(", "static void snd_usbmidi_standard_input(", "static void snd_usbmidi_cme_input(",
)


def definitions(source):
    # Keep the actual kernel bodies, with line numbers for compiler diagnostics.
    for entry in ENTRIES:
        if entry == "static void snd_usbmidi_packet_input(" and entry not in source:
            continue  # not there without patch 0230
        start = source.index(entry)
        end = source.index("\n}", start)
        end = source.index("\n", end + 1) + 1
        line = source.count("\n", 0, start) + 1
        yield f'#line {line} "midi.c"\n{source[start:end]}\n'


def snapshot(root):
    return {p: hashlib.sha256(p.read_bytes()).digest() if p.is_file() else None
            for p in root.rglob("*")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("driver", type=Path)
    parser.add_argument("--arm", action="store_true", help="use arm-linux-gnueabihf-gcc and qemu-arm")
    args = parser.parse_args()
    compiler = ["arm-linux-gnueabihf-gcc", "-static"] if args.arm else ["cc"]
    runner = ["qemu-arm"] if args.arm else []
    with tempfile.TemporaryDirectory(prefix="usb-midi-receive-") as scratch:
        root = Path(scratch)
        (root / "midi-under-test.h").write_text("".join(definitions(args.driver.read_text())))
        subprocess.run([*compiler, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare",
                        "-I", root, Path(__file__).resolve().with_suffix(".c"), "-o", "check"], cwd=root, check=True)
        before = snapshot(root)
        result = subprocess.run([*runner, "./check"], cwd=root, timeout=120)
        if snapshot(root) != before:
            raise SystemExit("USB MIDI input test modified the sandbox")
        raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
