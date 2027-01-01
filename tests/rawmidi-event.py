#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check how a trusted Linux 6.12.120 rawmidi.c hands MIDI input to the sequencer.

Usage: python3 tests/rawmidi-event.py [--arm] PATH/TO/rawmidi.c
The functions run unchanged, in real threads: one for short and one for long input,
one that receives, one that cancels. Input must never be in both threads at once or
stay behind, and a cancelled stream must be quiet. The file needs patch 0232.
"""
import argparse
import hashlib
import subprocess
import tempfile
from pathlib import Path

ENTRIES = (
    "#define SNDRV_RAWMIDI_EVENT_SHORT", "static void snd_rawmidi_queue_event(", "static void snd_rawmidi_call_event(",
    "static void snd_rawmidi_input_event_work(", "static void snd_rawmidi_input_event_long_work(",
    "static void snd_rawmidi_cancel_event(",
)


def definitions(source):
    # Keep the actual kernel bodies, with line numbers for compiler diagnostics.
    for entry in ENTRIES:
        if entry not in source:
            raise SystemExit(f"rawmidi.c has no '{entry}': patch 0232 is missing")
        start = source.index(entry)
        end = start if entry.startswith("#") else source.index("\n}", start) + 1
        end = source.index("\n", end) + 1
        line = source.count("\n", 0, start) + 1
        yield f'#line {line} "rawmidi.c"\n{source[start:end]}\n'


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
    with tempfile.TemporaryDirectory(prefix="rawmidi-event-") as scratch:
        root = Path(scratch)
        (root / "rawmidi-under-test.h").write_text("".join(definitions(args.driver.read_text())))
        subprocess.run([*compiler, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                        "-I", root, Path(__file__).resolve().with_suffix(".c"), "-o", "check"], cwd=root, check=True)
        before = snapshot(root)
        result = subprocess.run([*runner, "./check"], cwd=root, timeout=120)
        if snapshot(root) != before:
            raise SystemExit("MIDI event test modified the sandbox")
        raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
