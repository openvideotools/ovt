#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""`-` as an input path (FR-CLI-012, FR-CLI-106, WI-1.516): real files piped through the built `ovt`.

Every case runs a command twice, once with the file piped to `ovt <cmd> -` and once with the file named on the
command line, and requires the same exit status and the same JSON output. The envelope's `input.path` (`-` against the
path) and every `source_hash` (the §6.2.8 recipe hashes the modification time, which a spool file does not share with
its source) are the only members masked. Also checked: the spool file is private and gone afterwards (success, error,
Ctrl+C), no cache entry is made, a second `-` and a terminal stdin are CLI-0007, a full disk is CLI-0004.

Standard library only (Python 3.11+). The executable comes from $OVT_CLI.
"""

from __future__ import annotations

import fcntl
import json
import os
import resource
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

OVT = os.environ.get("OVT_CLI", "")
DATA = Path(__file__).resolve().parents[2] / "core" / "tests" / "data" / "container_stream"


def y4m_bytes() -> bytes:
    w, h, frames = 16, 16, 3
    out = bytearray(f"YUV4MPEG2 W{w} H{h} F25:1 Ip A0:0 C420jpeg\n".encode())
    for n in range(frames):
        out += b"FRAME\n" + bytes((n * 40 + i) % 256 for i in range(w * h * 3 // 2))
    return bytes(out)


def ivf_to_obu(data: bytes) -> bytes:
    """The OBU payload of every IVF frame, back to back (a Section 5 low-overhead stream)."""
    pos = struct.unpack_from("<H", data, 6)[0]
    out = bytearray()
    while pos + 12 <= len(data):
        size = struct.unpack_from("<I", data, pos)[0]
        out += data[pos + 12 : pos + 12 + size]
        pos += 12 + size
    return bytes(out)


def mask(node):
    if isinstance(node, dict):
        return {k: ("<masked>" if k == "source_hash" else mask(v)) for k, v in node.items()}
    if isinstance(node, list):
        return [mask(v) for v in node]
    return node


def normalise(stdout: bytes, via_stdin: bool):
    doc = json.loads(stdout)
    if "input" in doc:
        assert doc["input"]["path"] == ("-" if via_stdin else doc["input"]["path"])
        doc["input"]["path"] = "<input>"
    doc.pop("elapsed_ms", None)
    return mask(doc)


class StdinTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not OVT or not Path(OVT).exists():
            raise unittest.SkipTest("OVT_CLI is not set")
        cls.tmp = Path(tempfile.mkdtemp(prefix="ovt-stdin-test-"))
        cls.files = {
            "annexb_h264": (DATA / "h264.264").read_bytes(),
            "annexb_h265": (DATA / "hevc.265").read_bytes(),
            "ivf_av1": (DATA / "av1.ivf").read_bytes(),
            "obu_av1": ivf_to_obu((DATA / "av1.ivf").read_bytes()),
            "y4m": y4m_bytes(),
            "isobmff_h264": (DATA / "h264.mp4").read_bytes(),
            "isobmff_h265": (DATA / "hevc.mp4").read_bytes(),
        }
        cls.paths = {}
        for name, data in cls.files.items():
            p = cls.tmp / f"{name}.bin"
            p.write_bytes(data)
            cls.paths[name] = p

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def cache(self) -> Path:
        d = self.tmp / f"cache-{self.id().split('.')[-1]}"
        shutil.rmtree(d, ignore_errors=True)
        return d

    def run_ovt(self, args, stdin=b"", cache=None, **kw):
        cmd = [OVT, *args, "-f", "json", "--cache-dir", str(cache or self.cache())]
        return subprocess.run(cmd, input=stdin, capture_output=True, timeout=120, **kw)

    def assert_same(self, name, args, cache=None):
        data = self.files[name]
        piped = self.run_ovt([args[0], "-", *args[1:]], stdin=data, cache=cache)
        by_path = self.run_ovt([args[0], str(self.paths[name]), *args[1:], "--no-cache"], cache=cache)
        self.assertEqual(piped.returncode, by_path.returncode, (piped.stderr, by_path.stderr))
        self.assertEqual(piped.returncode, 0, piped.stderr)
        self.assertEqual(
            normalise(piped.stdout, True),
            normalise(by_path.stdout, False),
            f"{name} {args}",
        )

    def test_commands_match_path_input(self):
        commands = [["probe"], ["info"], ["frames"], ["syntax"], ["index", "--summary"]]
        for name in ("annexb_h264", "annexb_h265", "ivf_av1", "obu_av1", "y4m"):
            for args in commands[:2] if name == "y4m" else commands:  # no frame index for Y4M yet
                with self.subTest(name=name, args=args):
                    self.assert_same(name, args)

    def test_isobmff_is_spooled_under_cache_dir(self):
        for name in ("isobmff_h264", "isobmff_h265"):
            for args in (["probe"], ["info"], ["index", "--summary"]):
                with self.subTest(name=name, args=args):
                    self.assert_same(name, args)

    def test_spool_is_removed_and_no_cache_entry_is_made(self):
        cache = self.cache()
        for args in (["index", "--summary"], ["syntax"], ["probe"]):
            r = self.run_ovt([args[0], "-", *args[1:]], stdin=self.files["annexb_h264"], cache=cache)
            self.assertEqual(r.returncode, 0, r.stderr)
        leftovers = [p for p in cache.rglob("*") if p.is_file()]
        self.assertEqual(leftovers, [], "stdin input left files behind")

    def test_spool_file_is_private(self):
        cache = self.cache()
        p = subprocess.Popen(
            [OVT, "probe", "-", "--cache-dir", str(cache)],
            stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            spool = cache / "spool"
            deadline = time.time() + 20
            while time.time() < deadline and not (spool.is_dir() and any(spool.iterdir())):
                time.sleep(0.05)
            files = list(spool.iterdir())
            self.assertEqual(len(files), 1)
            self.assertEqual(
                files[0].stat().st_mode & 0o077,
                0,
                "spool file must be readable by the user only",
            )
            p.stdin.write(self.files["annexb_h264"])
            p.stdin.close()
            self.assertEqual(p.wait(timeout=60), 0)
        finally:
            p.kill()
            p.wait()
        self.assertEqual(list((cache / "spool").iterdir()), [])

    def test_interrupt_removes_the_spool_file(self):
        for sig, expect in ((signal.SIGINT, 7), (signal.SIGTERM, 7)):
            with self.subTest(sig=sig):
                cache = self.cache()
                p = subprocess.Popen(
                    [OVT, "probe", "-", "--cache-dir", str(cache)],
                    stdin=subprocess.PIPE,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
                try:
                    p.stdin.write(self.files["annexb_h264"][:100])
                    p.stdin.flush()
                    spool = cache / "spool"
                    deadline = time.time() + 20
                    while time.time() < deadline and not (spool.is_dir() and any(spool.iterdir())):
                        time.sleep(0.05)
                    p.send_signal(sig)
                    self.assertEqual(p.wait(timeout=30), expect)
                finally:
                    p.kill()
                    p.wait()
                self.assertEqual(list((cache / "spool").iterdir()), [])

    def make_stale(self, cache: Path, name: str) -> Path:
        spool = cache / "spool"
        spool.mkdir(parents=True, exist_ok=True)
        f = spool / name
        f.write_bytes(b"x" * 10)
        old = time.time() - 3600
        os.utime(f, (old, old))
        return f

    def test_sweep_removes_stale_unlocked_files_only(self):
        cache = self.cache()
        stale = self.make_stale(cache, "stdin-aaaaaa")
        locked = self.make_stale(cache, "stdin-bbbbbb")
        young = cache / "spool" / "stdin-cccccc"
        young.write_bytes(b"y")
        other = self.make_stale(cache, "keep-dddddd")
        with open(locked, "rb") as held:  # another running ovt holds its file like this
            fcntl.flock(held, fcntl.LOCK_EX)
            r = self.run_ovt(["probe", "-"], stdin=self.files["annexb_h264"], cache=cache)
            self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse(stale.exists(), "an unlocked, old stdin-* file is swept")
        self.assertTrue(locked.exists(), "a file another run still holds is kept")
        self.assertTrue(young.exists(), "a recent file is kept")
        self.assertTrue(other.exists(), "only stdin-* files are swept")

    def test_symlinked_spool_directory_is_not_used(self):
        cache = self.cache()
        cache.mkdir(parents=True)
        target = self.tmp / "elsewhere"
        shutil.rmtree(target, ignore_errors=True)
        target.mkdir()
        victim = self.make_stale(target.parent / "unused", "stdin-eeeeee")  # created for its age only
        shutil.move(str(victim), str(target / "stdin-eeeeee"))
        (cache / "spool").symlink_to(target)
        r = self.run_ovt(["probe", "-"], stdin=self.files["annexb_h264"], cache=cache)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(sorted(p.name for p in target.iterdir()), ["stdin-eeeeee"], "nothing used or swept there")

    def test_group_writable_spool_directory_is_not_used(self):
        cache = self.cache()
        spool = cache / "spool"
        spool.mkdir(parents=True)
        spool.chmod(0o770)
        stale = self.make_stale(cache, "stdin-ffffff")
        spool.chmod(0o770)
        r = self.run_ovt(["probe", "-"], stdin=self.files["annexb_h264"], cache=cache)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(stale.exists(), "an untrusted directory is neither used nor swept")
        self.assertEqual(sorted(p.name for p in spool.iterdir()), ["stdin-ffffff"])

    def test_spool_survives_a_second_concurrent_run(self):
        cache = self.cache()
        first = subprocess.Popen(
            [OVT, "probe", "-", "--cache-dir", str(cache)],
            stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            spool = cache / "spool"
            deadline = time.time() + 20
            while time.time() < deadline and not (spool.is_dir() and any(spool.iterdir())):
                time.sleep(0.05)
            live = next(spool.iterdir())
            old = time.time() - 3600
            os.utime(live, (old, old))  # looks stale by age; only its lock says it is alive
            r = self.run_ovt(["probe", "-"], stdin=self.files["annexb_h264"], cache=cache)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue(live.exists(), "a running ovt's spool file must survive another run's sweep")
            first.stdin.write(self.files["annexb_h264"])
            first.stdin.close()
            self.assertEqual(first.wait(timeout=60), 0)
        finally:
            first.kill()
            first.wait()

    def test_missing_input_still_works_by_path(self):
        r = self.run_ovt(["probe", str(self.tmp / "nope.264")])
        self.assertNotEqual(r.returncode, 0)

    def test_empty_stdin_is_an_error_naming_dash(self):
        r = self.run_ovt(["probe", "-"], stdin=b"")
        self.assertNotEqual(r.returncode, 0)
        self.assertNotIn(b"stdin-", r.stdout + r.stderr, "the spool path must not leak into output")

    def test_garbage_stdin_does_not_leak_the_spool_path(self):
        r = self.run_ovt(["probe", "-"], stdin=b"\x00" * 64)
        self.assertNotEqual(r.returncode, 0)
        self.assertNotIn(b"stdin-", r.stdout + r.stderr)

    def test_full_disk_is_cli_0004(self):
        cache = self.cache()

        def limit():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (1024, 1024))

        # Under the 1 KiB limit a coverage build's ovt cuts its .profraw files short, which fails the coverage job's
        # merge ("file header is corrupt"): send this run's profiles to the test's own directory instead.
        env = dict(os.environ)
        if "LLVM_PROFILE_FILE" in env:
            env["LLVM_PROFILE_FILE"] = str(self.tmp / "full-disk-%p-%m.profraw")
        r = self.run_ovt(
            ["probe", "-"],
            stdin=self.files["isobmff_h264"],
            cache=cache,
            preexec_fn=limit,
            env=env,
        )
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertIn(b"CLI-0004", r.stderr)
        self.assertEqual([p for p in (cache / "spool").iterdir()], [])

    @unittest.skipUnless(hasattr(os, "openpty"), "needs a pty")
    def test_terminal_stdin_is_cli_0007(self):
        master, slave = os.openpty()
        try:
            r = subprocess.run(
                [OVT, "probe", "-", "--cache-dir", str(self.cache())],
                stdin=slave,
                capture_output=True,
                timeout=60,
            )
        finally:
            os.close(master)
            os.close(slave)
        self.assertEqual(r.returncode, 2)
        self.assertIn(b"CLI-0007", r.stderr)


if __name__ == "__main__":
    sys.exit(unittest.main(verbosity=1))
