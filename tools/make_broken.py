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

Exit 0 ok, 2 usage.
"""

from __future__ import annotations

import argparse
import struct
import sys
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


AV1_SEQUENCE_HEADER = obu(1, bytes.fromhex("000000042a0bffff0f5fe0"))


def sample_entry(hevc: bool, strip_ps: bool, av1: bool = False) -> bytes:
    if av1:
        config = box(b"av1C", bytes([0x81, 0x08, 0x0C, 0x00]), AV1_SEQUENCE_HEADER)
    elif hevc:
        arrays = (
            []
            if strip_ps
            else [bytes([0x80 | (32 + i)]) + struct.pack(">HH", 1, len(n)) + n for i, n in enumerate(HEVC_PS)]
        )
        config = box(
            b"hvcC",
            bytes([1]) + unescape(HEVC_PS[1])[3:15],
            bytes.fromhex("f000fcfdf8f800000f"),
            bytes([len(arrays)]),
            *arrays,
        )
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
    visual += bytes(32) + struct.pack(">Hh", 0x18, -1)
    return box(b"av01" if av1 else b"hvc1" if hevc else b"avc1", visual, config)


def trak(
    track_id: int,
    stbl: list[bytes],
    hevc: bool = False,
    strip_ps: bool = False,
    tkhd_extra: bytes = b"",
    stsd_box: bool = True,
    av1: bool = False,
) -> bytes:
    tkhd = full(
        b"tkhd",
        0,
        3,
        struct.pack(">IIIII", 0, 0, track_id, 0, SAMPLES * 1000 // 30),  # movie timescale 1000: 1 s
        bytes(8),
        struct.pack(">hhhH", 0, 0, 0, 0),
        struct.pack(">9I", 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000),
        struct.pack(">II", W << 16, H << 16),
        tkhd_extra,
    )
    mdhd = full(b"mdhd", 0, 0, struct.pack(">IIIIHH", 0, 0, 30000, SAMPLES * 1000, 0x55C4, 0))
    hdlr = full(b"hdlr", 0, 0, b"\0\0\0\0vide", bytes(12), b"VideoHandler\0")
    dinf = box(b"dinf", full(b"dref", 0, 0, struct.pack(">I", 1), full(b"url ", 0, 1)))
    stsd = full(b"stsd", 0, 0, struct.pack(">I", 1), sample_entry(hevc, strip_ps, av1))
    minf = box(b"minf", full(b"vmhd", 0, 1, bytes(8)), dinf, box(b"stbl", *([stsd] if stsd_box else []), *stbl))
    return box(b"trak", tkhd, box(b"mdia", mdhd, hdlr, minf))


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


def progressive(mode: str, inject: bytes = b"", moov_first: bool = True) -> bytes:
    """The base file with one mutation applied to its sample table or moov.

    ``inject`` is put into ``moov`` between ``mvhd`` and ``trak``; ``moov_first=False`` moves ``moov`` after ``mdat``.
    """
    ftyp = box(b"ftyp", b"isom", struct.pack(">I", 0x200), b"isomiso2avc1mp41")
    chunks = [10, 10, 10]  # samples per chunk
    stts = full(b"stts", 0, 0, struct.pack(">III", 1, SAMPLES, 1000))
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
        stsc = full(b"stsc", 0, 0, struct.pack(">I", 1), struct.pack(">III", 1, 10, 1))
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

    def moov(offsets: list[int]) -> bytes:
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
            )
        )
        return box(b"moov", *body)

    data_start = len(ftyp) + (len(moov([0] * len(chunks))) if moov_first else 0) + 8
    offsets = [data_start + sum(chunks[:i]) * SAMPLE_SIZE for i in range(len(chunks))]
    mdat = box(b"mdat", bytes((i * 7) & 0xFF for i in range(SAMPLES * SAMPLE_SIZE)))
    if mode in ("avc1-inband-ps", "av01-td-in-sample", "av01-unsized-obu"):
        mdat = box(b"mdat", b"".join(sample_bytes(mode, n) for n in range(SAMPLES)))
    if mode == "stco-beyond-eof":
        offsets[-1] = data_start + len(mdat) + 4096
    elif mode == "samples-overlap":
        offsets[1] = offsets[0] + SAMPLE_SIZE
    elif mode == "sample-outside-mdat":
        offsets[0] = len(ftyp) + 8  # inside moov
    return ftyp + moov(offsets) + mdat if moov_first else ftyp + mdat + moov(offsets)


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
    moov = box(b"moov", mvhd(tracks + 1), *(trak(t, empty) for t in range(1, tracks + 1)), box(b"mvex", *trex))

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
    if args.box_size == 7 and args.parent == "moov":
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
