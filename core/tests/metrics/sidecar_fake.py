#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Fake sidecar metric for the WI-4.304 host tests (chapter 9 §9.7).

Speaks the protocol of §9.7.2-§9.7.3 with the standard library only. ``sidecar_fake.py [mode]``:

  mse      (default) score replies [mse_y]: the mean squared luma difference, as OVT psnr's mse_y
  silent   handshakes and configures, then never answers a score (VQ-SIDE-0002)
  garbage  answers the first score with a line that is not JSON (VQ-SIDE-0003)
  crash    writes to stderr and exits 3 on the first score (VQ-SIDE-0004)
  errors   answers every score with {"error": ...} (VQ-SIDE-0005; the third in a row is VQ-SIDE-0006)
  noconfig handshakes, then never answers configure (VQ-SIDE-0001)
  badmap   offers a map, then names an object it was not given in the reply (VQ-SIDE-0003)
  env      reports its environment and process group in the descriptor, then behaves as mse
"""

import json
import mmap
import operator
import os
import struct
import sys
import time

try:
    import _posixshmem  # CPython's shm_open; multiprocessing.shared_memory would unlink the host's objects
except ImportError:  # pragma: no cover
    _posixshmem = None

HEADER = struct.Struct("<8s13I4s")  # ovt_ShmFrameHeader, 64 bytes


def write(msg):
    sys.stdout.write(json.dumps(msg) + "\n")
    sys.stdout.flush()


def open_shm(url):
    name = url[len("shm://") :]
    if _posixshmem is not None:
        fd = _posixshmem.shm_open(name, os.O_RDONLY, 0)
    else:  # pragma: no cover
        fd = os.open("/dev/shm" + name, os.O_RDONLY)
    try:
        return mmap.mmap(fd, 0, prot=mmap.PROT_READ)
    finally:
        os.close(fd)


def luma(url):
    m = open_shm(url)
    f = HEADER.unpack_from(m, 0)
    magic, width, height, bit_depth = f[0], f[1], f[2], f[5]
    off, stride = f[7], f[10]
    if magic != b"OVTSHM01":
        raise ValueError("bad magic")
    bpp = 1 if bit_depth <= 8 else 2
    rows = []
    for y in range(height):
        row = m[off + y * stride : off + y * stride + width * bpp]
        rows.append(row if bpp == 1 else memoryview(row).cast("H"))
    m.close()
    return width * height, rows


def mse(ref, dist):
    n, r = luma(ref)
    _, d = luma(dist)
    sse = 0
    for a, b in zip(r, d):
        diff = list(map(operator.sub, a, b))
        sse += sum(map(operator.mul, diff, diff))
    return sse / n


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "mse"
    descriptor = {
        "id": "fake_mse",
        "display_name": "Fake MSE",
        "kind": "FullReference",
        "domain": "CodeValue",
        "outputs": ["mse_y"],
    }
    if mode == "env":
        descriptor["env"] = dict(os.environ)
        descriptor["pgid"] = os.getpgid(0)
        descriptor["pid"] = os.getpid()
    write({"status": "loading", "message": "fake model"})
    write(
        {
            "ovt_sidecar": 1,
            "descriptor": descriptor,
            "capabilities": {"shm": ["posix"], "domains": ["code_value"], "map": mode == "badmap"},
        }
    )
    for line in sys.stdin:
        msg = json.loads(line)
        cmd = msg.get("cmd")
        if cmd == "configure":
            if mode == "noconfig":
                time.sleep(3600)
            write({"ok": True})
        elif cmd == "score":
            if mode == "silent":
                time.sleep(3600)
            elif mode == "garbage":
                sys.stdout.write("this is not json\n")
                sys.stdout.flush()
            elif mode == "crash":
                sys.stderr.write("fake: out of cheese\n")
                sys.stderr.flush()
                sys.exit(3)
            elif mode == "badmap":
                write({"frame": msg["frame"], "values": [0.0], "map": msg["map"] + "x"})
            elif mode == "errors":
                write({"frame": msg["frame"], "error": {"code": "fake", "message": "no score"}})
            else:
                write({"frame": msg["frame"], "values": [mse(msg["ref"], msg["dist"])], "map": None})
        elif cmd == "finish":
            write({"values": None})
        elif cmd == "quit":
            return 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
