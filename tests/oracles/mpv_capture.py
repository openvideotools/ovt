#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""mpv / libplacebo reference frame capture (chapter 14 §14.4.15, WI-1.575).

    mpv_capture.py --mode sdr|hdr --frame N [--fps F] [--mpv PATH] [--timeout S] INPUT OUT.png

Starts mpv (gpu-next, Vulkan) paused at frame N with the §14.4.15 flag set, checks ``estimated-frame-number`` over
JSON IPC (stepping until it is N), then writes ``screenshot-to-file OUT.png video`` and prints one JSON line.

§14.4.15 (#1116): ``video`` screenshots ignore ``--target-*``. ``sdr`` renders to libplacebo's 8-bit sRGB target
(as OVT's SdrPng8); ``hdr`` adds ``--screenshot-format=png`` so mpv keeps the source PQ / BT.2020 colour space.
A single listed Vulkan device (lavapipe) is named with ``--vulkan-device``: libplacebo skips unnamed CPU devices.
An mpv or libplacebo other than the exact pins (ORACLE_VERSIONS.md, third_party/VERSIONS.md) is exit 3.

Exit status: 0 written; 1 mpv failed or never reached frame N; 2 usage error; 3 not the pinned mpv / libplacebo.
"""

from __future__ import annotations

import argparse
import contextlib
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from fractions import Fraction
from pathlib import Path
from typing import Any

REPO = Path(__file__).resolve().parents[2]

EXIT_OK = 0
EXIT_FAILED = 1
EXIT_USAGE = 2
EXIT_PLACEBO = 3

# §14.4.15 "Capture (SDR target)": everything but --start and the IPC socket, which the script adds.
COMMON_FLAGS = [
    "--no-config",
    "--vo=gpu-next",
    "--gpu-api=vulkan",
    "--hwdec=no",
    "--dither=no",
    "--scale=bilinear",
    "--cscale=bilinear",
    "--dscale=bilinear",
    "--vd-lavc-film-grain=cpu",
    # §14.4.15 (#1116): no dynamic peak detection. mpv would measure the frame and tone-map from the detected
    # peak; OVT's SdrPng8 tone-maps from the static metadata (MDCV / MaxCLL). With detection syn_h265_main10_pq_hdr f10
    # differs by p99 39 ΔE_ITP, without it by 0.0.
    "--hdr-compute-peak=no",
    "--pause",
    "--hr-seek=yes",
    "--hr-seek-framedrop=no",
    # Not part of the picture: no audio device in the oracle image, no OSD, no window decorations to scale into.
    "--audio=no",
    "--osd-level=0",
    "--keepaspect-window=no",
]
SDR_FLAGS = [
    "--target-trc=bt.1886",
    "--target-prim=bt.709",
    "--target-peak=203",
    "--tone-mapping=bt.2390",
    "--gamut-mapping-mode=perceptual",
    "--screenshot-high-bit-depth=no",  # §14.4.15 (#1116): an 8-bit capture, like SdrPng8
]
HDR_FLAGS = [
    "--target-trc=pq",
    "--target-prim=bt.2020",
    "--target-peak=1000",
    "--tone-mapping=clip",
    "--screenshot-high-bit-depth=yes",
    "--screenshot-png-compression=0",
    "--screenshot-format=png",  # §14.4.15 (#1116): a format that tags colour -> the source (PQ) target
]


class CaptureError(Exception):
    """mpv failed, timed out or never reached the frame."""


def pinned(name: str, table: Path) -> str | None:
    """The version column of ``| name | v?X.Y.Z |`` in a version table (third_party/VERSIONS.md, ORACLE_VERSIONS.md)."""
    with contextlib.suppress(OSError):
        m = re.search(rf"^\|\s*{name}\s*\|\s*v?(\d+\.\d+\.\d+)\s*\|", table.read_text(encoding="utf-8"), re.MULTILINE)
        return m.group(1) if m else None
    return None


PIN_MPV = pinned("mpv", REPO / "tests" / "oracles" / "ORACLE_VERSIONS.md")
PIN_PLACEBO = pinned("libplacebo", REPO / "third_party" / "VERSIONS.md")


def pinned_placebo_major() -> int | None:
    return int(PIN_PLACEBO.split(".")[0]) if PIN_PLACEBO else None


def mpv_versions(mpv: str) -> tuple[str, str]:
    """(``mpv v0.39.0``, ``v7.349.0``) from ``mpv --no-config --version``."""
    out = subprocess.run([mpv, "--no-config", "--version"], check=True, capture_output=True, text=True).stdout
    m_mpv = re.search(r"^(mpv \S+)", out, re.MULTILINE)
    m_pl = re.search(r"^libplacebo version:\s*(\S+)", out, re.MULTILINE)
    if m_mpv is None or m_pl is None:
        raise CaptureError(f"cannot read the mpv / libplacebo versions from:\n{out}")
    return m_mpv.group(1), m_pl.group(1)


def probe_fps(path: Path, ffprobe: str = "ffprobe") -> Fraction:
    """avg_frame_rate of the first video stream (r_frame_rate when that is 0/0)."""
    cmd = [ffprobe, "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=avg_frame_rate,r_frame_rate"]
    out = subprocess.run([*cmd, "-of", "json", str(path)], check=True, capture_output=True, text=True).stdout
    stream = json.loads(out)["streams"][0]
    for key in ("avg_frame_rate", "r_frame_rate"):
        num, _, den = str(stream.get(key, "0/0")).partition("/")
        if num.isdigit() and den.isdigit() and int(num) > 0 and int(den) > 0:
            return Fraction(int(num), int(den))
    raise CaptureError(f"{path}: no frame rate")


def start_seconds(frame: int, fps: Fraction) -> str:
    """``n / fps`` with 6 decimals, rounded half-up (§14.4.15): 10 / 30 is ``0.333333``, 2 / 3 ``0.666667``."""
    micro = (Fraction(frame) / fps * 1_000_000 + Fraction(1, 2)).__floor__()
    return f"{micro // 1_000_000}.{micro % 1_000_000:06d}"


def vulkan_devices(mpv: str) -> list[str]:
    """The device names ``mpv --vulkan-device=help`` lists (``  'llvmpipe (LLVM 20.1.2, 256 bits)' (GPU 0, ...)``)."""
    res = subprocess.run([mpv, "--no-config", "--vulkan-device=help"], check=False, capture_output=True, text=True)
    return re.findall(r"^\s+'(.+)' \(", res.stdout + res.stderr, re.MULTILINE)


def pick_device(requested: str | None, listed: list[str]) -> str | None:
    """The requested name, else the only listed device, else None (mpv's choice).

    §14.4.15 (#1116): libplacebo skips unnamed CPU devices (lavapipe); naming one changes no pixel.
    """
    if requested:
        return requested
    return listed[0] if len(listed) == 1 else None


def mpv_command(mpv: str, mode: str, start: str, sock: str, src: Path, device: str | None = None) -> list[str]:
    return [
        mpv,
        *COMMON_FLAGS,
        *(SDR_FLAGS if mode == "sdr" else HDR_FLAGS),
        *([f"--vulkan-device={device}"] if device else []),
        f"--start={start}",
        f"--input-ipc-server={sock}",
        str(src),
    ]


class Ipc:
    """mpv's JSON IPC (one request at a time; events are queued until wait_event takes them)."""

    def __init__(self, path: str, deadline: float, proc: subprocess.Popen[bytes]) -> None:
        self.deadline = deadline
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        while True:
            try:
                self.sock.connect(path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if proc.poll() is not None:
                    raise CaptureError(f"mpv exited with {proc.returncode} before opening the IPC socket") from None
                self._check_deadline("the IPC socket")
                time.sleep(0.05)
        self.buf = b""
        self.events: list[dict[str, Any]] = []
        self.next_id = 1

    def _check_deadline(self, what: str) -> None:
        if time.monotonic() > self.deadline:
            raise CaptureError(f"timed out waiting for {what}")

    def _read_message(self) -> dict[str, Any]:
        while b"\n" not in self.buf:
            self._check_deadline("mpv")
            self.sock.settimeout(max(0.05, self.deadline - time.monotonic()))
            try:
                chunk = self.sock.recv(65536)
            except TimeoutError:
                continue
            if not chunk:
                raise CaptureError("mpv closed the IPC socket")
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        msg: dict[str, Any] = json.loads(line)
        return msg

    def command(self, *args: Any) -> Any:
        rid = self.next_id
        self.next_id += 1
        self.sock.sendall(json.dumps({"command": list(args), "request_id": rid}).encode() + b"\n")
        while True:
            msg = self._read_message()
            if "event" in msg:
                self.events.append(msg)
            elif msg.get("request_id") == rid:
                if msg.get("error") != "success":
                    raise CaptureError(f"mpv command {list(args)} failed: {msg.get('error')}")
                return msg.get("data")

    def get(self, prop: str) -> Any:
        try:
            return self.command("get_property", prop)
        except CaptureError:
            return None

    def wait_event(self, name: str) -> None:
        while True:
            for i, ev in enumerate(self.events):
                if ev.get("event") == name:
                    del self.events[: i + 1]
                    return
            self.events.clear()
            msg = self._read_message()
            if "event" in msg:
                self.events.append(msg)

    def close(self) -> None:
        with contextlib.suppress(OSError):
            self.sock.close()


def wait_ready(ipc: Ipc) -> None:
    """Until the file is open and the paused seek has shown its frame."""
    while ipc.get("estimated-frame-number") is None or ipc.get("seeking") is not False:
        ipc._check_deadline("the first frame")
        time.sleep(0.05)


def seek_to(ipc: Ipc, frame: int, max_steps: int = 32) -> int:
    """Steps with frame-step / frame-back-step until estimated-frame-number == frame; returns the steps taken."""
    steps = 0
    while True:
        wait_ready(ipc)
        cur = ipc.get("estimated-frame-number")
        if cur == frame:
            return steps
        if steps >= max_steps:
            raise CaptureError(f"estimated-frame-number is {cur} after {steps} steps, never {frame}")
        ipc.events.clear()
        ipc.command("frame-step" if cur < frame else "frame-back-step")
        ipc.wait_event("playback-restart")
        steps += 1


def capture(args: argparse.Namespace) -> dict[str, Any]:
    src = Path(args.input).resolve()
    out = Path(args.out).resolve()
    if not src.is_file():
        raise CaptureError(f"{src}: no such file")
    mpv_v, pl_v = mpv_versions(args.mpv)
    # §14.4.15: tone-mapping and screenshot behaviour drift between releases (mpv 0.42 / libplacebo 7.387 differs from
    # the 0.39 / 7.349 references by p99 113 ΔE_ITP in SDR), so only the exact oracle pins write a reference.
    got = (mpv_v.split()[-1].lstrip("v"), pl_v.lstrip("v").split("-")[0])
    if not args.any_version and PIN_MPV and PIN_PLACEBO and got != (PIN_MPV, PIN_PLACEBO):  # pins need the repo
        raise SystemExit(
            f"mpv_capture.py: {mpv_v} / libplacebo {pl_v}, pins {PIN_MPV} / {PIN_PLACEBO}: nothing written"
        )
    fps = Fraction(args.fps).limit_denominator(1001000) if args.fps else probe_fps(src, args.ffprobe)
    start = start_seconds(args.frame, fps)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mpv-capture-") as tmp:
        sock = os.path.join(tmp, f"mpv-{os.getpid()}.sock")
        shot = Path(tmp) / "shot.png"  # renamed into place only when complete
        device = pick_device(args.vulkan_device, vulkan_devices(args.mpv))
        cmd = mpv_command(args.mpv, args.mode, start, sock, src, device)
        log = Path(tmp) / "mpv.log"
        with log.open("wb") as log_fh:
            proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=log_fh, stderr=subprocess.STDOUT)
            deadline = time.monotonic() + args.timeout
            ipc: Ipc | None = None
            try:
                ipc = Ipc(sock, deadline, proc)
                steps = seek_to(ipc, args.frame)
                ipc.command("screenshot-to-file", str(shot), "video")
                ipc.command("quit")
                proc.wait(timeout=max(1.0, deadline - time.monotonic()))
            except (CaptureError, subprocess.TimeoutExpired, OSError) as exc:
                proc.kill()
                proc.wait()
                tail = log.read_text(encoding="utf-8", errors="replace")[-3000:]
                raise CaptureError(f"{exc}\n--- mpv output ---\n{tail}") from exc
            finally:
                if ipc is not None:
                    ipc.close()
        if not shot.is_file() or shot.stat().st_size == 0:
            raise CaptureError(f"mpv wrote no screenshot\n{log.read_text(encoding='utf-8', errors='replace')[-3000:]}")
        shutil.move(str(shot), out)
    result = {"mpv": mpv_v, "libplacebo": pl_v, "vulkan_device": device, "frame": args.frame, "start": start}
    return {**result, "steps": steps, "out": str(out)}


def parse_args(argv: list[str] | None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    ap.add_argument("--mode", choices=("sdr", "hdr"), required=True)
    ap.add_argument("--frame", type=int, required=True, help="display index of the frame (0-based)")
    ap.add_argument("--fps", default=None, help="frame rate (default: ffprobe avg_frame_rate), e.g. 30 or 30000/1001")
    ap.add_argument("--mpv", default="mpv")
    ap.add_argument("--ffprobe", default="ffprobe")
    ap.add_argument("--vulkan-device", default=None, help="default: the only device mpv lists, if one")
    ap.add_argument("--timeout", type=float, default=120.0, help="seconds for the whole capture (default 120)")
    ap.add_argument("--any-version", action="store_true", help="skip the exact mpv / libplacebo pin check")
    ap.add_argument("input")
    ap.add_argument("out")
    args = ap.parse_args(argv)
    if args.frame < 0:
        ap.error("--frame must be >= 0")
    return args


def main(argv: list[str] | None = None) -> int:
    try:
        args = parse_args(argv)
    except SystemExit as exc:
        return EXIT_USAGE if exc.code not in (0, None) else EXIT_OK
    try:
        result = capture(args)
    except SystemExit as exc:  # not the pinned mpv / libplacebo
        print(exc, file=sys.stderr)
        return EXIT_PLACEBO
    except (CaptureError, subprocess.CalledProcessError) as exc:
        print(f"mpv_capture.py: {exc}", file=sys.stderr)
        return EXIT_FAILED
    print(json.dumps(result))
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
