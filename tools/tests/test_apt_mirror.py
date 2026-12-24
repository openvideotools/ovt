# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/ci/apt-mirror.sh rewrites the apt mirror list correctly, or leaves it byte-identical (#1467).

A stub `curl` first on PATH answers each probe with a chosen speed, so no network is used. A malformed list would make
every later apt-get of the job fail, so the rewrite must put the fastest mirror first with priority:1 and keep every
other line, with its other attributes, in order behind it.
"""

from __future__ import annotations

import os
import shutil
import stat
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "ci" / "apt-mirror.sh"

AZURE = "http://azure.archive.ubuntu.com/ubuntu/"
ARCHIVE = "http://archive.ubuntu.com/ubuntu/"
US = "http://us.archive.ubuntu.com/ubuntu/"
SECURITY = "http://security.ubuntu.com/ubuntu/"

# The layout of the GitHub-hosted ubuntu-22.04 image's /etc/apt/apt-mirrors.txt.
IMAGE_LIST = f"{AZURE}\tpriority:1\n{ARCHIVE}\tpriority:2\n{SECURITY}\tpriority:3\n"

STUB_CURL = """#!/bin/sh
# Prints the speed listed for the probed URL's mirror in $STUB_SPEEDS ("<mirror> <bytes/s>" lines), else 0.
for url; do :; done
while read -r mirror speed; do
  case "$url" in "$mirror"*) printf '%s' "$speed"; exit 0 ;; esac
done < "$STUB_SPEEDS"
printf '0'
"""


@pytest.fixture
def run(tmp_path: Path):
    bash = shutil.which("bash")
    assert bash, "bash is needed for tools/ci/apt-mirror.sh"
    bindir = tmp_path / "bin"
    bindir.mkdir()
    curl = bindir / "curl"
    curl.write_text(STUB_CURL)
    curl.chmod(curl.stat().st_mode | stat.S_IXUSR)
    mirrors = tmp_path / "apt-mirrors.txt"
    speeds = tmp_path / "speeds.txt"

    def _run(listing: str, speed_by_mirror: dict[str, int]) -> tuple[str, str]:
        mirrors.write_text(listing)
        speeds.write_text("".join(f"{m} {s}\n" for m, s in speed_by_mirror.items()))
        env = dict(os.environ)
        env.update(
            PATH=f"{bindir}{os.pathsep}{env.get('PATH', '')}",
            STUB_SPEEDS=str(speeds),
            OVT_APT_MIRRORS_FILE=str(mirrors),
            OVT_APT_SUDO="",
            OVT_APT_MIN_SPEED="1000000",
        )
        proc = subprocess.run([bash, str(SCRIPT)], env=env, capture_output=True, text=True, check=False)
        assert proc.returncode == 0, proc.stdout + proc.stderr  # the script never fails the job
        return mirrors.read_text(), proc.stdout

    return _run


def test_slow_first_mirror_is_replaced_by_the_fastest_and_every_line_is_kept(run) -> None:
    text, out = run(IMAGE_LIST, {AZURE: 25_000, ARCHIVE: 3_000_000, US: 9_000_000})
    assert text.splitlines() == [
        f"{US}\tpriority:1",
        f"{AZURE}\tpriority:2",
        f"{ARCHIVE}\tpriority:3",
        f"{SECURITY}\tpriority:4",
    ]
    assert "::warning::apt-mirror:" in out


def test_other_attributes_and_lines_without_a_priority_are_kept(run) -> None:
    listing = f"{AZURE}\tpriority:1\tarch:amd64\n{ARCHIVE}\tarch:amd64\n{SECURITY}\tpriority:3\n"
    text, _ = run(listing, {AZURE: 10, ARCHIVE: 5_000_000})
    assert text.splitlines() == [
        f"{ARCHIVE}\tarch:amd64\tpriority:1",
        f"{AZURE}\tpriority:2\tarch:amd64",
        f"{SECURITY}\tpriority:3",
    ]


def test_fast_first_mirror_leaves_the_file_byte_identical(run) -> None:
    text, _ = run(IMAGE_LIST, {AZURE: 2_000_000, ARCHIVE: 9_000_000, US: 9_000_000})
    assert text == IMAGE_LIST


def test_every_mirror_failing_leaves_the_file_byte_identical(run) -> None:
    text, out = run(IMAGE_LIST, {})
    assert text == IMAGE_LIST
    assert "leaving" in out


def test_no_faster_mirror_leaves_the_file_byte_identical(run) -> None:
    text, _ = run(IMAGE_LIST, {AZURE: 500_000, ARCHIVE: 400_000, US: 100})
    assert text == IMAGE_LIST


def test_security_mirror_is_never_moved_first(run) -> None:
    text, _ = run(IMAGE_LIST, {AZURE: 10, SECURITY: 50_000_000, ARCHIVE: 2_000_000})
    assert text.splitlines()[0] == f"{ARCHIVE}\tpriority:1"
