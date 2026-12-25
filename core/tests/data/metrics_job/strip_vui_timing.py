#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Removes the VUI timing_info (timing_info_present_flag, num_units_in_tick, time_scale, fixed_frame_rate_flag) from
# every SPS of an Annex B H.264 stream, leaving the slices untouched (#1537). Usage: strip_vui_timing.py IN OUT.
# Bit 108 of the SPS NAL unit is timing_info_present_flag for the x264 streams of make_metrics_job_fixtures.sh, as
# `ffmpeg -bsf:v trace_headers` shows; the script checks the values it removes and fails on any other layout.
import re
import sys

TIMING_FLAG_BIT = 108  # offset in the NAL unit, header byte included


def unescape(b):
    out, zeros = bytearray(), 0
    for x in b:
        if zeros >= 2 and x == 3:
            zeros = 0
            continue
        out.append(x)
        zeros = zeros + 1 if x == 0 else 0
    return out


def escape(b):
    out, zeros = bytearray(), 0
    for x in b:
        if zeros >= 2 and x <= 3:
            out.append(3)
            zeros = 0
        out.append(x)
        zeros = zeros + 1 if x == 0 else 0
    return out


def strip_sps(nal):
    bits = "".join(f"{x:08b}" for x in unescape(nal))
    t = TIMING_FLAG_BIT
    if bits[t] != "1" or int(bits[t + 1 : t + 33], 2) == 0 or int(bits[t + 33 : t + 65], 2) == 0:
        sys.exit(f"unexpected SPS layout: no timing_info at bit {t}")
    out = (bits[:t] + "0" + bits[t + 66 :]).rstrip("0")  # drop 32 + 32 + 1 bits, then the rbsp trailing bits
    if not out.endswith("1"):
        sys.exit("SPS without rbsp_stop_one_bit")
    out += "0" * (-len(out) % 8)
    return bytes(escape(bytes(int(out[i : i + 8], 2) for i in range(0, len(out), 8))))


def main(src, dst):
    with open(src, "rb") as f:
        data = f.read()
    starts = [
        (m.start() - 1 if m.start() > 0 and data[m.start() - 1] == 0 else m.start(), m.start() + 3)
        for m in re.finditer(b"\\x00\\x00\\x01", data)
    ]
    out, n = bytearray(), 0
    for k, (s, p) in enumerate(starts):
        e = starts[k + 1][0] if k + 1 < len(starts) else len(data)
        nal = data[p:e]
        if nal and (nal[0] & 0x1F) == 7:
            nal = strip_sps(nal)
            n += 1
        out += data[s:p] + nal
    if n == 0:
        sys.exit("no SPS found")
    with open(dst, "wb") as f:
        f.write(out)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
