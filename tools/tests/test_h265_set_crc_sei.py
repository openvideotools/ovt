# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/h265_set_crc_sei.py (WI-4.596): the D.3.19 CRC and the SEI rewrite."""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import h265_set_crc_sei as tool  # noqa: E402


def test_crc16_is_aug_ccitt_of_the_data() -> None:
    # CRC-16/AUG-CCITT check value: the D.3.19 CRC (init 0xFFFF, 16 zero bits appended) is CRC-16/AUG-CCITT.
    assert tool.crc16(b"123456789") == 0xE5CC
    assert tool.crc16(b"") == 0x1D0F


def test_set_crcs_replaces_the_three_values_and_nothing_else() -> None:
    header = bytes([0x50, 0x01])
    sei = header + bytes([132, 7, 1]) + bytes(6) + b"\x80"
    out = tool.set_crcs(sei, [0x1234, 0x5678, 0x9ABC])
    assert out == header + bytes([132, 7, 1, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC]) + b"\x80"


def test_set_crcs_ignores_other_hash_types() -> None:
    md5 = bytes([0x50, 0x01, 132, 49, 0]) + bytes(48) + b"\x80"
    assert tool.set_crcs(md5, [1, 2, 3]) is None
