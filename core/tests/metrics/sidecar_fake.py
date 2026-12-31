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
  map      offers a map and fills it with 1.5 for every block
  stubborn ignores SIGTERM and "quit" (the host must fall back to SIGKILL)
  signal   writes to stderr and kills itself with SIGKILL on the first score
  grandkid forks a grandchild that sleeps, reports its pid in the descriptor, answers a score with non-JSON
  deaf     handshakes, then never reads its input again
  env      reports its environment, process group and working directory in the descriptor, then behaves as mse
  engine   answers configure with an "engine" string (#1520), then behaves as mse
  badengine answers configure with an empty "engine" (VQ-SIDE-0003)
  nooutputs handshakes with an empty "outputs" list (the registry rejects it, #1585), then behaves as mse
"""

import _posixshmem  # CPython 3.8+ shm_open; multiprocessing.shared_memory would unlink the host's objects
import json
import mmap
import operator
import os
import signal
import struct
import sys
import time

HEADER = struct.Struct("<8s13I4s")  # ovt_ShmFrameHeader, 64 bytes


def write(msg):
    sys.stdout.write(json.dumps(msg) + "\n")
    sys.stdout.flush()


def open_shm(url, flags=os.O_RDONLY, prot=mmap.PROT_READ):
    fd = _posixshmem.shm_open(url[len("shm://") :], flags, 0)
    try:  # an explicit size: mmap(fd, 0) needs S_ISREG, which a macOS shm object is not
        return mmap.mmap(fd, os.fstat(fd).st_size, prot=prot)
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


def fill_map(url):
    m = open_shm(url, os.O_RDWR, mmap.PROT_READ | mmap.PROT_WRITE)
    n = len(m) // 4
    struct.pack_into(f"<{n}f", m, 0, *([1.5] * n))
    m.close()


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "mse"
    if mode == "stubborn":
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
    descriptor = {
        # $OVT_FAKE_ID (a manifest "env" entry) lets one process register two fakes under different ids (WI-3.316 AT4).
        "id": os.environ.get("OVT_FAKE_ID", "fake_mse"),
        "display_name": "Fake MSE",
        "kind": "FullReference",
        "domain": "CodeValue",
        "outputs": ["mse_y"],
    }
    if mode == "nooutputs":
        descriptor["outputs"] = []
    if mode == "env":
        descriptor["env"] = dict(os.environ)
        descriptor["pgid"] = os.getpgid(0)
        descriptor["pid"] = os.getpid()
        descriptor["cwd"] = os.getcwd()
    if mode == "grandkid":
        kid = os.fork()
        if kid == 0:
            time.sleep(3600)
            os._exit(0)
        descriptor["grandchild"] = kid
    write({"status": "loading", "message": "fake model"})
    write(
        {
            "ovt_sidecar": 1,
            "descriptor": descriptor,
            "capabilities": {
                "shm": ["posix"],
                "domains": ["code_value"],
                "map": mode in ("badmap", "map"),
            },
        }
    )
    if mode == "deaf":
        time.sleep(3600)
    for line in sys.stdin:
        msg = json.loads(line)
        cmd = msg.get("cmd")
        if cmd == "configure":
            if mode == "noconfig":
                time.sleep(3600)
            if mode == "engine":
                write(
                    {
                        "ok": True,
                        "engine": "fake engine 2.0 (display " + str(msg["display_model"]) + ")",
                    }
                )
            elif mode == "badengine":
                write({"ok": True, "engine": ""})
            else:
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
            elif mode == "signal":
                sys.stderr.write("fake: about to crash\n")
                sys.stderr.flush()
                os.kill(os.getpid(), signal.SIGKILL)
            elif mode == "grandkid":
                sys.stdout.write("not json either\n")
                sys.stdout.flush()
            elif mode == "map":
                fill_map(msg["map"])
                write({"frame": msg["frame"], "values": [0.0], "map": msg["map"]})
            elif mode == "badmap":
                write({"frame": msg["frame"], "values": [0.0], "map": msg["map"] + "x"})
            elif mode == "errors":
                write(
                    {
                        "frame": msg["frame"],
                        "error": {"code": "fake", "message": "no score"},
                    }
                )
            else:
                write(
                    {
                        "frame": msg["frame"],
                        "values": [mse(msg["ref"], msg["dist"])],
                        "map": None,
                    }
                )
        elif cmd == "finish":
            write({"values": [42.0] if mode == "engine" else None})  # "engine" also has a sequence score
        elif cmd == "quit":
            if mode == "stubborn":
                time.sleep(3600)
            return 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
