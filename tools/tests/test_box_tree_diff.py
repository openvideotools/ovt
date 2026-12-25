# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/box_tree_diff.py, the ovt probe side of the golden_isobmff_* tests (WI-1.571)."""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path
from typing import Any

import pytest

REPO = Path(__file__).resolve().parents[2]
TOOL = REPO / "tools" / "box_tree_diff.py"
sys.path.insert(0, str(REPO / "tools"))

import box_tree_diff as btd  # noqa: E402


def leaf(name: str, kind: str, **values: Any) -> dict[str, Any]:
    return {"name": name, "kind": kind, **values}


def node(
    fourcc: str, offset: int, length: int, *, fields: list[Any] | None = None, children: list[Any] | None = None
) -> dict[str, Any]:
    return {
        "fourcc": fourcc,
        "file_span": {"offset": offset, "length": length},
        "header_length": 8,
        "fields": fields or [],
        "children": children or [],
    }


TKHD = node(
    "tkhd",
    16,
    92,
    fields=[
        leaf("version", "UInt", uvalue=0),
        leaf("track_ID", "UInt", uvalue=1),
        leaf("volume", "Fixed", ivalue=256, svalue="1.0"),
        leaf("layer", "Int", ivalue=-1),
        leaf("track_ID.derived", "String", svalue="first"),
    ],
)
RESULT = {
    "root": [
        node(
            "ftyp",
            0,
            8,
            fields=[
                leaf("major_brand", "String", svalue="isom"),
                {
                    "name": "compatible_brands",
                    "kind": "None",
                    "children": [leaf("compatible_brands[0]", "String", svalue="isom")],
                },
            ],
        ),
        node(
            "moov",
            8,
            200,
            children=[
                node("trak", 8, 100, children=[TKHD]),
                node("trak", 108, 100),
                node("pssh", 208, 20, fields=[leaf("SystemID", "Bytes", bytes="0A0B")]),
            ],
        ),
    ]
}


def fake_ovt(tmp_path: Path, by_args: dict[str, Any]) -> list[str]:
    """A command that prints {"result": by_args[<last args>]} like ovt probe --format json."""
    data = tmp_path / "data.json"
    data.write_text(json.dumps(by_args), encoding="utf-8")
    script = tmp_path / "fake_ovt.py"
    script.write_text(
        "import json, sys\n"
        f"d = json.load(open({str(data)!r}))\n"
        "key = ' '.join(a for a in sys.argv[1:] if a.startswith('--track') or a.isdigit()) or 'boxes'\n"
        "print(json.dumps({'result': d[key]}))\n",
        encoding="utf-8",
    )
    return [sys.executable, "-I", str(script)]


def run(args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run([sys.executable, "-I", str(TOOL), *args], capture_output=True, text=True, check=False)


def write(path: Path, doc: Any) -> Path:
    path.write_text(json.dumps(doc), encoding="utf-8")
    return path


def test_field_tree_spelled_like_the_normalisers() -> None:
    boxes = {b["path"]: b for b in btd.ovt_boxes(RESULT)}
    assert list(boxes) == ["ftyp", "moov", "moov/trak[1]", "moov/trak[1]/tkhd", "moov/trak[2]", "moov/pssh"]
    assert boxes["ftyp"]["fields"] == {"major_brand": "isom", "compatible_brands": ["isom"]}
    assert boxes["moov/trak[1]/tkhd"]["fields"] == {"version": 0, "track_ID": 1, "volume": 256, "layer": -1}
    assert boxes["moov/pssh"]["fields"] == {"SystemID": "0a0b"}
    assert boxes["moov/trak[1]/tkhd"]["offset"] == 16 and boxes["moov/trak[1]/tkhd"]["header_length"] == 8


def known(tmp_path: Path, oracle_rows: str = "", ovt_rows: str = "") -> Path:
    text = "| id | kind | path | reason |\n|---|---|---|---|\n" + oracle_rows
    text += "\n| oracle | id | path | field | reason |\n|---|---|---|---|---|\n" + ovt_rows
    path = tmp_path / "KNOWN_DIFFS.md"
    path.write_text(text, encoding="utf-8")
    return path


def boxes_run(tmp_path: Path, golden: list[Any], known_path: Path, *extra: str) -> tuple[int, Any, str]:
    g = write(tmp_path / "x.mp4ff-info.json", golden)
    proc = run(
        [
            "boxes",
            "--oracle",
            "mp4ff-info",
            "--golden",
            str(g),
            "--known",
            str(known_path),
            *extra,
            "--",
            *fake_ovt(tmp_path, {"boxes": RESULT}),
        ]
    )
    return proc.returncode, json.loads(proc.stdout) if proc.stdout else None, proc.stderr


def golden_like_ovt() -> list[dict[str, Any]]:
    return [{"path": b["path"], "size": b["size"]} for b in btd.ovt_boxes(RESULT)]


def test_intersection_of_fields_and_a_named_difference(tmp_path: Path) -> None:
    golden = golden_like_ovt()
    golden[3]["fields"] = {"track_ID": 2, "duration": 9}  # OVT has no duration: not compared (§8.9.2 rule 3)
    code, out, err = boxes_run(tmp_path, golden, known(tmp_path))
    assert code == 0
    assert out[3]["fields"]["track_ID"] == 1 and out[3]["fields"]["duration"] == 9
    assert "moov/trak[1]/tkhd fields.track_ID: golden 2, ovt 1" in err
    assert "moov/trak[1]/tkhd duration" in err
    _, strict, _ = boxes_run(tmp_path, golden, known(tmp_path), "--strict-fields")
    assert strict[3]["fields"]["duration"] == btd.MISSING


def test_oracle_rows_drop_and_echo_boxes(tmp_path: Path) -> None:
    golden = [g for g in golden_like_ovt() if g["path"] != "moov/pssh"] + [{"path": "moov/iods", "size": 12}]
    code, out, err = boxes_run(tmp_path, golden, known(tmp_path))
    paths = [b["path"] for b in out]
    assert "moov/pssh" in paths and out[-2]["size"] == btd.MISSING  # unexplained: both fail the comparison
    rows = "| `*` | `missing-in:mp4ff-info` | `moov/p*` | r |\n| `*` | `only-in:mp4ff-info` | `moov/iods` | r |\n"
    code, out, err = boxes_run(tmp_path, golden, known(tmp_path, rows))
    assert out[-1]["size"] == btd.MISSING  # only-in:<oracle> does not excuse OVT
    box = "| `mp4ff-info` | `x` | `moov/iods` | `box` | r |\n"
    code, out, err = boxes_run(tmp_path, golden, known(tmp_path, rows, ovt_rows=box))
    assert [b["path"] for b in out] == [g["path"] for g in golden] and out[-1]["size"] == 12
    assert "1 golden box(es) OVT does not list" in err and "moov/iods" in err
    # a missing-in pattern does not drop a box the golden has (KNOWN_DIFFS patterns may be wider than the gap)
    code, out, _ = boxes_run(tmp_path, golden_like_ovt(), known(tmp_path, rows))
    assert "moov/pssh" in [b["path"] for b in out]


def test_ovt_rows_suppress_per_field_and_go_stale(tmp_path: Path) -> None:
    golden = golden_like_ovt()
    golden[0]["header_length"] = 16
    golden[3]["fields"] = {"track_ID": 7}
    rows = "| `mp4ff-info` | `x` | `ftyp` | `header_length` | r |\n| `mp4ff-info` | `x` | `*/tkhd` | `fields.track_ID` | r |\n"
    code, out, err = boxes_run(tmp_path, golden, known(tmp_path, ovt_rows=rows))
    assert code == 0 and out[0]["header_length"] == 16 and out[3]["fields"]["track_ID"] == 7
    stale = (
        rows + "| `mp4ff-info` | `x` | `mdat` | `size` | r |\n| `mp4boxjs` | `x` | `mdat` | `size` | other oracle |\n"
    )
    code, _, err = boxes_run(tmp_path, golden, known(tmp_path, ovt_rows=stale))
    assert code == btd.EXIT_STALE and "mp4ff-info | x | mdat | size" in err and "mp4boxjs" not in err
    # a row whose value now matches suppresses nothing, so it is stale too
    golden[0]["header_length"] = btd.ovt_boxes(RESULT)[0]["header_length"]
    code, _, err = boxes_run(tmp_path, golden, known(tmp_path, ovt_rows=rows))
    assert code == btd.EXIT_STALE and "ftyp | header_length" in err


def table(track_id: int, n: int, base: int) -> dict[str, Any]:
    return {
        "track_id": track_id,
        "count": n,
        "dts": [i * 10 for i in range(n)],
        "cts_offset": [5] * n,
        "size": [100] * n,
        "offset": [base + 100 * i for i in range(n)],
        "is_sync": [i == 0 for i in range(n)],
    }


def test_samples_follow_trak_order_and_track_key(tmp_path: Path) -> None:
    data = {
        "--tracks": {"tree": {"tracks": [{}, {}]}},
        "--track 0": {"sample_tables": [table(201, 2, 1000)]},
        "--track 1": {"sample_tables": [table(101, 1, 5000)]},
    }
    golden = write(tmp_path / "g.json", [{"track": 201}, {"track": 101}])
    proc = run(["samples", "--golden", str(golden), "--", *fake_ovt(tmp_path, data), "--samples"])
    rows = json.loads(proc.stdout)
    assert [(r["track"], r["i"]) for r in rows] == [(201, 0), (201, 1), (101, 0)]  # MP4Box dumps in trak order
    assert rows[1] == {"i": 1, "dts": 10, "cts": 15, "size": 100, "offset": 1100, "sync": 0, "track": 201}
    single = write(tmp_path / "g1.json", [{"i": 0}])
    rows = json.loads(run(["samples", "--golden", str(single), "--", *fake_ovt(tmp_path, data), "--samples"]).stdout)
    assert [r.get("track") for r in rows] == [None, None]  # one-track golden: the first track, no track key


@pytest.mark.parametrize("argv", [["boxes"], ["boxes", "--oracle", "o", "--golden", "g", "--"]])
def test_usage(argv: list[str]) -> None:
    assert run(argv).returncode == btd.EXIT_USAGE


def test_failed_command(tmp_path: Path) -> None:
    g = write(tmp_path / "g.json", [])
    proc = run(["boxes", "--oracle", "o", "--golden", str(g), "--", sys.executable, "-c", "raise SystemExit(4)"])
    assert proc.returncode == btd.EXIT_INPUT and "exited 4" in proc.stderr


def test_box_the_oracle_prints_without_fields_compares_nothing(tmp_path: Path) -> None:
    """MP4Box prints QuickTime udta text atoms (`©swr`) with no fields; OVT's entry list is then not compared."""
    golden = golden_like_ovt()
    golden[3]["fields"] = {}
    code, out, err = boxes_run(tmp_path, golden, known(tmp_path))
    assert code == 0 and out[3]["fields"] == {} and "differs" not in err
    ovt = [{"path": "moov/udta/©swr", "offset": 8, "size": 24, "header_length": 8, "fields": [{"text": "Lavf"}]}]
    rules = btd.Rules(known(tmp_path), "mp4box-diso", "x")
    out, count = btd.align_boxes([{"path": "moov/udta/©swr", "size": 24}], ovt, rules, False)
    assert out[0]["fields"] == {} and count.no_fields == ["moov/udta/©swr"] and not count.differ


def test_nal_rows_from_the_config_record_and_the_units_per_sample() -> None:
    """WI-1.571b `nals`: the avcC/hvcC decode gives row i = -1, units inside a sample's bytes give its row."""
    sps = {"name": "sequenceParameterSetNALUnit", "kind": "Bytes", "bytes": "6742c01f", "span": {"bit_length": 184}}
    pps = {"name": "pictureParameterSetNALUnit", "kind": "Bytes", "bytes": "68ce3c80", "span": {"bit_length": 40}}
    avcc = node("avcC", 300, 40, fields=[{"name": "sequenceParameterSets", "kind": "None", "children": [sps]}, pps])
    vps = {"name": "nalUnit", "kind": "Bytes", "bytes": "40010c01", "span": {"bit_length": 192}}
    hvcc = node("hvcC", 600, 40, fields=[{"name": "arrays", "kind": "None", "children": [vps]}])
    result = {
        "root": [
            node(
                "moov",
                200,
                800,
                children=[
                    node(
                        "trak",
                        210,
                        300,
                        children=[node("stsd", 250, 100, children=[node("avc1", 260, 90, children=[avcc])])],
                    ),
                    node(
                        "trak",
                        510,
                        300,
                        children=[node("stsd", 550, 100, children=[node("hvc1", 560, 90, children=[hvcc])])],
                    ),
                ],
            )
        ]
    }
    configs = btd.track_configs(result, {210: 1, 510: 2})
    assert configs == {1: [{"type": 7, "size": 23}, {"type": 8, "size": 5}], 2: [{"type": 32, "size": 24}]}
    table = {"count": 2, "offset": [1000, 2000], "size": [100, 50]}
    units = [
        {"type": 5, "file_span": {"offset": 1060, "length": 40}, "sample_index": 0},
        {"type": 7, "file_span": {"offset": 302, "length": 23}, "sample_index": 0},  # avcC copy: not listed again
        {"type": 6, "file_span": {"offset": 1004, "length": 52}, "sample_index": 0},
    ]
    rows = btd.nal_rows(1, configs[1], units, table)
    assert rows == [
        {"track": 1, "i": -1, "nals": configs[1]},
        {"track": 1, "i": 0, "nals": [{"type": 6, "size": 52}, {"type": 5, "size": 40}]},  # file order
        {"track": 1, "i": 1, "nals": []},  # a sample with no unit still has its row
    ]
    assert btd.nal_rows(2, [], [], {"count": 0})[:1] == []
