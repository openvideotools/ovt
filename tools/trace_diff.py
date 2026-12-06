#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Syntax-trace normalisers and diff for the ``syntax_trace_golden_*`` tests (chapter 7 §7.7.1, §7.7.3; WI-1.126).

Every trace format is turned into the ``syntax-elements`` family of chapter 14 §14.4.0, a list of
``{unit, name, bit_offset, bit_length, value}`` sorted by ``(unit, bit_offset)``, and two such lists are diffed.

    trace_diff.py normalise --format ovt|ffmpeg|jm --codec h264|h265|av1 [--pictures N] [FILE|-]
    trace_diff.py ovt --codec CODEC [--pictures N] [--golden G [--container]] -- ovt syntax <file> --trace
    trace_diff.py diff [--format-a F] [--format-b F] [--codec CODEC] [--limit N] A B

* ``ovt``: the text of ``ovt syntax --trace`` (chapter 12 §12.2.3.1): ``[ovt] <bit offset> <name> <bits> = <value>``
  lines under ``[ovt] Unit <n>  type <t> ...`` lines. Derived (``->``), ``--`` (byte), diagnostic (``!!``) and
  structure (``----``) lines are not elements. Units are renumbered 0.. in the order they print at least one
  element, which is how the FFmpeg normaliser counts the units CBS decomposes. ``--pictures N`` keeps the units of
  the first N pictures, cut where ``tools/goldens/gen_h26x.py`` cuts the stream the golden was traced from: before the
  parameter sets, SEI and delimiters that precede the first slice of picture N + 1; for AV1, N counts temporal units
  and the cut is before temporal delimiter N + 1, where ``tools/goldens/gen_av1.py`` cuts its IVF file. AV1 offsets
  count from the OBU header in the trace; they are moved to the first OBU payload bit as
  ``tests/oracles/normalize/trace_headers.py`` does (OBU header fields keep negative offsets).
* ``ffmpeg``: the stderr of ``-bsf:v trace_headers`` at ``-loglevel trace``, through the WI-0.555 normaliser
  ``tests/oracles/normalize/trace_headers.py`` (``cbs_name_map.json``, ``trace_headers_ignore.txt``).
* ``jm``: ``trace_dec.txt`` of JM ``ldecod -DTRACE`` (§7.7.3); positions count from after the NAL header byte, so
  8 is added; names go through ``tools/trace_names_jm.json`` and unmapped lines are dropped (JM traces the macroblock
  layer, which §7.7.3 does not compare here).
* ``--golden G`` (``normalise --format ovt`` and ``ovt``): align OVT's elements to the committed golden under the
  §14.4.1 rules and print them under the golden's spelling, so that ``ovt_golden_run``'s exact comparison with ``G``
  reports every difference. Names are compared as base names (subscripts removed, #603) after ``cbs_name_map.json``
  ``rename``; elements named in ``trace_headers_ignore.txt`` are not compared. A byte array of ``trace_names.json``
  (a ``--`` line; the golden holds one element per byte) is compared as one collapsed element on name, first bit and
  total length, its length being the distance to the next line's offset; the bytes themselves stay with the WI-1.572
  driver and are echoed from the golden; a CBS element split in two reads (``..._35bits``) is
  matched against OVT's single element. A golden element OVT does not print gets the value ``"<missing in ovt trace>"``;
  an OVT element the golden lacks is appended under its own name.
* ``--container`` (with ``--golden``, WI-1.126c): the trace is ``ovt syntax <container> --trace``, whose units come
  from the core container mapping (WI-1.131), and the golden was traced from the ``h264_mp4toannexb`` /
  ``hevc_mp4toannexb`` output of the same file. OVT's units are matched to the golden's in order; a golden
  unit the sample entry's record may carry (parameter sets, hvcC SEI) that repeats another golden unit exactly is
  matched by the single OVT copy (#953 item 1) and echoed. There is no demuxer here: the units are the core's.
* AV1 (WI-1.126d): a trace with no temporal delimiter (Matroska or MP4 samples) gets one before every sample, as the
  FFmpeg IVF copy the golden was traced from has; OVT's elements are spelled as CBS traces them, following the WI-1.572
  driver (``core/tests/syntax/golden/av1_golden.cpp``): unary runs folded, ``lr_unit_shift`` as CBS values it,
  ``tx_mode_select`` as CBS's ``tx_mode``; ``zero_bit``, ``trailing_zero_bits`` and ``tile_size_minus_1`` are not
  compared (see ``av1_cbs_spelling``).
* ``diff``: ``A`` and ``B`` are normalised JSON (``.json`` or ``.json.gz``) or, with ``--format-a/-b``, raw traces.
  Exit 0 when identical, 1 when they differ (the first ``--limit`` mismatches, default 20, are printed with both bit
  positions), 2 on usage errors, 3 on unreadable input.

``tools/trace_names.json`` maps OVT trace names to the spec names the goldens use. A bit-position mismatch is a
parser bug and is never mapped away (chapter 7 §7.7.1).
"""

from __future__ import annotations

import argparse
import difflib
import gzip
import json
import re
import subprocess
import sys
from pathlib import Path
from typing import Any, NamedTuple

REPO = Path(__file__).resolve().parents[1]
NORMALIZE = REPO / "tests" / "oracles" / "normalize"
sys.path.insert(0, str(NORMALIZE))
import canon  # noqa: E402

CODECS = ("h264", "h265", "av1")
ALIASES = {"avc": "h264", "hevc": "h265", "264": "h264", "265": "h265"}
FORMATS = ("ovt", "ffmpeg", "jm")
EXIT_DIFF = 1
EXIT_INPUT = canon.EXIT_INPUT

# Units that begin a new access unit before its first slice (gen_h26x.py AU_PREFIX): H.264 6-9, 14, 15;
# HEVC 32-35, 39, 41-44, 48-55.
AU_PREFIX = {
    "h264": {6, 7, 8, 9, 14, 15},
    "h265": {32, 33, 34, 35, 39, 41, 42, 43, 44, *range(48, 56)},
}
# H.264 slice NAL types 1-5, HEVC 0-9 and 16-21 (VCL, not the reserved 10-15).
SLICE_TYPES = {"h264": {1, 2, 3, 4, 5}, "h265": {*range(0, 10), *range(16, 22)}}
AV1_OBU_TEMPORAL_DELIMITER = 2

SUBSCRIPT_RE = re.compile(r"\[\d+\]")
OVT_UNIT_RE = re.compile(r"^\[ovt\] Unit (\d+)\s+type (\d+)\b(?:.*?\boffset 0x([0-9A-Fa-f]+)\s+length (\d+))?")
OVT_DERIVED_RE = re.compile(r"^\[ovt\]\s+\d+\s+->\s(.*)$")
OVT_DERIVED_VALUE_RE = re.compile(r"\b(\w+) = (-?\d+)\b")
OVT_BYTES_RE = re.compile(r"^\[ovt\]\s+(\d+)\s+(\S+)\s+--\s+=\s+\S+")
# A scalar printed without its bits (`ns(n)`, chapter 12 §12.2.3.1 rebuilds no code word for it): `name -- = 281`.
OVT_UNBUILT_SCALAR_RE = re.compile(r"^\[ovt\]\s+\d+\s+\S+\s+--\s+=\s+(-?\d+)(?:\s.*)?$")
OVT_OFFSET_RE = re.compile(r"^\[ovt\]\s+(\d+)\s")
# Chapter 14 §14.4.1 (#663): H.265 extensions chapter 7 §7.3.5 keeps opaque (SYN-H265-0004).
OPAQUE_CODE = "SYN-H265-0004"
NO_OPAQUE_CODE = " (no SYN-H265-0004)"
BYTES_VALUE = "<bytes>"
OVT_ELEMENT_RE = re.compile(r"^\[ovt\]\s+(\d+)\s+(\S+)\s+([01]+)\s+=\s+(-?\d+)(?:\s.*)?$")
JM_UNIT_RE = re.compile(r"^Annex B NALU\b.*\bnal_unit_type (\d+)")
JM_ELEMENT_RE = re.compile(r"^@(\d+)\s+(\S.*?)\s+([01]+)\s+\(\s*(-?\d+)\)\s*$")


class Element(NamedTuple):
    unit: int
    name: str
    bit_offset: int
    bit_length: int
    value: Any

    def key(self) -> tuple[str, int, int, Any]:
        return (self.name, self.bit_offset, self.bit_length, self.value)

    def describe(self) -> str:
        return f"{self.name} @{self.bit_offset} len {self.bit_length} = {self.value}"


def base_name(name: str) -> str:
    return SUBSCRIPT_RE.sub("", name)


def canonical_codec(name: str) -> str:
    return ALIASES.get(name, name)


def load_names(file_name: str) -> dict[str, Any]:
    path = Path(__file__).resolve().parent / file_name
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise canon.NormalizeError(f"cannot read {path}: {exc}") from exc


# ---------------------------------------------------------------------------------------------- OVT trace


class OvtUnit(NamedTuple):
    nal_type: int
    elements: list[tuple[int, str, str, int | None]]  # (offset, name, bits, value) in print order
    offset: int | None = None  # byte offset and length of the unit in the file (the Unit line)
    length: int | None = None
    derived: dict[str, int] = {}  # noqa: RUF012  (NamedTuple default, never mutated) ``-> Name = value`` pairs
    number: int | None = None  # the n of ``Unit <n>``


def parse_ovt(text: str) -> list[OvtUnit]:
    """Split ``ovt syntax --trace`` output into units with their element lines.

    A byte array (``name -- = <hex>`` or ``-- = --``) has no bit string; its length is the distance to the offset of
    the next line of the unit, and it is kept with ``bits`` of that many ``x`` and the value ``None``. A scalar the
    trace prints without bits (``ns(n)``: ``name -- = 281``) gets its length the same way and keeps its value; a name
    of ``trace_names.json`` ``byte_arrays`` or ``opaque_sei`` is always a byte array (its hex may be all digits).
    """
    tables = load_names("trace_names.json")
    byte_names = {n for names in tables["byte_arrays"].values() for n in names}
    byte_names |= {n for names in tables["opaque_sei"].values() for n in names}
    units: list[OvtUnit] = []
    open_bytes: int | None = None  # index in units[-1].elements of a byte array waiting for its end offset
    unit_bits = 0  # 8 x the NAL unit length of the Unit line: the end of a byte array that is the unit's last line

    def close_at_unit_end() -> None:
        if open_bytes is not None and units and unit_bits:
            pos, name, _bits, value = units[-1].elements[open_bytes]
            if unit_bits > pos:
                units[-1].elements[open_bytes] = (
                    pos,
                    name,
                    "x" * (unit_bits - pos),
                    value,
                )

    for raw in text.splitlines():
        u = OVT_UNIT_RE.match(raw)
        if u:
            close_at_unit_end()
            offset = int(u.group(3), 16) if u.group(3) else None
            length = int(u.group(4)) if u.group(4) else None
            units.append(OvtUnit(int(u.group(2)), [], offset, length, {}, int(u.group(1))))
            unit_bits = 8 * length if length else 0
            open_bytes = None
            continue
        if open_bytes is not None and units:
            nxt = OVT_OFFSET_RE.match(raw)
            if nxt:
                pos, name, _bits, value = units[-1].elements[open_bytes]
                if int(nxt.group(1)) > pos:
                    units[-1].elements[open_bytes] = (
                        pos,
                        name,
                        "x" * (int(nxt.group(1)) - pos),
                        value,
                    )
                open_bytes = None
        b = OVT_BYTES_RE.match(raw)
        if b and units:
            scalar = OVT_UNBUILT_SCALAR_RE.match(raw)
            keep = int(scalar.group(1)) if scalar and base_name(b.group(2)) not in byte_names else None
            units[-1].elements.append((int(b.group(1)), b.group(2), "", keep))
            open_bytes = len(units[-1].elements) - 1
            continue
        d = OVT_DERIVED_RE.match(raw)
        if d and units:
            for key, text_value in OVT_DERIVED_VALUE_RE.findall(d.group(1)):
                units[-1].derived.setdefault(key, int(text_value))
            continue
        e = OVT_ELEMENT_RE.match(raw)
        if not e:
            continue  # structure headers and diagnostic (!!) lines
        if not units:
            raise canon.NormalizeError(f"syntax element {e.group(2)!r} before the first Unit line")
        units[-1].elements.append((int(e.group(1)), e.group(2), e.group(3), int(e.group(4))))
    close_at_unit_end()
    return units


def element_value(unit: OvtUnit, name: str) -> int | None:
    for _pos, element, _bits, value in unit.elements:
        if element == name:
            return value
    return None


def nal_type_of(codec: str, unit: OvtUnit) -> int:
    value = element_value(unit, "obu_type" if codec == "av1" else "nal_unit_type")
    return unit.nal_type if value is None else value


def starts_picture(codec: str, unit: OvtUnit) -> bool:
    """True when the unit is the first slice (segment) of a picture."""
    if nal_type_of(codec, unit) not in SLICE_TYPES.get(codec, ()):
        return False
    if codec == "h264":
        return element_value(unit, "first_mb_in_slice") == 0
    return element_value(unit, "first_slice_segment_in_pic_flag") == 1


def cut_temporal_units(units: list[OvtUnit], count: int) -> list[OvtUnit]:
    """AV1: the units before temporal delimiter ``count + 1``, as gen_av1.py keeps the first ``count`` IVF frames."""
    seen = 0
    for i, unit in enumerate(units):
        if nal_type_of("av1", unit) == AV1_OBU_TEMPORAL_DELIMITER:
            seen += 1
            if seen == count + 1:
                return units[:i]
    return units


def cut_pictures(codec: str, units: list[OvtUnit], pictures: int) -> list[OvtUnit]:
    """The units before the access unit of picture ``pictures + 1`` (gen_h26x.py ``truncate``); AV1 counts temporal
    units instead (``av1-index.json`` ``temporal_units``)."""
    if codec == "av1" and pictures > 0:
        return cut_temporal_units(units, pictures)
    if codec not in AU_PREFIX or pictures <= 0:
        return units
    count = 0
    for i, unit in enumerate(units):
        if not starts_picture(codec, unit):
            continue
        count += 1
        if count == pictures + 1:
            j = i
            while j > 0 and nal_type_of(codec, units[j - 1]) in AU_PREFIX[codec]:
                j -= 1
            return units[:j]
    return units


def av1_payload_start(unit: OvtUnit) -> int:
    """Bit position of the first OBU payload bit: after the OBU header and, if present, ``obu_size``."""
    fields = {name: (pos, bits, value) for pos, name, bits, value in unit.elements}
    if "obu_extension_flag" not in fields:
        raise canon.NormalizeError("AV1 unit without obu_extension_flag")
    start = 8 * (1 + (fields["obu_extension_flag"][2] or 0))
    if fields.get("obu_has_size_field", (0, "", 0))[2] and "obu_size" in fields:
        pos, bits, _ = fields["obu_size"]
        start = pos + len(bits)
    return start


# SPEC-ASSUMPTION(#990): chapter 14 §14.4.1 does not spell out the AV1 rules below; they follow the WI-1.572 driver.
# AV1 rules of the WI-1.572 driver (core/tests/syntax/golden/av1_golden.cpp av1_ignored_names, av1_adapt_golden,
# av1_adapt_ovt), applied here in the golden's (CBS) spelling because ovt_golden_run compares with the golden as
# committed: CBS byte_alignment() bits (zero_bit) and OVT's trailing_zero_bits / tile_size_minus_1 are not compared.
AV1_NOT_COMPARED = {"zero_bit", "trailing_zero_bits", "tile_size_minus_1"}
AV1_TEMPORAL_DELIMITER = [  # obu_header() of a temporal delimiter with obu_size = 0 (bytes 12 00)
    (0, "obu_forbidden_bit", "0", 0),
    (1, "obu_type", "0010", AV1_OBU_TEMPORAL_DELIMITER),
    (5, "obu_extension_flag", "0", 0),
    (6, "obu_has_size_field", "1", 1),
    (7, "obu_reserved_1bit", "0", 0),
    (8, "obu_size", "00000000", 0),
]


def av1_add_temporal_delimiters(units: list[OvtUnit], samples: dict[int, int] | None = None) -> list[OvtUnit]:
    """A temporal delimiter before every container sample when the trace has none.

    Matroska and MP4 samples carry no temporal delimiter; ``gen_av1.py`` copies them to IVF with FFmpeg, which inserts
    one per packet, and the WI-1.572 driver does the same (``container_units``). ``samples`` maps a unit's ``Unit <n>``
    to its ``sample_index`` (``ovt syntax --list --json``, see ``cmd_ovt``); a sample starts where that changes. Without
    it, a sample starts where a unit does not follow the previous one in the file (Matroska block headers sit between
    samples; MP4 samples can be back to back in ``mdat``, so MP4 needs ``samples``).
    """
    if any(nal_type_of("av1", u) == AV1_OBU_TEMPORAL_DELIMITER for u in units):
        return units
    if samples is not None and all(u.number in samples for u in units):

        def new_sample(previous: OvtUnit, unit: OvtUnit) -> bool:
            return samples[unit.number] != samples[previous.number]  # type: ignore[index]

    elif all(u.offset is not None and u.length is not None for u in units):

        def new_sample(previous: OvtUnit, unit: OvtUnit) -> bool:
            return previous.offset + previous.length != unit.offset  # type: ignore[operator]

    else:
        return units  # neither sample indices nor file positions: the samples cannot be told apart
    out: list[OvtUnit] = []
    previous: OvtUnit | None = None
    for unit in units:
        if previous is None or new_sample(previous, unit):
            out.append(OvtUnit(AV1_OBU_TEMPORAL_DELIMITER, list(AV1_TEMPORAL_DELIMITER)))
        out.append(unit)
        previous = unit
    return out


def leb128_length(value: int) -> int:
    """Bytes of the shortest leb128() code of ``value`` (AV1 §4.10.5)."""
    n = 1
    while value >= 0x80:
        value >>= 7
        n += 1
    return n


# SPEC-ASSUMPTION(#1017): chapter 14 §14.4.1 does not say how an OBU without obu_size is compared.
def av1_with_size_fields(units: list[OvtUnit]) -> list[OvtUnit]:
    """Every OBU as it is with ``obu_has_size_field = 1`` and a shortest ``obu_size``.

    Annex B OBUs (and the last OBU of a sample, which may omit it) carry no ``obu_size``; the IVF copy that
    ``gen_av1.py`` traces has one on every OBU, as the WI-1.572 driver's ``reframe_annexb_obu`` writes it. The payload
    moves back by the size field and keeps its bits; ``obu_size`` is the unit length minus the header.
    """
    out: list[OvtUnit] = []
    for unit in units:
        fields = {name: (pos, value) for pos, name, _bits, value in unit.elements}
        has_size = fields.get("obu_has_size_field", (0, None))[1]
        ext = fields.get("obu_extension_flag", (0, None))[1]
        if has_size != 0 or ext is None or unit.length is None:
            out.append(unit)
            continue
        header_bits = 8 * (1 + ext)
        payload = unit.length - header_bits // 8
        size_bits = 8 * leb128_length(payload)
        elements: list[tuple[int, str, str, int | None]] = []
        for pos, name, bits, value in unit.elements:
            if name == "obu_has_size_field":
                elements.append((pos, name, "1", 1))
            elif pos >= header_bits:
                elements.append((pos + size_bits, name, bits, value))
            else:
                elements.append((pos, name, bits, value))
        at = (
            next(i for i, e in enumerate(elements) if e[0] >= header_bits)
            if any(e[0] >= header_bits for e in elements)
            else len(elements)
        )
        elements.insert(at, (header_bits, "obu_size", "x" * size_bits, payload))
        out.append(unit._replace(elements=elements))
    return out


def av1_cbs_spelling(units: list[OvtUnit]) -> list[OvtUnit]:
    """OVT's AV1 elements as CBS traces them (the inverse of the WI-1.572 driver's golden/OVT adaptation).

    * a unary run of ``increment_tile_{cols,rows}_log2`` bits is one element ``tile_{cols,rows}_log2`` whose value is
      the derived ``TileColsLog2`` / ``TileRowsLog2``; a run of ``subexp_more_bits`` is one element valued by its
      1 bits; a run ends after its first 0 bit;
    * ``lr_unit_shift`` followed by ``lr_unit_extra_shift`` is one element valued by their sum, otherwise the shift + 1
      when ``use_128x128_superblock`` is 1;
    * ``tx_mode_select`` is CBS's one-bit ``tx_mode``, valued ``tx_mode_select + 1`` (TX_MODE_LARGEST 1, SELECT 2).
    """
    use_128 = 0
    out: list[OvtUnit] = []
    for unit in units:
        el = unit.elements
        kept: list[tuple[int, str, str, int | None]] = []
        i = 0
        while i < len(el):
            pos, name, bits, value = el[i]
            base = base_name(name)
            if base == "use_128x128_superblock" and value is not None:
                use_128 = value
            if base in ("increment_tile_cols_log2", "increment_tile_rows_log2", "subexp_more_bits"):
                ones = value or 0
                while (
                    i + 1 < len(el)
                    and el[i + 1][1] == name
                    and el[i + 1][0] == pos + len(bits)
                    and el[i][3]  # the run ends after its first 0 bit
                ):
                    i += 1
                    bits += el[i][2]
                    ones += el[i][3] or 0
                if base == "subexp_more_bits":
                    kept.append((pos, name, bits, ones))
                else:
                    cbs = base[len("increment_") :]
                    derived = "TileColsLog2" if cbs == "tile_cols_log2" else "TileRowsLog2"
                    kept.append((pos, cbs, bits, unit.derived.get(derived, ones)))
            elif base == "lr_unit_shift" and value is not None:
                nxt = el[i + 1] if i + 1 < len(el) else None
                if nxt and base_name(nxt[1]) == "lr_unit_extra_shift" and nxt[0] == pos + len(bits):
                    kept.append((pos, name, bits + nxt[2], value + (nxt[3] or 0)))
                    i += 1
                else:
                    kept.append((pos, name, bits, value + 1 if use_128 else value))
            elif base == "tx_mode_select" and value is not None:
                kept.append((pos, "tx_mode", bits, value + 1))
            else:
                kept.append(el[i])
            i += 1
        out.append(unit._replace(elements=kept))
    return out


def merge_byte_elements(elements: list[Element], arrays: set[str]) -> list[Element]:
    """One element per byte array: ovt prints ``name[0]``, ``name[1]`` as separate lines when it reads them one by one."""
    out: list[Element] = []
    for e in elements:
        last = out[-1] if out else None
        if (
            last
            and base_name(e.name) in arrays
            and (last.unit, base_name(last.name), subscript_prefix(last.name))
            == (e.unit, base_name(e.name), subscript_prefix(e.name))
            and last.bit_offset + last.bit_length == e.bit_offset
        ):
            out[-1] = last._replace(bit_length=last.bit_length + e.bit_length)
        else:
            out.append(e)
    return out


def respell_byte_arrays(elements: list[Element], arrays: set[str]) -> list[Element]:
    """ovt indexes ``picture_md5[payload][component]``; the CBS goldens spell ``picture_md5[component][byte]``."""
    out: list[Element] = []
    for e in elements:
        subs = SUBSCRIPT_RE.findall(e.name)
        if base_name(e.name) in arrays and len(subs) == 2:
            e = e._replace(name=f"{base_name(e.name)}{subs[1]}[0]")
        out.append(e)
    return out


def normalise_ovt(text: str, codec: str, pictures: int = 0, samples: dict[int, int] | None = None) -> list[Element]:
    tables = load_names("trace_names.json")
    names = tables["ovt"].get(codec, {})
    names = {**names, **dict.fromkeys(tables["opaque_sei"].get(codec, []), "payload_byte")}
    extensions = tables["opaque_extensions"].get(codec, {})
    names = {**names, **dict.fromkeys(extensions.get("bits", []), "extension_data")}
    coverage = set(extensions.get("coverage", []))
    ignore = canon.load_list("trace_headers_ignore.txt") | (AV1_NOT_COMPARED if codec == "av1" else set())
    arrays = set(tables["byte_arrays"].get(codec, [])) | coverage
    flagged = [OPAQUE_CODE in block for block in re.split(r"(?m)^(?=\[ovt\] Unit \d)", text)[1:]]
    units = [
        u._replace(
            elements=[
                x
                for x in u.elements
                if x[3] is not None or (names.get(base_name(x[1]), base_name(x[1])) in arrays and x[2])
            ],
        )
        for u in parse_ovt(text)
    ]
    # A coverage-only node must come with SYN-H265-0004 in its unit; one without it keeps a name nothing matches.
    units = [
        u._replace(
            elements=[
                (pos, n + NO_OPAQUE_CODE, bits, v) if base_name(n) in coverage and not flag else (pos, n, bits, v)
                for pos, n, bits, v in u.elements
            ]
        )
        for u, flag in zip(units, flagged + [False] * (len(units) - len(flagged)))
    ]
    if codec == "av1":
        units = av1_add_temporal_delimiters(av1_with_size_fields(units), samples)
    if pictures:
        units = cut_pictures(codec, units, pictures)
    if codec == "av1":
        units = av1_cbs_spelling(units)
    out: list[Element] = []
    index = 0
    for unit in units:
        shift = av1_payload_start(unit) if codec == "av1" and unit.elements else 0
        kept = [
            Element(
                index,
                names.get(base_name(n), base_name(n)) + n[len(base_name(n)) :],
                pos - shift,
                len(bits),
                BYTES_VALUE if value is None else value,
            )
            for pos, n, bits, value in unit.elements
            if base_name(n) not in ignore
        ]
        if unit.elements:
            index += 1
            out.extend(kept)
    return merge_byte_elements(respell_byte_arrays(sort_elements(out), arrays), arrays)


# ------------------------------------------------------------------------------------------------ golden alignment

MISSING = "<missing in ovt trace>"
# Parameter sets, and the units an avcC / hvcC record may carry (ISO/IEC 14496-15: SPS, PPS, SPS extension; VPS,
# SPS, PPS, prefix and suffix SEI), which the *_mp4toannexb filters copy before IDR/IRAP pictures (WI-1.126c, #953).
PARAMETER_SETS = {"h264": {7, 8}, "h265": {32, 33, 34}}
RECORD_UNITS = {"h264": {7, 8, 13}, "h265": {32, 33, 34, 39, 40}}


# Spec ruling (chapter 7, #908): byte arrays compare as one collapsed element on name, first bit and total length.


def canonical_name(name: str, rename: dict[str, str]) -> str:
    base = base_name(name)
    return rename.get(base, base)


def subscript_prefix(name: str) -> str:
    """All subscripts but the last: ``picture_md5[1][4]`` -> ``[1]``."""
    return "".join(SUBSCRIPT_RE.findall(name)[:-1])


def collapse_byte_arrays(golden: list[Element], arrays: set[str]) -> list[list[Element]]:
    """Golden elements in groups: a run of contiguous elements of one byte-array name is one group, others stand alone."""
    groups: list[list[Element]] = []
    for g in golden:
        last = groups[-1] if groups else None
        if (
            last
            and base_name(g.name) in arrays
            and last[-1].unit == g.unit
            and base_name(last[-1].name) == base_name(g.name)
            and subscript_prefix(last[-1].name) == subscript_prefix(g.name)
            and last[-1].bit_offset + last[-1].bit_length == g.bit_offset
        ):
            last.append(g)
        else:
            groups.append([g])
    return groups


def project_onto_golden(ovt: list[Element], golden: list[Element], codec: str) -> list[Element]:
    """OVT's elements in the golden's spelling (see the module docstring, ``--golden``)."""
    cbs = {
        **canon.load_map("cbs_name_map")["rename"].get(codec, {}),
        **load_names("trace_names.json")["cbs"].get(codec, {}),
    }
    skip = canon.load_list("trace_headers_ignore.txt") | (AV1_NOT_COMPARED if codec == "av1" else set())
    arrays = set(load_names("trace_names.json")["byte_arrays"].get(codec, []))
    coverage = set(load_names("trace_names.json")["opaque_extensions"].get(codec, {}).get("coverage", []))

    def key(e: Element) -> str:
        return canonical_name(e.name, cbs)

    by_unit: dict[int, list[Element]] = {}
    for e in ovt:
        if base_name(e.name) not in skip and key(e) not in skip:
            by_unit.setdefault(e.unit, []).append(e)
    used: set[tuple[int, int, str]] = set()
    out: list[Element] = []
    golden_by_unit: dict[int, list[Element]] = {}
    for e in golden:
        golden_by_unit.setdefault(e.unit, []).append(e)
    # Coverage-only spans (§14.4.1, #663): the golden elements inside OVT's opaque node are echoed, not compared.
    spans = [o for o in ovt if base_name(o.name) in coverage]

    def covering(g: Element) -> Element | None:
        return next(
            (
                o
                for o in spans
                if o.unit == g.unit
                and o.bit_offset <= g.bit_offset
                and g.bit_offset + g.bit_length <= o.bit_offset + o.bit_length
            ),
            None,
        )

    def last_in_unit(g: Element) -> bool:
        return all(x.bit_offset < g.bit_offset or x is g for x in golden_by_unit.get(g.unit, []))

    # SPEC-ASSUMPTION(#992): at trace level an opaque extension is compared on start and length (item 2).
    def length_ok(hit: Element, group: list[Element], total: int) -> bool:
        """Equal lengths; an opaque extension (``extension_data``) that ends both units may be longer: OVT's node
        also holds the ``rbsp_trailing_bits()`` that trace_headers does not print, and the trace gives no RBSP end
        but the NAL unit length. The WI-1.572 driver compares its bits up to the rbsp_stop_one_bit (#663)."""
        if hit.bit_length == total:
            return True
        return base_name(group[0].name) == "extension_data" and last_in_unit(group[-1]) and hit.bit_length > total

    def split_read(hit: Element) -> bool:
        """True when the golden's elements of this name inside ``hit`` tile it exactly (a CBS read split in two)."""
        parts = sorted(
            (
                x
                for x in golden_by_unit.get(hit.unit, [])
                if key(x) == key(hit) and hit.bit_offset <= x.bit_offset < hit.bit_offset + hit.bit_length
            ),
            key=lambda x: x.bit_offset,
        )
        position = hit.bit_offset
        for x in parts:
            if x.bit_offset != position:
                return False
            position += x.bit_length
        return position == hit.bit_offset + hit.bit_length

    for group in collapse_byte_arrays(golden, arrays):
        g = group[0]
        if base_name(g.name) in skip or key(g) in skip:
            out.extend(group)
            continue
        span = covering(g)
        if span is not None:
            if g.bit_offset == span.bit_offset:  # the node starts at a golden element
                used.add((span.unit, span.bit_offset, span.name))
            out.extend(group)
            continue
        if base_name(g.name) in arrays:  # one collapsed element: name, first bit and total length (values: WI-1.572)
            total = sum(x.bit_length for x in group)
            hit = next(
                (o for o in by_unit.get(g.unit, []) if key(o) == key(g) and o.bit_offset == g.bit_offset),
                None,
            )
            if hit is not None:
                used.add((hit.unit, hit.bit_offset, hit.name))
            ok = hit is not None and length_ok(hit, group, total)
            out.extend(
                group
                if ok
                else [
                    Element(g.unit, g.name, g.bit_offset, g.bit_length, MISSING),
                    *group[1:],
                ]
            )
            continue
        want = key(g)
        hit = next(
            (
                o
                for o in by_unit.get(g.unit, [])
                if key(o) == want
                and o.bit_offset <= g.bit_offset
                and o.bit_offset + o.bit_length >= g.bit_offset + g.bit_length
            ),
            None,
        )
        if hit is None:
            out.append(Element(g.unit, g.name, g.bit_offset, g.bit_length, MISSING))
            continue
        used.add((hit.unit, hit.bit_offset, hit.name))
        if (hit.bit_offset, hit.bit_length) == (g.bit_offset, g.bit_length) or not (
            isinstance(hit.value, int) and split_read(hit)
        ):
            out.append(Element(g.unit, g.name, hit.bit_offset, hit.bit_length, hit.value))
        else:  # one OVT read of a CBS read that was split in two (more than 32 bits)
            shift = hit.bit_offset + hit.bit_length - (g.bit_offset + g.bit_length)
            value = (hit.value >> shift) & ((1 << g.bit_length) - 1)
            out.append(Element(g.unit, g.name, g.bit_offset, g.bit_length, value))
    for unit, elements in by_unit.items():
        out.extend(o for o in elements if (unit, o.bit_offset, o.name) not in used)
    return sort_elements(out)


def units_of(elements: list[Element]) -> dict[int, list[Element]]:
    out: dict[int, list[Element]] = {}
    for e in elements:
        out.setdefault(e.unit, []).append(e)
    return out


def unit_nal_type(elements: list[Element]) -> int | None:
    return next((e.value for e in elements if e.name == "nal_unit_type"), None)


def unit_signature(elements: list[Element]) -> tuple[tuple[str, int, int, Any], ...]:
    return tuple((base_name(e.name), e.bit_offset, e.bit_length, e.value) for e in elements)


# SPEC-ASSUMPTION(#992): parameter-set order inside one access-unit prefix is not compared (item 1).
def prefix_sets_first(units: dict[int, list[Element]], codec: str) -> list[int]:
    """Unit ids in order, the parameter sets of each run of non-VCL units moved (stably) to the front of the run.

    ``h264_mp4toannexb`` puts the ``avcC`` sets right before the IDR slice, after the SEI of the same sample, while
    WI-1.131 feeds them before the sample; only the unit order inside one access-unit prefix differs.
    """
    out: list[int] = []
    run: list[int] = []
    sets = PARAMETER_SETS.get(codec, set())
    for u in sorted(units):
        nal_type = unit_nal_type(units[u])
        run.append(u)
        if nal_type in SLICE_TYPES.get(codec, set()):
            out += sorted(run, key=lambda x: unit_nal_type(units[x]) not in sets)
            run = []
    return out + sorted(run, key=lambda x: unit_nal_type(units[x]) not in sets)


def match_container_units(ovt: list[Element], golden: list[Element], codec: str) -> tuple[dict[int, int], set[int]]:
    """Map the units of ``ovt syntax <container> --trace`` onto the units of a golden traced from filter output.

    The golden was traced from ``h264_mp4toannexb``/``hevc_mp4toannexb`` output, which copies the sample entry's
    parameter sets (all hvcC arrays, SEI included) before IDR/IRAP pictures; WI-1.131 feeds them once (#953 item 1).
    A golden unit of a type the record may carry (``RECORD_UNITS``) that is an exact copy (names, positions, lengths
    and values) of another golden unit may stay unmatched: it is a repeated copy, matched by the single OVT copy,
    provided an identical golden unit is matched to an OVT unit. Every other unit is matched in order and must have
    the same ``nal_unit_type``; inside one run of non-VCL units the parameter sets are compared first
    (``prefix_sets_first``). Returns ``(ovt unit -> golden unit, repeated golden units)``; when no such alignment
    exists, OVT unit ``k`` maps to golden unit ``k`` so the diff shows where the sequences part.
    """
    g_units, o_units = units_of(golden), units_of(ovt)
    identity: tuple[dict[int, int], set[int]] = ({u: u for u in o_units}, set())
    g_ids, o_ids = prefix_sets_first(g_units, codec), prefix_sets_first(o_units, codec)
    g_types = [unit_nal_type(g_units[u]) for u in g_ids]
    o_types = [unit_nal_type(o_units[u]) for u in o_ids]
    signatures = [unit_signature(g_units[u]) for u in g_ids]
    copies: dict[tuple[tuple[str, int, int, Any], ...], int] = {}
    for sig in signatures:
        copies[sig] = copies.get(sig, 0) + 1
    repeatable = [t in RECORD_UNITS.get(codec, set()) and copies[s] > 1 for t, s in zip(g_types, signatures)]
    n, m = len(g_ids), len(o_ids)
    # reach[i][j]: golden units i.. and OVT units j.. align (every OVT unit matched, golden units matched or repeats)
    reach = [[False] * (m + 1) for _ in range(n + 1)]
    reach[n][m] = True
    for i in range(n - 1, -1, -1):
        for j in range(m, -1, -1):
            matched = j < m and g_types[i] is not None and g_types[i] == o_types[j] and reach[i + 1][j + 1]
            reach[i][j] = matched or (repeatable[i] and reach[i + 1][j])
    if not reach[0][0]:
        return identity
    mapping: dict[int, int] = {}
    repeats: set[int] = set()
    i = j = 0
    while i < n:
        if j < m and g_types[i] == o_types[j] and reach[i + 1][j + 1]:
            mapping[o_ids[j]] = g_ids[i]
            j += 1
        else:
            repeats.add(g_ids[i])
        i += 1
    matched_signatures = {signatures[k] for k in range(n) if g_ids[k] not in repeats}
    if any(signatures[k] not in matched_signatures for k in range(n) if g_ids[k] in repeats):
        return identity
    return mapping, repeats


# --------------------------------------------------------------------------------------------- other formats


def normalise_ffmpeg(text: str, codec: str) -> list[Element]:
    """FFmpeg ``trace_headers`` through the WI-0.555 normaliser (names via ``cbs_name_map.json``)."""
    import trace_headers  # noqa: PLC0415  (tests/oracles/normalize, on sys.path above)

    args = argparse.Namespace(codec=codec, include_extradata=False, epb_offsets=None, input="-")
    saved = canon.read_text
    canon.read_text = lambda _path: text  # type: ignore[assignment]
    try:
        raw = trace_headers.convert(args)
    finally:
        canon.read_text = saved  # type: ignore[assignment]
    return sort_elements([Element(e["unit"], e["name"], e["bit_offset"], e["bit_length"], e["value"]) for e in raw])


def normalise_jm(text: str, codec: str) -> list[Element]:
    """JM ``trace_dec.txt`` (H.264 only): one unit per ``Annex B NALU`` line; positions + 8 (§7.7.3)."""
    if codec != "h264":
        raise canon.NormalizeError("JM traces H.264 only")
    mapping: dict[str, str] = load_names("trace_names_jm.json")["names"]
    out: list[Element] = []
    unit = -1
    for raw in text.splitlines():
        if JM_UNIT_RE.match(raw):
            unit += 1
            continue
        e = JM_ELEMENT_RE.match(raw)
        if not e:
            continue
        label = e.group(2).strip()
        spec = mapping.get(label)
        if spec is None:
            continue
        if unit < 0:
            raise canon.NormalizeError(f"JM element {label!r} before the first NALU line")
        out.append(Element(unit, spec, int(e.group(1)) + 8, len(e.group(3)), int(e.group(4))))
    return sort_elements(out)


def sort_elements(elements: list[Element]) -> list[Element]:
    return sorted(elements, key=lambda e: (e.unit, e.bit_offset))  # stable: print order breaks ties


def normalise(fmt: str, text: str, codec: str, pictures: int = 0) -> list[Element]:
    if fmt == "ovt":
        return normalise_ovt(text, codec, pictures)
    if fmt == "ffmpeg":
        return normalise_ffmpeg(text, codec)
    if fmt == "jm":
        return normalise_jm(text, codec)
    raise canon.NormalizeError(f"unknown trace format {fmt!r}")


def to_document(elements: list[Element]) -> list[dict[str, Any]]:
    return [
        {
            "unit": e.unit,
            "name": e.name,
            "bit_offset": e.bit_offset,
            "bit_length": e.bit_length,
            "value": e.value,
        }
        for e in elements
    ]


def from_document(doc: Any) -> list[Element]:
    errors = canon.validate(doc, "syntax-elements")
    if errors:
        raise canon.NormalizeError("not a syntax-elements document: " + "; ".join(errors[:3]))
    return [Element(e["unit"], e["name"], e["bit_offset"], e["bit_length"], e["value"]) for e in doc]


# ------------------------------------------------------------------------------------------------------ diff


def diff_elements(a: list[Element], b: list[Element]) -> list[str]:
    """Human-readable mismatches between two element lists, per unit, in unit order."""
    problems: list[str] = []
    units = sorted({e.unit for e in a} | {e.unit for e in b})
    for unit in units:
        ua = [e for e in a if e.unit == unit]
        ub = [e for e in b if e.unit == unit]
        matcher = difflib.SequenceMatcher(None, [e.key() for e in ua], [e.key() for e in ub], autojunk=False)
        for tag, i1, i2, j1, j2 in matcher.get_opcodes():
            if tag == "equal":
                continue
            left, right = ua[i1:i2], ub[j1:j2]
            for k in range(max(len(left), len(right))):
                x = left[k] if k < len(left) else None
                y = right[k] if k < len(right) else None
                problems.append(describe_mismatch(unit, x, y))
    return problems


def describe_mismatch(unit: int, x: Element | None, y: Element | None) -> str:
    if x is None and y is not None:
        return f"unit {unit}: only in B: {y.describe()}"
    if y is None and x is not None:
        return f"unit {unit}: only in A: {x.describe()}"
    assert x is not None
    assert y is not None
    if x.name == y.name:
        parts = []
        if x.bit_offset != y.bit_offset:
            parts.append(f"bit_offset {x.bit_offset} (A) vs {y.bit_offset} (B)")
        if x.bit_length != y.bit_length:
            parts.append(f"bit_length {x.bit_length} (A) vs {y.bit_length} (B)")
        if x.value != y.value:
            parts.append(f"value {x.value} (A) vs {y.value} (B)")
        return f"unit {unit}: {x.name}: " + ", ".join(parts)
    return f"unit {unit}: A has {x.describe()}, B has {y.describe()}"


# ------------------------------------------------------------------------------------------------------ CLI


def read_input(path: str) -> str:
    if path == "-":
        return sys.stdin.read()
    p = Path(path)
    try:
        if p.name.endswith(".gz"):
            return gzip.decompress(p.read_bytes()).decode("utf-8")
        return p.read_text(encoding="utf-8")
    except (OSError, ValueError) as exc:
        raise canon.NormalizeError(f"cannot read {path}: {exc}") from exc


def load_side(path: str, fmt: str | None, codec: str, pictures: int) -> list[Element]:
    text = read_input(path)
    if fmt is None:
        try:
            return from_document(json.loads(text))
        except ValueError as exc:
            raise canon.NormalizeError(f"{path}: not JSON ({exc}); give --format-a/--format-b for a raw trace") from exc
    return normalise(fmt, text, codec, pictures)


class MismatchError(Exception):
    """The aligned trace differs from the golden; the report is already on stderr (exit 1)."""


def align(
    elements: list[Element],
    golden_path: str | None,
    codec: str,
    container: bool = False,
) -> list[Element]:
    if not golden_path:
        return elements
    golden = load_side(golden_path, None, codec, 0)
    if container:
        mapping, repeats = match_container_units(elements, golden, codec)
        renumbered = [e._replace(unit=mapping.get(e.unit, e.unit)) for e in elements]
        kept = [g for g in golden if g.unit not in repeats]
        projected = sort_elements(
            project_onto_golden(renumbered, kept, codec) + [g for g in golden if g.unit in repeats]
        )
    else:
        projected = project_onto_golden(elements, golden, codec)
    problems = diff_elements(golden, projected)
    if problems:  # ovt_golden_run prints the whole JSON diff; this is the part a person reads first
        print(
            f"trace_diff: {len(problems)} mismatch(es), golden (A) vs ovt trace (B); first 20:",
            file=sys.stderr,
        )
        for line in problems[:20]:
            print(f"  {line}", file=sys.stderr)
        raise MismatchError
    return projected


def emit(elements: list[Element], output: str | None) -> None:
    doc = to_document(elements)
    errors = canon.validate(doc, "syntax-elements")
    if errors:
        raise canon.NormalizeError("output does not match the syntax-elements schema: " + "; ".join(errors[:3]))
    text = canon.dumps(doc)
    if output:
        Path(output).write_text(text, encoding="utf-8")
    else:
        sys.stdout.write(text)


def cmd_normalise(args: argparse.Namespace) -> int:
    elements = normalise(args.format, read_input(args.input), args.codec, args.pictures)
    emit(align(elements, args.golden, args.codec, args.container), args.output)
    return 0


def av1_sample_indices(command: list[str]) -> dict[int, int] | None:
    """``Unit <n>`` -> ``sample_index``: the same ``ovt syntax`` run with ``--list --json`` (None when unavailable)."""
    if "--trace" not in command:
        return None
    listing = [*(a for a in command if a != "--trace"), "--list", "--json"]
    try:
        proc = subprocess.run(listing, capture_output=True, text=True, check=False)  # noqa: S603
        units = json.loads(proc.stdout)["result"]["units"] if proc.returncode == 0 else None
    except (OSError, ValueError, KeyError, TypeError):
        return None
    if not isinstance(units, list):
        return None
    out = {u["index"]: u["sample_index"] for u in units if isinstance(u, dict) and "sample_index" in u}
    return out if out and min(out.values()) >= 0 else None


def cmd_ovt(args: argparse.Namespace) -> int:
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        print(
            "error: give the `ovt syntax <file> --trace` command after --",
            file=sys.stderr,
        )
        return 2
    try:
        proc = subprocess.run(command, capture_output=True, text=True, check=False)  # noqa: S603
    except OSError as exc:
        raise canon.NormalizeError(f"cannot run {command[0]}: {exc}") from exc
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr)
        raise canon.NormalizeError(f"{command[0]} exited with {proc.returncode}")
    samples = av1_sample_indices(command) if args.codec == "av1" else None
    emit(
        align(
            normalise_ovt(proc.stdout, args.codec, args.pictures, samples),
            args.golden,
            args.codec,
            args.container,
        ),
        args.output,
    )
    return 0


def cmd_diff(args: argparse.Namespace) -> int:
    a = load_side(args.a, args.format_a, args.codec, args.pictures)
    b = load_side(args.b, args.format_b, args.codec, args.pictures)
    problems = diff_elements(a, b)
    if not problems:
        return 0
    print(f"{len(problems)} mismatch(es) between A={args.a} and B={args.b}; first {min(args.limit, len(problems))}:")
    for line in problems[: args.limit]:
        print(f"  {line}")
    return EXIT_DIFF


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command_name", required=True)

    def common(p: argparse.ArgumentParser) -> None:
        p.add_argument(
            "--codec",
            required=True,
            choices=sorted(CODECS + tuple(ALIASES)),
            type=canonical_codec,
        )
        p.add_argument(
            "--pictures",
            type=int,
            default=0,
            help="ovt format: keep the units of the first N pictures (AV1: N temporal units)",
        )
        p.add_argument(
            "--golden",
            help="ovt format: align to this golden (.json or .json.gz), see the module docstring",
        )
        p.add_argument(
            "--container",
            action="store_true",
            help="with --golden: the input is a container and the golden was traced from *_mp4toannexb output",
        )

    n = sub.add_parser("normalise", help="convert one trace to the syntax-elements JSON")
    common(n)
    n.add_argument("--format", required=True, choices=FORMATS)
    n.add_argument("-o", "--output")
    n.add_argument("input", nargs="?", default="-")
    n.set_defaults(func=cmd_normalise)

    o = sub.add_parser("ovt", help="run `ovt syntax <file> --trace` and print its syntax-elements JSON")
    common(o)
    o.add_argument("-o", "--output")
    o.add_argument("command", nargs=argparse.REMAINDER)
    o.set_defaults(func=cmd_ovt)

    d = sub.add_parser("diff", help="diff two normalised traces")
    common(d)
    d.add_argument("--format-a", choices=FORMATS)
    d.add_argument("--format-b", choices=FORMATS)
    d.add_argument("--limit", type=int, default=20)
    d.add_argument("a")
    d.add_argument("b")
    d.set_defaults(func=cmd_diff)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        return int(args.func(args))
    except MismatchError:
        return EXIT_DIFF
    except canon.NormalizeError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return EXIT_INPUT


if __name__ == "__main__":
    sys.exit(main())
