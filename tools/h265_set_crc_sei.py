#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Rewrite the CRC values of the H.265 decoded picture hash SEIs of an 8-bit 4:2:0 stream (WI-4.596).

    h265_set_crc_sei.py --size WxH in.265 out.265

x265 3.5 (`hash=2`) writes a luma CRC that follows H.265 D.3.19 but chroma CRCs that do not match the decoded
chroma planes (the MD5 and checksum hashes it writes do). The input is decoded with FFmpeg to 8-bit 4:2:0, the
D.3.19 CRC of every plane of every picture is computed here (bitwise, as the specification writes it, not as
`core/src/decode/picture_hash.cpp` does), and each hash SEI whose hash_type is 1 gets the computed values. Pictures
are taken in decode order, which equals output order for the low-delay streams of tests/golden/h265/corrupt/.
A JSON record of the rewrite goes to stdout. Exit 0 ok, 2 bad input.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # `python -I` drops the script directory

from bitstream import escape, h265_type, join_annexb, split_annexb, unescape  # noqa: E402

DECODED_PICTURE_HASH = 132


def crc16(plane: bytes) -> int:
    """D.3.19 CRC of 8-bit samples: init 0xFFFF, MSB-first bits, polynomial 0x1021, 16 zero bits appended."""
    crc = 0xFFFF
    for byte in plane:
        for i in range(8):
            msb = (crc >> 15) & 1
            bit = (byte >> (7 - i)) & 1
            crc = (((crc << 1) + bit) & 0xFFFF) ^ (msb * 0x1021)
    for _ in range(16):
        msb = (crc >> 15) & 1
        crc = ((crc << 1) & 0xFFFF) ^ (msb * 0x1021)
    return crc


def decode_yuv(path: Path) -> bytes:
    cmd = [
        "ffmpeg",
        "-v",
        "error",
        "-i",
        str(path),
        "-f",
        "rawvideo",
        "-pix_fmt",
        "yuv420p",
        "-",
    ]
    return subprocess.run(cmd, check=True, capture_output=True).stdout


def set_crcs(rbsp: bytes, crcs: list[int]) -> bytes | None:
    """The SEI RBSP with the three CRC values replaced, or None when it has no CRC hash."""
    pos = 2
    while pos < len(rbsp) and rbsp[pos:] != b"\x80":
        ptype = psize = 0
        while rbsp[pos] == 0xFF:
            ptype, pos = ptype + 255, pos + 1
        ptype, pos = ptype + rbsp[pos], pos + 1
        while rbsp[pos] == 0xFF:
            psize, pos = psize + 255, pos + 1
        psize, pos = psize + rbsp[pos], pos + 1
        if ptype == DECODED_PICTURE_HASH:
            if rbsp[pos] != 1 or psize != 7:
                return None
            body = b"".join(c.to_bytes(2, "big") for c in crcs)
            return rbsp[: pos + 1] + body + rbsp[pos + 7 :]
        pos += psize
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--size", required=True, help="WxH of the pictures")
    ap.add_argument("input", type=Path)
    ap.add_argument("output", type=Path)
    args = ap.parse_args()
    try:
        w, h = (int(v) for v in args.size.split("x"))
        yuv = decode_yuv(args.input)
    except (ValueError, subprocess.CalledProcessError) as e:
        print(f"h265_set_crc_sei: {e}", file=sys.stderr)
        return 2
    luma, chroma = w * h, (w // 2) * (h // 2)
    frame = luma + 2 * chroma
    if len(yuv) == 0 or len(yuv) % frame != 0:
        print(
            "h265_set_crc_sei: the decoded size is not a whole number of pictures",
            file=sys.stderr,
        )
        return 2
    nals = split_annexb(args.input.read_bytes())
    picture, rewritten = -1, 0
    for n in nals:
        t = h265_type(n.data)
        if t < 32 and n.data[2] & 0x80:
            picture += 1
        elif t == 40 and picture >= 0:
            base = picture * frame
            planes = [
                yuv[base : base + luma],
                yuv[base + luma : base + luma + chroma],
                yuv[base + luma + chroma : base + frame],
            ]
            new = set_crcs(unescape(n.data), [crc16(p) for p in planes])
            if new is not None:
                n.data = escape(new)
                rewritten += 1
    if rewritten == 0:
        print("h265_set_crc_sei: no CRC hash SEI found", file=sys.stderr)
        return 2
    args.output.write_bytes(join_annexb(nals))
    print(json.dumps({"pictures": picture + 1, "rewritten": rewritten}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
