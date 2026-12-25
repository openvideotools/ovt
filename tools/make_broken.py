#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Write deliberately broken ISOBMFF files (§14.3.3 recipes 34-37, 72; chapter 8 §8.9.3; WI-0.553).

    make_broken.py MODE -o out.mp4

Every file starts from a pure-Python base MP4 of about 20 KiB: one 320x240 video track of 30 samples of
filler data (the sample bytes are not a decodable picture; these files test the container reader only), with
a real H.264 (or H.265) parameter set in its sample entry. Modes, one per file:

* ``--stco-beyond-eof``: the last ``stco`` offset points past the end of the file (``CNT-2007``);
* ``--stsc-descending``: ``stsc`` ``first_chunk`` values that decrease (``CNT-2003``);
* ``--ctts-v0-negative``: a version-0 ``ctts`` whose offsets have the sign bit set (``CNT-2002``);
* ``--box-size 7 --in moov``: a 7-byte box header inside ``moov`` before ``trak`` (``CNT-0106``);
* ``--hvc1-strip-ps``: an ``hvc1`` sample entry whose ``hvcC`` has no VPS/SPS/PPS arrays (``CNT-7005``);
* ``--cmfc-two-tracks``: a fragmented file branded ``cmfc`` with two video tracks (``CNT-7010``);
* ``--msix-no-sidx``: a fragmented file branded ``msix`` without a ``sidx`` (``CNT-7031``);
* ``--avc1-inband-ps``: an ``avc1`` track whose samples carry an SPS and a PPS NAL unit (``CNT-7004``, Deep);
* ``--av01-td-in-sample``: an ``av01`` track whose samples start with an ``OBU_TEMPORAL_DELIMITER`` (``CNT-7008``, Deep);
* ``--av01-unsized-obu``: an ``av01`` track whose samples start with a sequence header OBU without ``obu_size``, so it
  swallows the OBUs behind it (``CNT-7009``, Deep).

WI-1.201 adds the box-header modes the walk of §8.2.3 is tested with (each file is the base file with one change):

* ``--box-size N --in moov`` with N in 0, 1, 7, 0xFFFFFFFF: a ``free`` box header with that size word inside
  ``moov`` before ``trak`` (``CNT-0104``, ``CNT-0102``, ``CNT-0106``, ``CNT-0108``); ``--in top`` puts it before ``moov``;
* ``--truncate N``: the base file cut after N bytes (``CNT-0108`` / ``CNT-0101``);
* ``--moov-oversize N``: the ``moov`` size field set so that it exceeds the end of the file by N bytes (``CNT-0108``);
* ``--moov-after-mdat``: ``ftyp``, ``mdat``, ``moov`` (``CNT-0003``);
* ``--overlap``: a ``trak`` whose size field runs past the end of its ``moov`` (``CNT-0108``);
* ``--nest N``: N nested ``udta`` boxes inside ``moov`` (``CNT-0105`` for N above 32);
* ``--uuid-size7``: a ``uuid`` box with size word 7 inside ``moov`` (``CNT-0106``, no recovery to 8);
* ``--uuid-short``: a ``uuid`` box of 20 bytes inside ``moov`` (``CNT-0107``);
* ``--nonprintable``: a box with type ``00 00 00 01`` inside ``moov`` (``CNT-0109``);
* ``--trailing N``: N stray bytes after the last top-level box (``CNT-0101``).

WI-1.224a adds the box-rule modes of the validation driver (chapter 8 §8.5; each file is the base file, or the
fragmented file for ``--traf-no-tfhd``, with one change):

* ``--missing-stsd``: the ``stbl`` has no ``stsd`` (``CNT-1011``);
* ``--traf-no-tfhd``: a ``traf`` without ``tfhd`` in a fragmented file (``CNT-1011``);
* ``--dup-stts``: a second ``stts`` in ``stbl`` (``CNT-1012``);
* ``--elst-in-moov``: an ``elst`` directly in ``moov`` instead of in ``edts`` (``CNT-1013``);
* ``--stts-count-overflow``: ``stts.entry_count`` 1000000 with one entry in the box (``CNT-1014``);
* ``--tkhd-padded``: four bytes after the last field of ``tkhd`` (``CNT-1015``).

WI-1.224b adds the sample-table and sample-layout modes (each file is the base file with one change):

* ``--samples-overlap``: the second chunk starts inside the first, so two samples share bytes (``CNT-2016``);
* ``--sample-outside-mdat``: the first chunk starts in the ``ftyp``/``moov`` bytes before the ``mdat`` payload
  (``CNT-2017``, with ``CNT-2016`` where it reaches the second chunk);
* ``--stsz-count-short``: ``stsz.sample_count`` 29 against 30 samples in ``stts`` (``CNT-2005``, ``CNT-2014``);
* ``--stz2-bad-field-size``: a ``stz2`` with ``field_size`` 3 in place of ``stsz`` (``CNT-2006``);
* ``--stss-out-of-range``: an ``stss`` entry 99 for a 30-sample track (``CNT-2009``);
* ``--sdtp-short``: an ``sdtp`` with 5 entries for 30 samples (``CNT-2010``);
* ``--ctts-short``: a ``ctts`` covering 10 of the 30 samples (``CNT-2011``);
* ``--co64-near-max``: the chunk offsets are a ``co64`` of values just below 2^64, so ``offset + size`` wraps
  (``CNT-2017``; a regression file for the layout check's saturating sum);
* ``--stsz-zero-size``: an ``stsz`` table in which sample 5 has size 0 (``CNT-2013``).

WI-1.224c adds one mode per remaining ISOBMFF code of chapter 8 §8.5 that the walk, a box decoder or the sample-table
expansion raises; ``CODE_MODES`` below maps each mode to its code and its one change to the base file (for example
``--stsh-present``: an ``stsh`` in ``stbl``, ``CNT-1030``), and ``tests/corpora/synthetic/isobmff-broken/README.md``
lists them. Part 2 adds the edit-list and fragment-timeline modes: ``Frag`` describes a fragmented file (ftyp, a
moov with empty tables and a ``trex``, then moof+mdat pairs with an optional ``sidx``, ``styp`` and ``mfra``) and
``frag_file`` builds it, for example ``--tfdt-gap`` (``CNT-4020``).
Part 3 adds the brand-check modes (``--dash-no-mvex``: a ``dash`` file without ``mvex``, ``CNT-7030``); ``Frag``
gained ``compat``, ``tw``, ``tables`` and ``mvex`` for them.
Part 4 makes every file raise its code alone (a complete AV1 sequence header, the CMAF boxes in ``--cmfc-two-tracks``,
consistent ``elst`` and ``sidx`` changes) and adds ``--fragments-without-moov`` (``CNT-0005``) and the ``hls-*`` modes.

Exit 0 ok, 2 usage.
"""

from __future__ import annotations

import argparse
import struct
import sys
from dataclasses import dataclass, replace
from typing import Any
from pathlib import Path

from bitstream import unescape

SAMPLES, SAMPLE_SIZE, W, H = 30, 640, 320, 240
AVC_SPS = bytes.fromhex("6764000dacd94141fb0110000003001000000303c8f1429960")
AVC_PPS = bytes.fromhex("68ebe3cb22c0")
HEVC_PS = [
    bytes.fromhex("40010c01ffff03700000030090000003000003001e959809"),
    bytes.fromhex("42010103700000030090000003000003001ea020810596566924caf01010000003001000000301e080"),
    bytes.fromhex("4401c172b42240"),
]


def box(kind: bytes, *body: bytes) -> bytes:
    payload = b"".join(body)
    return struct.pack(">I", 8 + len(payload)) + kind + payload


def full(kind: bytes, version: int, flags: int, *body: bytes) -> bytes:
    return box(kind, struct.pack(">I", version << 24 | flags), *body)


def leb128(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        out.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(out)


def obu(obu_type: int, payload: bytes, sized: bool = True) -> bytes:
    """One AV1 OBU (AV1 §5.3): a header byte, then ``obu_size`` and the payload, or just the payload when unsized."""
    header = obu_type << 3 | (2 if sized else 0)
    return bytes([header]) + (leb128(len(payload)) if sized else b"") + payload


def av1_sequence_header(high_bitdepth: bool = False, colour: tuple[int, int, int] | None = None) -> bytes:
    """A sequence header OBU (AV1 §5.5): profile 0, level 4.0 (seq_level_idx 8), 320x240, order hints, 4:2:0.

    The fields up to color_config are fixed; ``high_bitdepth`` and ``colour`` (primaries, transfer, matrix: not the
    sRGB triple) set color_config, then come film_grain_params_present 0 and the trailing bits.
    """
    bits = f"{int.from_bytes(bytes.fromhex('00000042227eef009e00'), 'big'):080b}"[:75]
    bits += f"{int(high_bitdepth)}0"  # high_bitdepth, mono_chrome
    bits += "1" + "".join(f"{v:08b}" for v in colour) if colour else "0"  # color_description_present_flag
    # color_range 0, chroma_sample_position 0, separate_uv_delta_q 0, film_grain_params_present 0, trailing one bit
    bits += "000001"
    bits += "0" * (-len(bits) % 8)
    return obu(1, int(bits, 2).to_bytes(len(bits) // 8, "big"))


# 8-bit, no colour description (WI-1.224c part 4: complete, so the syntax module parses it without a BR-0001 overrun)
AV1_SEQUENCE_HEADER = av1_sequence_header()


@dataclass(frozen=True)
class Tweak:
    """One change to the base file (WI-1.224c modes); the defaults leave the base file as it is."""

    entry: bytes = b""  # sample entry fourcc in place of avc1/hvc1/av01
    config: bytes | None = None  # codec configuration box in place of avcC/hvcC/av1C
    entry_extra: bytes = b""  # boxes after the codec configuration box in the sample entry
    pre_defined: int = -1  # the last field of VisualSampleEntry
    stsd_count: int = 1  # stsd.entry_count (one entry is written)
    matrix_a: int = 0x10000  # tkhd.matrix[0]
    tkhd_flags: int = 3  # track_enabled | track_in_movie
    tkhd_size: tuple[int, int] | None = None  # tkhd.width/height in pixels (default: the sample entry's W x H)
    tkhd_duration: int = SAMPLES * 1000 // 30  # movie timescale 1000: 1 s
    mdhd_timescale: int = 30000
    mdia_extra: bytes = b""  # boxes after minf in mdia
    edts: bytes = b""  # an `edts` after tkhd
    stbl_extra: tuple[bytes, ...] = ()  # boxes after stco/co64 in stbl
    stts: bytes | None = None
    stsc: bytes | None = None
    stco_entries: int = 3  # chunk offsets written (the file has 3 chunks)
    sdtp_stss: bool = False  # sdtp marks sample 2 as an I picture that stss does not list
    moov_extra: bytes = b""  # boxes at the end of moov
    head: bytes | None = None  # bytes in place of ftyp
    units: tuple[bytes, ...] = ()  # NAL units of every sample (4-byte lengths), the last one filling SAMPLE_SIZE
    tail: bytes = b""  # bytes after the last box


BASE = Tweak()


def hvcc(nals: list[bytes], complete: bool = True) -> bytes:
    """An hvcC with the VPS, SPS and PPS of ``nals`` (one array each) and 4-byte NAL lengths."""
    arrays = [bytes([0x80 * complete | (32 + i)]) + struct.pack(">HH", 1, len(n)) + n for i, n in enumerate(nals)]
    return box(
        b"hvcC",
        bytes([1]) + unescape(HEVC_PS[1])[3:15],
        bytes.fromhex("f000fcfdf8f800000f"),
        bytes([len(arrays)]),
        *arrays,
    )


def units_sample(units: tuple[bytes, ...], n: int) -> bytes:
    """One sample of NAL units with 4-byte lengths; the last unit is padded with filler to SAMPLE_SIZE bytes."""
    head = b"".join(struct.pack(">I", len(u)) + u for u in units[:-1])
    last = units[-1] + bytes((n * 13 + i) & 0x7F | 1 for i in range(SAMPLE_SIZE - len(head) - 4 - len(units[-1])))
    return head + struct.pack(">I", len(last)) + last


def sample_entry(hevc: bool, strip_ps: bool, av1: bool = False, tw: Tweak = BASE) -> bytes:
    if av1:
        config = box(b"av1C", bytes([0x81, 0x08, 0x0C, 0x00]), AV1_SEQUENCE_HEADER)
    elif hevc:
        config = hvcc(HEVC_PS if not strip_ps else [])
    else:
        config = box(
            b"avcC",
            bytes([1, 0x64, 0x00, 0x0D, 0xFF, 0xE1]),
            struct.pack(">H", len(AVC_SPS)),
            AVC_SPS,
            bytes([1]),
            struct.pack(">H", len(AVC_PPS)),
            AVC_PPS,
        )
    visual = bytes(6) + struct.pack(">H", 1) + bytes(16) + struct.pack(">HHIIIH", W, H, 0x480000, 0x480000, 0, 1)
    visual += bytes(32) + struct.pack(">Hh", 0x18, tw.pre_defined)
    if tw.config is not None:
        config = tw.config
    return box(tw.entry or (b"av01" if av1 else b"hvc1" if hevc else b"avc1"), visual, config, tw.entry_extra)


def trak(
    track_id: int,
    stbl: list[bytes],
    hevc: bool = False,
    strip_ps: bool = False,
    tkhd_extra: bytes = b"",
    stsd_box: bool = True,
    av1: bool = False,
    tw: Tweak = BASE,
) -> bytes:
    tkhd = full(
        b"tkhd",
        0,
        tw.tkhd_flags,
        struct.pack(">IIIII", 0, 0, track_id, 0, tw.tkhd_duration),
        bytes(8),
        struct.pack(">hhhH", 0, 0, 0, 0),
        struct.pack(">9I", tw.matrix_a, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000),
        struct.pack(">II", *((v << 16) for v in (tw.tkhd_size or (W, H)))),
        tkhd_extra,
    )
    mdhd = full(b"mdhd", 0, 0, struct.pack(">IIIIHH", 0, 0, tw.mdhd_timescale, SAMPLES * 1000, 0x55C4, 0))
    hdlr = full(b"hdlr", 0, 0, b"\0\0\0\0vide", bytes(12), b"VideoHandler\0")
    dinf = box(b"dinf", full(b"dref", 0, 0, struct.pack(">I", 1), full(b"url ", 0, 1)))
    stsd = full(b"stsd", 0, 0, struct.pack(">I", tw.stsd_count), sample_entry(hevc, strip_ps, av1, tw))
    stbl_box = box(b"stbl", *([stsd] if stsd_box else []), *stbl, *tw.stbl_extra)
    minf = box(b"minf", full(b"vmhd", 0, 1, bytes(8)), dinf, stbl_box)
    return box(b"trak", tkhd, tw.edts, box(b"mdia", mdhd, hdlr, minf, tw.mdia_extra))


def mvhd(next_id: int) -> bytes:
    return full(
        b"mvhd",
        0,
        0,
        struct.pack(">IIIIIH", 0, 0, 1000, SAMPLES * 1000 // 30, 0x10000, 0x0100),
        bytes(10),
        struct.pack(">9I", 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000),
        bytes(24),
        struct.pack(">I", next_id),
    )


def sample_bytes(mode: str, n: int) -> bytes:
    """One SAMPLE_SIZE-byte sample of the Deep-level modes (a NAL or OBU structure around filler)."""
    filler = bytes((n * 13 + i) & 0x7F for i in range(SAMPLE_SIZE))
    if mode == "avc1-inband-ps":  # 4-byte NAL lengths, as avcC says: SPS, PPS, then a slice NAL filling the sample
        head = b"".join(struct.pack(">I", len(x)) + x for x in (AVC_SPS, AVC_PPS))
        slice_len = SAMPLE_SIZE - len(head) - 4
        return head + struct.pack(">I", slice_len) + bytes([0x65]) + filler[: slice_len - 1]
    if mode == "av01-td-in-sample":  # a temporal delimiter before the frame OBU
        td = obu(2, b"")
        return td + obu(6, filler[: SAMPLE_SIZE - len(td) - 1 - len(leb128(SAMPLE_SIZE))])
    # av01-unsized-obu: a sequence header with no obu_size runs to the end of the sample
    return obu(1, filler[: SAMPLE_SIZE - 1], sized=False)


def progressive(mode: str, inject: bytes = b"", moov_first: bool = True, tw: Tweak = BASE) -> bytes:
    """The base file with one mutation applied to its sample table or moov.

    ``inject`` is put into ``moov`` between ``mvhd`` and ``trak``; ``moov_first=False`` moves ``moov`` after ``mdat``.
    """
    ftyp = box(b"ftyp", b"isom", struct.pack(">I", 0x200), b"isomiso2avc1mp41")
    chunks = [10, 10, 10]  # samples per chunk
    stts = tw.stts or full(b"stts", 0, 0, struct.pack(">III", 1, SAMPLES, 1000))
    if mode == "stts-count-overflow":
        stts = full(b"stts", 0, 0, struct.pack(">III", 1000000, SAMPLES, 1000))
    stsz = full(b"stsz", 0, 0, struct.pack(">II", SAMPLE_SIZE, SAMPLES))
    if mode == "stsz-count-short":
        stsz = full(b"stsz", 0, 0, struct.pack(">II", SAMPLE_SIZE, SAMPLES - 1))
    elif mode == "stsz-zero-size":
        sizes = [0 if n == 5 else SAMPLE_SIZE for n in range(SAMPLES)]
        stsz = full(b"stsz", 0, 0, struct.pack(">II", 0, SAMPLES), *(struct.pack(">I", z) for z in sizes))
    elif mode == "stz2-bad-field-size":
        stsz = full(b"stz2", 0, 0, bytes([0, 0, 0, 3]), struct.pack(">I", SAMPLES), bytes(SAMPLES * 3 // 8 + 1))
    if mode == "stsc-descending":
        entries = [struct.pack(">III", c, 10, 1) for c in (1, 3, 2)]  # first_chunk 1, then 3 > 2: not increasing
        stsc = full(b"stsc", 0, 0, struct.pack(">I", 3), *entries)
    else:
        stsc = tw.stsc or full(b"stsc", 0, 0, struct.pack(">I", 1), struct.pack(">III", 1, 10, 1))
    extra = []
    if mode == "stss-out-of-range":
        extra = [full(b"stss", 0, 0, struct.pack(">III", 2, 1, 99))]
    elif mode == "sdtp-short":
        extra = [full(b"sdtp", 0, 0, bytes(5))]
    elif mode == "ctts-short":
        extra = [full(b"ctts", 0, 0, struct.pack(">III", 1, 10, 0))]
    if mode == "ctts-v0-negative":
        extra = [
            full(
                b"ctts", 0, 0, struct.pack(">I", SAMPLES), *(struct.pack(">II", 1, 0xFFFFFC18) for _ in range(SAMPLES))
            )
        ]

    if tw.sdtp_stss:  # sample 2 depends on no other sample (an I picture), stss lists sample 1 only
        extra = [
            full(b"stss", 0, 0, struct.pack(">II", 1, 1)),
            full(b"sdtp", 0, 0, bytes(0x20 if n == 1 else 0x10 for n in range(SAMPLES))),
        ]

    def moov(offsets: list[int]) -> bytes:
        offsets = offsets[: tw.stco_entries]
        stco = full(b"stco", 0, 0, struct.pack(">I", len(offsets)), *(struct.pack(">I", o) for o in offsets))
        if mode == "co64-near-max":
            near = [2**64 - 700 + 10 * i for i in range(len(offsets))]
            stco = full(b"co64", 0, 0, struct.pack(">I", len(near)), *(struct.pack(">Q", o) for o in near))
        body = [mvhd(2)]
        if mode == "box-size-7":
            body.append(struct.pack(">I", 7) + b"free")  # size 7 < 8: an impossible box header
        if inject:
            body.append(inject)
        if mode == "elst-in-moov":
            body.append(full(b"elst", 0, 0, struct.pack(">I", 1), struct.pack(">IiHH", SAMPLES * 1000 // 30, 0, 1, 0)))
        body.append(
            trak(
                1,
                [stts, *([stts] if mode == "dup-stts" else []), *extra, stsc, stsz, stco],
                hevc=mode == "hvc1-strip-ps",
                strip_ps=True,
                tkhd_extra=bytes(4) if mode == "tkhd-padded" else b"",
                stsd_box=mode != "missing-stsd",
                av1=mode in ("av01-td-in-sample", "av01-unsized-obu"),
                tw=tw,
            )
        )
        return box(b"moov", *body, tw.moov_extra)

    head = ftyp if tw.head is None else tw.head
    data_start = len(head) + (len(moov([0] * len(chunks))) if moov_first else 0) + 8
    offsets = [data_start + sum(chunks[:i]) * SAMPLE_SIZE for i in range(len(chunks))]
    mdat = box(b"mdat", bytes((i * 7) & 0xFF for i in range(SAMPLES * SAMPLE_SIZE)))
    if mode in ("avc1-inband-ps", "av01-td-in-sample", "av01-unsized-obu"):
        mdat = box(b"mdat", b"".join(sample_bytes(mode, n) for n in range(SAMPLES)))
    elif tw.units:
        mdat = box(b"mdat", b"".join(units_sample(tw.units, n) for n in range(SAMPLES)))
    if mode == "stco-beyond-eof":
        offsets[-1] = data_start + len(mdat) + 4096
    elif mode == "samples-overlap":
        offsets[1] = offsets[0] + SAMPLE_SIZE
    elif mode == "sample-outside-mdat":
        offsets[0] = len(head) + 8  # inside moov
    return (head + moov(offsets) + mdat if moov_first else head + mdat + moov(offsets)) + tw.tail


def walk_variant(args: argparse.Namespace) -> bytes:
    """The §8.2.3 walk modes: the base file with one header-level change."""
    if args.moov_after_mdat:
        return progressive("none", moov_first=False)
    inject = b""
    if args.box_size is not None:
        word = struct.pack(">I", args.box_size)
        if args.box_size == 1:
            inject = word + b"free" + struct.pack(">Q", 8)  # largesize 8 < 16
        else:
            inject = word + b"free"
    elif args.nest is not None:
        inner = box(b"free")
        for _ in range(args.nest):
            inner = box(b"udta", inner)
        inject = inner
    elif args.uuid_size7:
        inject = struct.pack(">I", 7) + b"uuid"
    elif args.uuid_short:
        inject = struct.pack(">I", 20) + b"uuid" + bytes(12)
    elif args.nonprintable:
        inject = struct.pack(">I", 12) + b"\x00\x00\x00\x01" + bytes(4)
    elif args.overlap:
        inject = struct.pack(">I", 4096) + b"udta" + bytes(8)  # runs past the end of moov
    base = progressive("none", inject=inject if args.parent != "top" else b"")
    if args.box_size is not None and args.parent == "top":
        ftyp_len = struct.unpack(">I", base[:4])[0]
        word = struct.pack(">I", args.box_size) + b"free"
        base = base[:ftyp_len] + word + base[ftyp_len:]
    if args.moov_oversize is not None:
        at = struct.unpack(">I", base[:4])[0]
        base = base[:at] + struct.pack(">I", len(base) - at + args.moov_oversize) + base[at + 4 :]
    if args.truncate is not None:
        base = base[: args.truncate]
    if args.trailing is not None:
        base += bytes(range(1, args.trailing + 1))
    return base


def fragmented(brand: bytes, tracks: int, no_tfhd: bool = False) -> bytes:
    ftyp = box(b"ftyp", brand, struct.pack(">I", 0), b"iso6" + brand)
    empty = [full(k, 0, 0, struct.pack(">I", 0)) for k in (b"stts", b"stsc")] + [
        full(b"stsz", 0, 0, bytes(8)),
        full(b"stco", 0, 0, bytes(4)),
    ]
    trex = [full(b"trex", 0, 0, struct.pack(">IIIII", t, 1, 1000, 0, 0)) for t in range(1, tracks + 1)]
    # A cmfc file gets the mehd, colr and btrt CMAF asks for, so its one defect is the track count (part 4).
    cmaf = brand == b"cmfc"
    mehd = [full(b"mehd", 0, 0, struct.pack(">I", 1000))] if cmaf else []
    tw = Tweak(entry_extra=COLR_BTRT) if cmaf else BASE
    traks = (trak(t, empty, tw=tw) for t in range(1, tracks + 1))
    moov = box(b"moov", mvhd(tracks + 1), *traks, box(b"mvex", *mehd, *trex))

    def moof(offset: int) -> bytes:
        trafs = []
        for t in range(1, tracks + 1):
            tfhd = full(b"tfhd", 0, 0x020000, struct.pack(">I", t))  # default-base-is-moof
            tfdt = full(b"tfdt", 1, 0, struct.pack(">Q", 0))
            data_offset = offset + (t - 1) * SAMPLES * SAMPLE_SIZE // tracks
            n = SAMPLES // tracks
            trun = full(
                b"trun",
                0,
                0x000301,
                struct.pack(">Ii", n, data_offset),
                *(struct.pack(">II", 1000, SAMPLE_SIZE) for _ in range(n)),
            )
            trafs.append(box(b"traf", *([] if no_tfhd else [tfhd]), tfdt, trun))
        return box(b"moof", full(b"mfhd", 0, 0, struct.pack(">I", 1)), *trafs)

    first = moof(0)
    mdat = box(b"mdat", bytes((i * 11) & 0xFF for i in range(SAMPLES * SAMPLE_SIZE)))
    return ftyp + moov + moof(len(first) + 8) + mdat


def elst(*entries: tuple[int, int, int]) -> bytes:
    """An ``edts`` with a version-0 ``elst`` of (segment_duration, media_time, media_rate_integer) entries."""
    rows = (struct.pack(">IiHH", d, t, r, 0) for d, t, r in entries)
    return box(b"edts", full(b"elst", 0, 0, struct.pack(">I", len(entries)), *rows))


@dataclass(frozen=True)
class Frag:
    """A fragmented file (WI-1.224c): ftyp, a moov with empty tables, then `fragments` moof+mdat pairs of
    SAMPLES // fragments samples each; the defaults are a consistent file, each field one change to it."""

    fragments: int = 2
    seq: tuple[int, ...] = ()  # mfhd.sequence_number per fragment (default 1, 2, ...)
    tfhd_flags: int = 0x020000  # default-base-is-moof
    tfhd_fields: bytes = b""  # the optional tfhd fields its flags announce
    trun_flags: int = 0x000301  # data_offset, sample_duration, sample_size
    trun_extra: bytes = b""  # per-sample bytes after duration and size (flags, cts offset: as trun_flags say)
    first_flags: int | None = None  # first_sample_flags (with trun_flags 0x004)
    tfdt: tuple[int | None, ...] = ()  # baseMediaDecodeTime per fragment, None = no tfdt (default continuous)
    trex_track: int = 1  # track_ID of the trex
    trex_flags: int = 0  # trex default_sample_flags
    gap: bytes = b""  # a box between each moof and its mdat
    mdat_pad: int = 0  # unreferenced bytes at the end of each mdat
    offset_delta: int = 0  # added to the data_offset of the last trun
    traf_extra: bytes = b""  # boxes after trun in each traf
    empty_trun: bool = False  # a second trun with sample_count 0 in each traf
    overlap: int = 0  # the first traf as two truns, the second starting this many bytes before the first ends
    durations: tuple[int, ...] = ()  # sample_duration of the first samples of each traf (the rest last 1000)
    other_traf: bool = False  # a second traf (track 2, no samples) after track 1's in each moof
    base_offset: bool = False  # tfhd base_data_offset = the moof's offset (flag 0x000001)
    styp: tuple[bytes, ...] = ()  # an styp with this major brand before each moof
    sidx: dict[str, int] | None = None  # a sidx before the first moof: field -> delta / value
    mfra: dict[str, int] | None = None  # an mfra at the end: field -> delta
    edts: bytes = b""
    brand: bytes = b"iso6"
    compat: bytes = b"iso6"  # compatible brands before `brand`
    tw: Tweak = BASE  # changes to the trak (sample entry, stbl_extra)
    tables: tuple[bytes, ...] = ()  # stts/stsc/stsz/stco in place of the empty ones
    mvex: bool = True
    mehd: bool = False  # an mehd in mvex (CMAF files)
    moov: bool = True  # False: a fragment-only stream (a media segment without its initialisation segment)


def frag_file(f: Frag) -> bytes:
    n = SAMPLES // f.fragments
    ftyp = box(b"ftyp", f.brand, struct.pack(">I", 0), f.compat + f.brand)
    empty = [full(k, 0, 0, struct.pack(">I", 0)) for k in (b"stts", b"stsc")]
    empty += [full(b"stsz", 0, 0, bytes(8)), full(b"stco", 0, 0, bytes(4))]
    trex = full(b"trex", 0, 0, struct.pack(">IIIII", f.trex_track, 1, 1000, 0, f.trex_flags))
    tw = replace(f.tw, edts=f.edts) if f.edts else f.tw
    mehd = [full(b"mehd", 0, 0, struct.pack(">I", 1000))] if f.mehd else []
    mvex = [box(b"mvex", *mehd, trex)] if f.mvex else []
    moov = box(b"moov", mvhd(2), trak(1, list(f.tables) or empty, tw=tw), *mvex, tw.moov_extra)

    def moof(k: int, data_offset: int, at: int = 0) -> bytes:
        fields = struct.pack(">Q", at) if f.base_offset else f.tfhd_fields
        tfhd = full(b"tfhd", 0, f.tfhd_flags | (1 if f.base_offset else 0), struct.pack(">I", 1), fields)
        base = f.tfdt[k] if f.tfdt else k * n * 1000
        tfdt = [] if base is None else [full(b"tfdt", 1, 0, struct.pack(">Q", base))]
        head = struct.pack(">I", n)
        if f.trun_flags & 0x001:
            head += struct.pack(">i", data_offset + (f.offset_delta if k == f.fragments - 1 else 0))
        if f.trun_flags & 0x004:
            head += struct.pack(">I", f.first_flags or 0)
        tail = (struct.pack(">I", SAMPLE_SIZE) if f.trun_flags & 0x200 else b"") + f.trun_extra
        durations = [f.durations[i] if i < len(f.durations) else 1000 for i in range(n)]
        rows = [(struct.pack(">I", d) if f.trun_flags & 0x100 else b"") + tail for d in durations]
        truns = [full(b"trun", 0, f.trun_flags, head, *rows)]
        if f.overlap and k == 0:  # two halves; the mdat is `overlap` bytes shorter, so every byte is still referenced
            half, second = n // 2, data_offset + (n // 2) * SAMPLE_SIZE - f.overlap
            truns = [
                full(b"trun", 0, f.trun_flags, struct.pack(">Ii", c, at), *rows[:c])
                for c, at in ((half, data_offset), (n - half, second))
            ]
        if f.empty_trun:
            truns.append(full(b"trun", 0, 0x000301, struct.pack(">Ii", 0, data_offset)))
        mfhd = full(b"mfhd", 0, 0, struct.pack(">I", f.seq[k] if f.seq else k + 1))
        other = [box(b"traf", full(b"tfhd", 0, 0, struct.pack(">I", 2)))] if f.other_traf else []
        return box(b"moof", mfhd, box(b"traf", tfhd, *tfdt, *truns, f.traf_extra), *other)

    def mdat(k: int) -> bytes:
        size = n * SAMPLE_SIZE - (f.overlap if k == 0 else 0)
        return box(b"mdat", bytes((i * 11 + k) & 0xFF for i in range(size)), bytes(f.mdat_pad))

    pairs: list[bytes] = []
    styps: list[bytes] = []
    for k in range(f.fragments):
        styps.append(box(b"styp", f.styp[k], struct.pack(">I", 0), f.styp[k]) if f.styp else b"")
        size = len(moof(k, 0))
        at = len(ftyp) + (len(moov) if f.moov else 0) + sum(len(p) for p in pairs) + len(styps[k])  # without a sidx
        pairs.append(styps[k] + moof(k, size + len(f.gap) + 8, at) + f.gap + mdat(k))
    body = ftyp + (moov if f.moov else b"")
    if f.sidx is not None:  # one reference per fragment, each starting with a SAP of type 1
        sx = f.sidx
        refs = [
            struct.pack(
                ">III",
                len(p) + (sx.get("size", 0) if k == len(pairs) - 1 else 0),
                n * 1000 + sx.get("duration", 0),
                sx.get("sap", 0x90000000),
            )
            for k, p in enumerate(pairs)
        ][: sx.get("refs", len(pairs))]
        fields = struct.pack(">IIII", 1, sx.get("timescale", 30000), sx.get("ept", 0), 0)
        body += full(b"sidx", 0, 0, fields, struct.pack(">HH", 0, len(refs)), *refs)
    moofs = []
    for k, p in enumerate(pairs):
        moofs.append(len(body) + len(styps[k]))
        body += p
    if f.mfra is not None:  # one tfra entry per fragment, then the mfro
        mx = f.mfra
        rows = (struct.pack(">IIBBB", k * n * 1000, o + mx.get("offset", 0), 1, 1, 1) for k, o in enumerate(moofs))
        tfra = full(b"tfra", 0, 0, struct.pack(">III", 1, 0, len(moofs)), *rows)
        size = 8 + len(tfra) + 16
        body += box(b"mfra", tfra, full(b"mfro", 0, 0, struct.pack(">I", size + mx.get("size", 0))))
    return body


def roll_sgpd(entries: int) -> bytes:
    """A version-1 ``sgpd`` of ``roll`` entries (default_length 2, roll_distance -1)."""
    return full(b"sgpd", 1, 0, b"roll", struct.pack(">II", 2, entries), struct.pack(">h", -1) * entries)


def sbgp(grouping: bytes, runs: list[tuple[int, int]]) -> bytes:
    return full(b"sbgp", 0, 0, grouping, struct.pack(">I", len(runs)), *(struct.pack(">II", c, i) for c, i in runs))


def dovi(kind: bytes, profile: int, compat: int = 1) -> bytes:
    """A Dolby Vision configuration box: version 1.0, ``profile``, level 6, RPU and BL present, ``compat``."""
    return box(
        kind, bytes([1, 0]), struct.pack(">H", profile << 9 | 6 << 3 | 1 << 2 | 1), bytes([compat << 4]), bytes(19)
    )


AV1C_PADDING = box(b"av1C", bytes([0x81, 0x08, 0x0C, 0x00]), AV1_SEQUENCE_HEADER, obu(15, bytes(1)))
VPCC_INIT = full(b"vpcC", 1, 0, bytes([0, 10, 0x82, 1, 1, 1]), struct.pack(">H", 2), bytes(2))
QT_META = box(b"udta", box(b"meta", full(b"hdlr", 0, 0, bytes(4), b"mdir", bytes(13))))
CSLG_NEGATIVE = full(b"cslg", 0, 0, struct.pack(">5i", -1, 0, 0, 0, SAMPLES * 1000))
STSS_ALL = full(b"stss", 0, 0, struct.pack(">I", SAMPLES), *(struct.pack(">I", n + 1) for n in range(SAMPLES)))


# WI-1.224c: one mode per ISOBMFF code of chapter 8 §8.5 that the walk, a box decoder or the sample-table expansion
# raises. Mode -> (code, the change to the base file, or the whole file).
@dataclass(frozen=True)
class Heif:
    """One change to the HEIF base file (WI-1.224c part 5): a `mif1`/`miaf` image whose primary `hvc1` item 1 has the
    `hvcC`, `ispe`, `pixi` and `colr` MIAF asks for, its data in the `mdat`."""

    props: tuple[str, ...] = ("hvcC", "ispe", "pixi", "colr")  # the ipco properties, all associated with item 1
    extra_assoc: tuple[int, ...] = ()  # 1-based property indices associated after those
    iinf_count: int = 1  # iinf.entry_count (one infe is written)
    offset_size: int = 4  # iloc offset_size and length_size
    extent_offset: int = 0  # added to the extent offset (the mdat payload)
    pitm: int = 1


CODE_MODES: dict[str, tuple[str, Tweak | Frag | Heif | bytes]] = {
    "no-ftyp": ("CNT-0002", Tweak(head=b"")),
    "tiny-file": ("CNT-0006", b"\0\0\0\x10"),
    "largesize-at-eof": ("CNT-0102", Tweak(tail=struct.pack(">I", 1) + b"free" + bytes(4))),
    "fullbox-short": ("CNT-0110", Tweak(mdia_extra=box(b"elng"))),
    "unknown-box": ("CNT-1001", Tweak(moov_extra=box(b"zzzz", bytes(4)))),
    "pasp-truncated": ("CNT-1002", Tweak(entry_extra=box(b"pasp", bytes(4)))),
    "cslg-version-2": ("CNT-1003", Tweak(stbl_extra=(full(b"cslg", 2, 0, bytes(20)),))),
    "pasp-trailing": ("CNT-1005", Tweak(entry_extra=box(b"pasp", struct.pack(">III", 1, 1, 0)))),
    "qt-meta": ("CNT-1006", Tweak(moov_extra=QT_META)),
    "pre-defined-zero": ("CNT-1007", Tweak(pre_defined=0)),
    "stsd-count-two": ("CNT-1010", Tweak(stsd_count=2)),
    "avc3-ps-in-avcc": ("CNT-1020", Tweak(entry=b"avc3")),
    "av1c-padding-obu": ("CNT-1021", Tweak(entry=b"av01", config=AV1C_PADDING)),
    "vpcc-init-data": ("CNT-1022", Tweak(entry=b"vp09", config=VPCC_INIT)),
    "clap-zero-den": ("CNT-1023", Tweak(entry_extra=box(b"clap", struct.pack(">8I", W, 0, H, 1, 0, 1, 0, 1)))),
    "tkhd-scaled-matrix": ("CNT-1024", Tweak(matrix_a=0x20000)),
    "stsh-present": ("CNT-1030", Tweak(stbl_extra=(full(b"stsh", 0, 0, struct.pack(">I", 0)),))),
    "mdhd-timescale-zero": ("CNT-1032", Tweak(mdhd_timescale=0)),
    "colr-nclc": ("CNT-5002", Tweak(entry_extra=box(b"colr", b"nclc", struct.pack(">HHH", 1, 1, 1)))),
    "dvcc-profile-8": ("CNT-5020", Tweak(entry_extra=dovi(b"dvcC", 8))),
    "stts-zero-delta": ("CNT-2001", Tweak(stts=full(b"stts", 0, 0, struct.pack(">5I", 2, 1, 0, SAMPLES - 1, 1000)))),
    "stsc-bad-description": ("CNT-2004", Tweak(stsc=full(b"stsc", 0, 0, struct.pack(">4I", 1, 1, 10, 2)))),
    "stco-and-co64": ("CNT-2008", Tweak(stbl_extra=(full(b"co64", 0, 0, struct.pack(">I", 0)),))),
    "cslg-negative-shift": ("CNT-2012", Tweak(stbl_extra=(CSLG_NEGATIVE,))),
    "stco-two-chunks": ("CNT-2015", Tweak(stco_entries=2)),
    "sdtp-i-not-sync": ("CNT-2018", Tweak(sdtp_stss=True)),
    "stss-every-sample": ("CNT-2019", Tweak(stbl_extra=(STSS_ALL,))),
    "sgpd-v0-unknown": ("CNT-2020", Tweak(stbl_extra=(full(b"sgpd", 0, 0, b"zzzz", struct.pack(">I", 1), bytes(2)),))),
    "sbgp-without-sgpd": ("CNT-2021", Tweak(stbl_extra=(sbgp(b"roll", [(SAMPLES, 1)]),))),
    "sbgp-too-many-samples": ("CNT-2022", Tweak(stbl_extra=(roll_sgpd(1), sbgp(b"roll", [(SAMPLES + 10, 1)])))),
    # Edit lists (§8.4.2) of the base file (media 1 s, tkhd 1 s) and of the fragmented file.
    "elst-starts-beyond-media": ("CNT-3001", Tweak(edts=elst((1000, 60000, 1)))),
    "elst-exceeds-media": ("CNT-3002", Tweak(edts=elst((1000, 15000, 1)))),
    "elst-rate-2": ("CNT-3003", Tweak(edts=elst((1000, 0, 2)))),
    "elst-short": ("CNT-3004", Tweak(edts=elst((500, 0, 1)))),
    "frag-late-start-no-elst": (
        "CNT-3011",
        Frag(tfdt=(3000, 18000), trun_flags=0xB01, trun_extra=struct.pack(">I", 1000)),
    ),
    "frag-two-edits": ("CNT-3012", Frag(edts=elst((500, 0, 1), (500, 15000, 1)))),
    # Fragments (§8.4.3) of the fragmented file.
    "mfhd-seq-repeats": ("CNT-4001", Frag(seq=(1, 1))),
    "tfhd-base-and-moof": ("CNT-4002", Frag(base_offset=True)),
    "trun-both-flags": ("CNT-4003", Frag(trun_flags=0x705, first_flags=0, trun_extra=bytes(4))),
    "free-between-moof-mdat": ("CNT-4004", Frag(gap=box(b"free"))),
    "trun-no-defaults": ("CNT-4005", Frag(trex_track=9, trun_flags=0x201)),
    "traf-implicit-bases": ("CNT-4006", Frag(tfhd_flags=0, other_traf=True)),
    "trun-no-data-offset": ("CNT-4007", Frag(trun_flags=0x300)),
    "no-tfdt": ("CNT-4008", Frag(tfdt=(0, None))),
    "tfra-wrong-moof": ("CNT-4010", Frag(mfra={"offset": 4})),
    "mfro-wrong-size": ("CNT-4011", Frag(mfra={"size": 4})),
    "tfdt-gap": ("CNT-4020", Frag(tfdt=(0, 30000))),
    "trun-past-mdat": ("CNT-4021", Frag(offset_delta=4096)),
    "mdat-unreferenced-tail": ("CNT-4022", Frag(mdat_pad=100)),
    "sidx-wrong-size": ("CNT-4030", Frag(sidx={"size": 4})),
    "sidx-other-timescale": ("CNT-4031", Frag(sidx={"timescale": 1000})),
    "sidx-wrong-duration": ("CNT-4032", Frag(sidx={"duration": 1000})),
    "sidx-wrong-ept": ("CNT-4033", Frag(sidx={"ept": 1000})),
    "sidx-sap-not-sync": ("CNT-4034", Frag(sidx={}, trex_flags=0x10000)),
    "trun-empty": ("CNT-4035", Frag(empty_trun=True)),
    "styp-brands-differ": ("CNT-4036", Frag(styp=(b"msdh", b"iso6"))),
}


def ftyp_of(major: bytes, *compat: bytes) -> bytes:
    return box(b"ftyp", major, struct.pack(">I", 0), *compat)


AVCC_NO_SPS = box(b"avcC", bytes([1, 0x64, 0x00, 0x0D, 0xFF, 0xE0]), bytes([0]))
HVCC_INCOMPLETE = hvcc(HEVC_PS, complete=False)
AV1C_NO_SEQ = box(b"av1C", bytes([0x81, 0x08, 0x0C, 0x00]))
FRAG_EMPTY = (
    full(b"stts", 0, 0, bytes(4)),
    full(b"stsc", 0, 0, bytes(4)),
    full(b"stsz", 0, 0, bytes(8)),
    full(b"stco", 0, 0, bytes(4)),
)
ONE_ENTRY_STCO = full(b"stco", 0, 0, struct.pack(">II", 1, 0))
TFHD_DEFAULTS = struct.pack(">IIII", 1, 1000, SAMPLE_SIZE, 0)  # sample_description_index, duration, size, flags
EMSG = full(b"emsg", 0, 0, b"\0\0", struct.pack(">IIII", 1000, 0, 0, 1))

COLR = box(b"colr", b"nclx", struct.pack(">HHHB", 1, 1, 1, 0))
BTRT = box(b"btrt", bytes(12))
COLR_BTRT = COLR + BTRT


def cmaf(brand: bytes, tw: Tweak = BASE, **fields: Any) -> Frag:
    """A CMAF fragmented file: the mehd, colr and btrt CMAF asks for, so only the mode's change is a defect."""
    return Frag(brand=brand, mehd=True, tw=replace(tw, entry_extra=COLR_BTRT + tw.entry_extra), **fields)


# WI-1.224c part 3: the brand checks of §8.4.5 (check_brands at the Standard level).
CODE_MODES |= {
    "tfdt-without-iso5": ("CNT-7001", Frag(brand=b"isom", compat=b"isom")),
    "mp42-mp4v-no-esds": ("CNT-7002", Tweak(head=ftyp_of(b"mp42", b"mp42isom"), entry=b"mp4v", config=b"")),
    "avcc-no-sps": ("CNT-7003", Tweak(config=AVCC_NO_SPS)),
    "hvcc-incomplete-array": ("CNT-7006", Tweak(entry=b"hvc1", config=HVCC_INCOMPLETE)),
    "av1c-no-sequence-header": ("CNT-7007", Tweak(entry=b"av01", config=AV1C_NO_SEQ)),
    "cmfc-no-mvex": ("CNT-7011", cmaf(b"cmfc", mvex=False, tfhd_flags=0x02003A, tfhd_fields=TFHD_DEFAULTS)),
    "cmfc-stco-entries": ("CNT-7013", cmaf(b"cmfc", tables=(*FRAG_EMPTY[:3], ONE_ENTRY_STCO))),
    "cmfc-tfhd-no-base-is-moof": ("CNT-7015", cmaf(b"cmfc", tfhd_flags=0)),
    "cmfc-no-tfdt": ("CNT-7016", cmaf(b"cmfc", tfdt=(None, None))),
    "cmfc-sdtp": (
        "CNT-7017",
        cmaf(b"cmfc", tw=Tweak(stbl_extra=(full(b"sdtp", 0, 0),))),
    ),  # one byte per moov sample: 0
    "cmf2-elst-media-time": ("CNT-7020", cmaf(b"cmf2", edts=elst((983, 500, 1)), tw=Tweak(tkhd_duration=983))),
    "cmf2-cslg": ("CNT-7021", cmaf(b"cmf2", tw=Tweak(stbl_extra=(full(b"cslg", 0, 0, bytes(20)),)))),
    "cmf2-avc3": ("CNT-7022", cmaf(b"cmf2", tw=Tweak(entry=b"avc3", config=AVCC_NO_SPS))),
    "cmfs-no-styp": ("CNT-7023", cmaf(b"cmfs")),
    "cmfl-two-moofs": ("CNT-7024", cmaf(b"cmfl")),
    "cmff-emsg-after-moof": ("CNT-7025", cmaf(b"cmff", gap=EMSG)),
    "dash-no-mvex": ("CNT-7030", Tweak(head=ftyp_of(b"dash", b"isomdash"))),
    "msix-moof-not-in-sidx": ("CNT-7032", Frag(brand=b"msix", sidx={"refs": 1})),
    "lmsg-not-last": ("CNT-7033", Frag(styp=(b"lmsg", b"lmsg"))),
    "m4v-no-ilst": ("CNT-7050", Tweak(head=ftyp_of(b"M4V ", b"M4V isom"))),
    "mif1-no-meta": ("CNT-8010", Tweak(head=ftyp_of(b"mif1", b"mif1isom"))),
    "fragments-without-moov": ("CNT-0005", Frag(moov=False)),
    # hls_*.mp4 files are checked as HLS segments (BrandOptions::hls_context, diag_coverage_test.cpp)
    "hls-no-tfdt": ("CNT-7040", Frag(tfdt=(None, None))),
    "hls-cmfc-avc3": ("CNT-7041", cmaf(b"cmfc", tw=Tweak(entry=b"avc3", config=AVCC_NO_SPS))),
    "cmfc-no-colr": ("CNT-7018", Frag(brand=b"cmfc", mehd=True, tw=Tweak(entry_extra=BTRT))),
    "cmfc-no-btrt": ("CNT-7019", Frag(brand=b"cmfc", mehd=True, tw=Tweak(entry_extra=COLR))),
}


def nclx(primaries: int, transfer: int, matrix: int) -> bytes:
    return box(b"colr", b"nclx", struct.pack(">HHHB", primaries, transfer, matrix, 0))


def st2086(max_luminance: int) -> bytes:
    """The 24 bytes of mdcv and of SEI 137: BT.2020 primaries, D65 white, ``max_luminance``, 0.005 cd/m² min."""
    return struct.pack(">8HII", 8500, 39850, 6550, 2300, 35400, 14600, 15635, 16450, max_luminance, 50)


def avc_sei(payload_type: int, payload: bytes) -> bytes:
    """An H.264 SEI NAL with one message (H.264 §7.3.2.3), with emulation prevention bytes."""
    rbsp = bytes([payload_type, len(payload)]) + payload + b"\x80"
    out = bytearray([0x06])
    zeros = 0
    for b in rbsp:
        if zeros >= 2 and b <= 3:
            out.append(3)
            zeros = 0
        out.append(b)
        zeros = zeros + 1 if b == 0 else 0
    return bytes(out)


IDR = (bytes([0x65]),)  # the H.264 IDR slice that fills a sample
HEVC_IDR = (bytes([0x26, 0x01]),)  # IDR_W_RADL
HEVC_RPU = bytes([0x7C, 0x01]) + bytes(range(1, 33))  # NAL type 62 (UNSPEC62), the Dolby Vision RPU
COLR_PQ = nclx(9, 16, 9)
MDCV = box(b"mdcv", st2086(10000000))
HEVC = Tweak(entry=b"hvc1", config=hvcc(HEVC_PS))
AV1 = Tweak(entry=b"av01", config=box(b"av1C", bytes([0x81, 0x08, 0x0C, 0x00]), AV1_SEQUENCE_HEADER))
AV1C_10BIT = bytes([0x81, 0x08, 0x4C, 0x00])  # high_bitdepth 1

# WI-1.224c part 5: the HDR summary of §8.4.6 (hdr_*.mp4 files: diag_coverage_test.cpp runs summarize_hdr on them).
# Each file has a colr, except hdr_no_colr: the other files of this directory have none and would all raise CNT-5007.
CODE_MODES |= {
    "hdr-colr-vs-av1": (
        "CNT-5001",
        replace(
            AV1,
            config=box(b"av1C", bytes([0x81, 0x08, 0x0C, 0x00]), av1_sequence_header(colour=(9, 16, 9))),
            entry_extra=COLR,
        ),
    ),
    "hdr-mdcv-vs-sei": (
        "CNT-5003",
        Tweak(entry_extra=COLR_PQ + MDCV, units=(avc_sei(137, st2086(40000000)), *IDR)),
    ),
    "hdr-clli-vs-sei": (
        "CNT-5004",
        Tweak(
            entry_extra=COLR_PQ + MDCV + box(b"clli", struct.pack(">HH", 1000, 400)),
            units=(avc_sei(144, struct.pack(">HH", 4000, 400)), *IDR),
        ),
    ),
    "hdr-av1c-depth": (
        "CNT-5005",
        replace(AV1, config=box(b"av1C", AV1C_10BIT, AV1_SEQUENCE_HEADER), entry_extra=COLR),
    ),
    "hdr-avcc-profile": (
        "CNT-5006",
        Tweak(
            config=box(
                b"avcC",
                bytes([1, 0x4D, 0x00, 0x0D, 0xFF, 0xE1]),
                struct.pack(">H", len(AVC_SPS)),
                AVC_SPS,
                bytes([1]),
                struct.pack(">H", len(AVC_PPS)),
                AVC_PPS,
            ),
            entry_extra=COLR,
        ),
    ),
    "hdr-no-colr": ("CNT-5007", BASE),
    "hdr-transfer-unspecified": (
        "CNT-5008",
        replace(
            AV1, config=box(b"av1C", AV1C_10BIT, av1_sequence_header(high_bitdepth=True)), entry_extra=nclx(9, 2, 9)
        ),
    ),
    "hdr-rpu-no-dovi": ("CNT-5010", replace(HEVC, entry_extra=COLR_PQ + MDCV, units=(HEVC_RPU, *HEVC_IDR))),
    "hdr-dovi-no-rpu": ("CNT-5011", replace(HEVC, entry_extra=COLR_PQ + dovi(b"dvvC", 8))),
    "hdr-pq-no-static": ("CNT-5012", Tweak(entry_extra=COLR_PQ)),
    "hdr-dovi-compat-sdr": (
        "CNT-5021",
        replace(HEVC, entry_extra=COLR + dovi(b"dvvC", 8), units=(HEVC_RPU, *HEVC_IDR)),
    ),
    # a DV-only entry whose base layer says it is HDR10-compatible (#1437: hvcC is allowed in dvh1)
    "hdr-dvh1-compat": (
        "CNT-5022",
        replace(HEVC, entry=b"dvh1", entry_extra=COLR_PQ + dovi(b"dvcC", 5), units=(HEVC_RPU, *HEVC_IDR)),
    ),
}


HEIF_PROPS = {
    "hvcC": hvcc(HEVC_PS),
    "ispe": full(b"ispe", 0, 0, struct.pack(">II", W, H)),
    "pixi": full(b"pixi", 0, 0, bytes([3, 8, 8, 8])),
    "colr": COLR,
    "imir": box(b"imir", bytes([0])),
    "irot": box(b"irot", bytes([1])),
}


def heif_file(h: Heif) -> bytes:
    ftyp = ftyp_of(b"mif1", b"mif1miaf")
    data = units_sample(HEVC_IDR, 0)[:64]
    props = [HEIF_PROPS[p] for p in h.props]
    assoc = [*range(1, len(props) + 1), *h.extra_assoc]
    ipma = full(b"ipma", 0, 0, struct.pack(">IHB", 1, 1, len(assoc)), bytes(0x80 | i for i in assoc))
    iinf = full(
        b"iinf", 0, 0, struct.pack(">H", h.iinf_count), full(b"infe", 2, 0, struct.pack(">HH", 1, 0), b"hvc1\0")
    )
    size = {4: ">I", 8: ">Q"}.get(h.offset_size, ">I")

    def meta(offset: int) -> bytes:
        extent = struct.pack(">HHHH", 1, 0, 0, 1) + struct.pack(size, offset) + struct.pack(size, len(data))
        iloc = full(b"iloc", 0, 0, bytes([h.offset_size << 4 | h.offset_size, 0]), extent)
        hdlr = full(b"hdlr", 0, 0, b"\0\0\0\0pict", bytes(12), b"\0")
        pitm = full(b"pitm", 0, 0, struct.pack(">H", h.pitm))
        return full(b"meta", 0, 0, hdlr, pitm, iloc, iinf, box(b"iprp", box(b"ipco", *props), ipma))

    offset = len(ftyp) + len(meta(0)) + 8
    return ftyp + meta(offset + h.extent_offset) + box(b"mdat", data)


CODE_MODES |= {
    "heif-iinf-count": ("CNT-8001", Heif(iinf_count=2)),
    "heif-iloc-size": ("CNT-8002", Heif(offset_size=2)),
    "heif-iloc-beyond-eof": ("CNT-8003", Heif(extent_offset=4096)),
    "heif-ipma-index": ("CNT-8004", Heif(extra_assoc=(9,))),
    "heif-pitm-unknown": ("CNT-8005", Heif(pitm=2)),
    "heif-no-ispe": ("CNT-8011", Heif(props=("hvcC", "pixi", "colr"))),
    "heif-no-pixi": ("CNT-8012", Heif(props=("hvcC", "ispe", "colr"))),
    "heif-imir-before-irot": ("CNT-8013", Heif(props=(*Heif().props, "imir", "irot"))),
    "heif-no-colr": ("CNT-8014", Heif(props=("hvcC", "ispe", "pixi"))),
}


KID = bytes(range(1, 17))
PIFF_TENC = bytes.fromhex("8974dbce7be74c5184f97148f9882554")
WIDEVINE = bytes.fromhex("edef8ba979d64acea3c827dcd51d21ed")
PIFF_TENC_BOX = box(b"uuid", PIFF_TENC, struct.pack(">I", 0), b"\0\0\x01\x08", KID)  # AES-CTR, 8-byte IVs


def tenc(iv_size: int = 8, protected: int = 1, pattern: int | None = None, kid: bytes = KID) -> bytes:
    """A `tenc` (23001-7 §8.2): v0, or v1 with the crypt:skip ``pattern`` byte (cbcs)."""
    head = bytes([0, pattern or 0, protected, iv_size]) + kid
    return full(
        b"tenc", 0 if pattern is None else 1, 0, head, bytes([16]) + bytes(16) if protected and not iv_size else b""
    )


def sinf(scheme: bytes = b"cenc", schi: bytes | None = None) -> bytes:
    """`sinf` of an encrypted `avc1` (encv): frma, schm and schi with the track's tenc (14496-12 §8.12)."""
    schm = full(b"schm", 0, 0, scheme, struct.pack(">I", 0x10000))
    return box(b"sinf", box(b"frma", b"avc1"), schm, box(b"schi", tenc() if schi is None else schi))


def senc(records: int = SAMPLES // 2, iv_size: int = 8, clear: int = 16, total: int = SAMPLE_SIZE) -> bytes:
    """A `senc` with subsamples (flag 2): ``records`` samples, each an IV and one (clear, protected) pair."""
    rec = bytes(range(iv_size)) + struct.pack(">HHI", 1, clear, total - clear)
    return full(b"senc", 0, 2, struct.pack(">I", records), rec * records)


def pssh(system_id: bytes = WIDEVINE, data: bytes = b"\x08\x01", size_delta: int = 0) -> bytes:
    return full(b"pssh", 0, 0, system_id, struct.pack(">I", len(data) + size_delta), data)


def cenc(entry_sinf: bytes | None = None, traf: bytes | None = None, moov_extra: bytes = b"") -> Frag:
    """A fragmented `cenc` file: an encv entry with its sinf, and a senc for the 15 samples of each traf."""
    tw = Tweak(entry=b"encv", entry_extra=sinf() if entry_sinf is None else entry_sinf, moov_extra=moov_extra)
    return Frag(tw=tw, traf_extra=senc() if traf is None else traf)


# WI-1.224c part 6: the CENC checks of §8.4.4 (build_encryption_map) and of the encryption box decoders.
CODE_MODES |= {
    "cenc-iv-size-unknown": ("CNT-6001", cenc(entry_sinf=sinf(schi=b""), traf=senc(iv_size=3))),
    "cenc-tenc-iv-size": ("CNT-6003", cenc(entry_sinf=sinf(schi=tenc(iv_size=4)), traf=senc(iv_size=4))),
    "cenc-pssh-data-size": ("CNT-6004", cenc(moov_extra=pssh(size_delta=4))),
    "cenc-pssh-unknown-system": ("CNT-6009", cenc(moov_extra=pssh(system_id=bytes(range(16))))),
    "cenc-iv-size-inferred": ("CNT-6014", cenc(entry_sinf=sinf(schi=b""))),
    "cenc-subsamples-short": ("CNT-6002", cenc(traf=senc(total=SAMPLE_SIZE - 10))),
    "cenc-unprotected": ("CNT-6006", cenc(entry_sinf=sinf(schi=tenc(iv_size=0, protected=0)), traf=b"")),
    "cenc-clear-nal-header": ("CNT-6007", cenc(traf=senc(clear=2))),
    "cbcs-per-sample-iv": ("CNT-6008", cenc(entry_sinf=sinf(b"cbcs", tenc(pattern=0x19)))),
    "cenc-senc-short": ("CNT-6015", cenc(traf=senc(records=SAMPLES // 2 - 1))),
    # §8.4.2 rule 3 (check_elst_tfdt): an elst media_time of 5000 against a first fragment presented at 0
    "frag-elst-media-time": ("CNT-3010", Frag(edts=elst((800, 5000, 1)), tw=Tweak(tkhd_duration=800))),
    # part 2's file, now an encrypted track: a senc without the tenc of its track also raises CNT-6001 and CNT-6015
    "saio-not-senc": ("CNT-6005", cenc(traf=senc() + full(b"saio", 0, 0, struct.pack(">II", 1, 0)))),
    "piff-tenc": ("CNT-6010", cenc(entry_sinf=sinf(b"piff", PIFF_TENC_BOX))),
}

# WI-1.224d: the sample-layout check over fragment samples (§8.4.1 step 6): two truns of the first traf whose data
# ranges overlap by 100 bytes.
CODE_MODES |= {"frag-samples-overlap": ("CNT-2016", Frag(overlap=100))}

# WI-1.224e part a: the §8.5 rows that had no emitter. CNT-1031 (hdlr decoder), CNT-1033..1035 (validation driver,
# Standard level), CNT-2032 (fragment part, SPEC-ASSUMPTION(#1473)), CNT-2033 (sample table expansion) and
# CNT-6011..6013 (CENC map and tenc decoder).
CODE_MODES |= {
    # in a moov `meta`, so the trak keeps its video handler (a sample entry is read by its track's handler)
    "hdlr-unknown-handler": (
        "CNT-1031",
        Tweak(moov_extra=full(b"meta", 0, 0, full(b"hdlr", 0, 0, b"\0\0\0\0zzzz", bytes(12), b"\0"))),
    ),
    "tkhd-mdhd-duration": ("CNT-1033", Tweak(tkhd_duration=2 * SAMPLES * 1000 // 30)),
    "tkhd-size-scaled": ("CNT-1034", Tweak(tkhd_size=(2 * W, H))),
    "tkhd-not-in-movie": ("CNT-1035", Tweak(tkhd_flags=1)),
    # the second sample lasts 0 ticks and the third 2000, so each traf still spans what the next tfdt says
    "frag-zero-duration": ("CNT-2032", Frag(durations=(1000, 0, 2000))),
    "ctts-late-start": (
        "CNT-2033",
        Tweak(stbl_extra=(full(b"ctts", 0, 0, struct.pack(">I", 1), struct.pack(">II", SAMPLES, 1000)),)),
    ),
    "piff-and-cenc": ("CNT-6011", cenc(entry_sinf=sinf(schi=tenc() + PIFF_TENC_BOX))),
    "encv-no-sinf": ("CNT-6012", cenc(entry_sinf=b"", traf=b"")),
    "tenc-zero-kid": ("CNT-6013", cenc(entry_sinf=sinf(schi=tenc(kid=bytes(16))))),
}

# WI-1.224e part b: CNT-1004 (validation driver, a flag bit the registry row of tkhd does not define) and CNT-0040,
# which every encrypted track raises (the walk, on the trak; #1471).
CODE_MODES |= {"tkhd-flags-reserved": ("CNT-1004", Tweak(tkhd_flags=0x13))}

# Second codes that are part of the defect itself (WI-1.224c part 3: the part-3 files raise nothing else at Info
# or above, diag_coverage_test.cpp checks this).
ALSO_EXPECTED: dict[str, tuple[str, ...]] = {
    # without data_offset the samples start at the moof, outside the mdat, which no trun references then
    "trun-no-data-offset": ("CNT-4021", "CNT-4022"),
    # with no duration default every sample lasts 0: the next tfdt is a gap
    "trun-no-defaults": ("CNT-4020", "CNT-2032"),
    # a version-0 sgpd of an unknown type has no entry length: its entry bytes are left unparsed
    "sgpd-v0-unknown": ("CNT-1005",),
    # with no tfdt the DTS is inferred by continuity
    "cmfc-no-tfdt": ("CNT-4008",),
    "hls-no-tfdt": ("CNT-4008",),
    # mehd lives in mvex: no mvex is also no mehd (mvhd.duration is not 0)
    "cmfc-no-mvex": ("CNT-7012",),
    # a tenc IV size the decoder rejects leaves the senc's IV size unknown, and 4 is not one it can infer
    "cenc-tenc-iv-size": ("CNT-6001",),
    # without an IV size no record of the senc can be read
    "cenc-iv-size-unknown": ("CNT-6015",),
    # an emsg after the moof is also a moof not followed by its mdat
    "cmff-emsg-after-moof": ("CNT-4004",),
    # the PIFF TrackEncryptionBox next to the CENC tenc is also a PIFF box
    "piff-and-cenc": ("CNT-6010",),
}


# A track whose sample entry carries a `sinf` is encrypted: the walk raises CNT-0040 for it (FR-CNT-008, #1471).
for _mode, (_code, _change) in CODE_MODES.items():
    if isinstance(_change, Frag) and b"sinf" in _change.tw.entry_extra:
        ALSO_EXPECTED[_mode] = (*ALSO_EXPECTED.get(_mode, ()), "CNT-0040")


def code_mode_file(mode: str) -> bytes:
    change = CODE_MODES[mode][1]
    if isinstance(change, Frag):
        return frag_file(change)
    if isinstance(change, Heif):
        return heif_file(change)
    return change if isinstance(change, bytes) else progressive("none", tw=change)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    mode = ap.add_mutually_exclusive_group(required=True)
    for flag in (
        "stco-beyond-eof",
        "stsc-descending",
        "ctts-v0-negative",
        "hvc1-strip-ps",
        "cmfc-two-tracks",
        "msix-no-sidx",
        "avc1-inband-ps",
        "av01-td-in-sample",
        "av01-unsized-obu",
        "missing-stsd",
        "traf-no-tfhd",
        "dup-stts",
        "elst-in-moov",
        "stts-count-overflow",
        "tkhd-padded",
        "samples-overlap",
        "sample-outside-mdat",
        "stsz-count-short",
        "stz2-bad-field-size",
        "stss-out-of-range",
        "sdtp-short",
        "ctts-short",
        "stsz-zero-size",
        "co64-near-max",
    ):
        mode.add_argument(f"--{flag}", action="store_true")
    for flag in CODE_MODES:
        mode.add_argument(f"--{flag}", action="store_true")
    mode.add_argument("--box-size", type=lambda v: int(v, 0), choices=(0, 1, 7, 0xFFFFFFFF))
    mode.add_argument("--truncate", type=int, metavar="N")
    mode.add_argument("--moov-oversize", type=int, metavar="N")
    mode.add_argument("--moov-after-mdat", action="store_true")
    mode.add_argument("--overlap", action="store_true")
    mode.add_argument("--nest", type=int, metavar="N")
    mode.add_argument("--uuid-size7", action="store_true")
    mode.add_argument("--uuid-short", action="store_true")
    mode.add_argument("--nonprintable", action="store_true")
    mode.add_argument("--trailing", type=int, metavar="N")
    ap.add_argument("--in", dest="parent", choices=("moov", "top"), help="parent of the --box-size box")
    ap.add_argument("-o", "--output", type=Path, required=True)
    args = ap.parse_args(argv)
    if args.box_size is not None and args.parent is None:
        ap.error("--box-size needs --in moov or --in top")
    code_mode = next((m for m in CODE_MODES if getattr(args, m.replace("-", "_"))), None)
    if code_mode is not None:
        data = code_mode_file(code_mode)
    elif args.box_size == 7 and args.parent == "moov":
        data = progressive("box-size-7")
    elif any(
        v is not None and v is not False
        for v in (
            args.box_size,
            args.truncate,
            args.moov_oversize,
            args.moov_after_mdat,
            args.overlap,
            args.nest,
            args.uuid_size7,
            args.uuid_short,
            args.nonprintable,
            args.trailing,
        )
    ):
        data = walk_variant(args)
    elif args.cmfc_two_tracks:
        data = fragmented(b"cmfc", 2)
    elif args.msix_no_sidx:
        data = fragmented(b"msix", 1)
    elif args.traf_no_tfhd:
        data = fragmented(b"iso6", 1, no_tfhd=True)
    else:
        flag = next(
            f
            for f in (
                "stco_beyond_eof",
                "stsc_descending",
                "ctts_v0_negative",
                "hvc1_strip_ps",
                "avc1_inband_ps",
                "av01_td_in_sample",
                "av01_unsized_obu",
                "missing_stsd",
                "dup_stts",
                "elst_in_moov",
                "stts_count_overflow",
                "tkhd_padded",
                "samples_overlap",
                "sample_outside_mdat",
                "stsz_count_short",
                "stz2_bad_field_size",
                "stss_out_of_range",
                "sdtp_short",
                "ctts_short",
                "stsz_zero_size",
                "co64_near_max",
            )
            if getattr(args, f)
        )
        data = progressive(flag.replace("_", "-"))
    args.output.write_bytes(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
