#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Normalises `mkvinfo -v -v -z` output into the block / frame records of a Matroska file (WI-4.203, chapter 14 §14.4).

Output, one record per line, in file order:
  B <track> <payload_pos> <timestamp_ns> <frames>   one SimpleBlock or BlockGroup's Block; `payload_pos` is the offset of
                                                    its payload (the track number vint), the `pkt->pos` of libavformat
  F <offset> <size>                                 one frame of the preceding B record (lacing expanded)
`payload_pos` = the element's `at` + (`size` - `data size`), the length of its id and size fields.
Usage: mkvinfo.py <file.mkv>        (prints the records of mkvinfo's output for that file)
       mkvinfo.py -                  (reads mkvinfo's text from stdin)
"""

import re
import subprocess
import sys

BLOCK = re.compile(
    r"^[|+ ]*\+ (?:Simple block: (?:key, |discardable, |invisible, )*|Block: )track number (\d+), (\d+) frame\(s\), "
    r"timestamp (\d+):(\d+):(\d+)\.(\d+) at (\d+) size (\d+) data size (\d+)"
)
FRAME = re.compile(r"^[|+ ]*\+ Frame at (\d+) size (\d+)")


def normalise(text):
    """The B / F lines of `text` (mkvinfo's `-v -v -z` output)."""
    out = []
    for line in text.splitlines():
        b = BLOCK.match(line)
        if b:
            track, frames, h, m, s, ns, at, size, data = (int(x) for x in b.groups())
            stamp = ((h * 60 + m) * 60 + s) * 1_000_000_000 + ns
            out.append(f"B {track} {at + size - data} {stamp} {frames}")
            continue
        f = FRAME.match(line)
        if f:
            out.append(f"F {f[1]} {f[2]}")
    return out


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    if sys.argv[1] == "-":
        text = sys.stdin.read()
    else:
        text = subprocess.run(
            ["mkvinfo", "-v", "-v", "-z", sys.argv[1]], capture_output=True, text=True, check=False
        ).stdout  # exit 1 = warnings
    print("\n".join(normalise(text)))


if __name__ == "__main__":
    main()
