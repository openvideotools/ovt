# WI-4.214 acceptance record

## AT3 (hand-decoder coverage of the conformance corpus): manual record

Rule (spec rc67, #945 and #954): the figure is the share of counted boxes in `ovt probe --format json` output over the
Mac Mini conformance corpus that carry decoded `fields` (a hand decoder ran), at least 99 %. Counted boxes are those
whose registry kind is `Leaf` or `ContainerWithPrefix`, plus unknown fourccs (`CNT-1001`, counted as undecoded).
`Container` and `Opaque` boxes and the zero-type `wave` terminator (§8.3.10) are left out of both counts. Part a
(WI-4.214a, PR #947) records an interim figure; WI-4.214b records the final one.

The registry kind is not in the probe JSON, so `wi_4214_at3_count.py` reads it from `box_registry.gen.cpp`. Mini command
(corpus in `$OVT_CORPORA_DIR`, repo checkout at `$REPO` on the head under test, any `ovt` build):

```sh
tmp=$(mktemp -d)
i=0
for f in "$OVT_CORPORA_DIR"/*/*.{mp4,m4a,m4v,mov,3gp,heic,avif,cmfv,cmfa}; do
  [ -f "$f" ] && ovt probe "$f" --format json > "$tmp/$i.json"; i=$((i + 1))
done
python3 -I "$REPO/tools/wi_4214_at3_count.py" "$REPO" "$tmp"/*.json
```

Record the command, output, date and machine here.

## Interim record (WI-4.214a)

- First run (superseded definition, every box node counted): Mac Mini, 2026-12-01 19:34 UTC, head 8eed027, 269 files,
  4970 of 6650 = 74.7 %. Log: `mini-947-wi4214-at3-20261201T193450Z.txt` (project files). Below target only because
  pure containers and payload boxes counted; that is why #954 was raised.
- The 21 nodes with fourcc `\x00\x00\x00\x00` are the QuickTime `wave` terminator (§8.3.10), now excluded by the rule.
- Re-run against the amended count: Mac Mini, 2026-12-01 22:37 UTC, head 74c9d5ae, 269 files, log
  `mini-947-wi4214-at3-amended-20261201T223743Z.txt` (project files). Script output 4909 of 4963 (98.91 %), which
  still counted the 21 `wave` terminators because the JSON spells their fourcc as the literal text `\x00\x00\x00\x00`
  (the script now matches that spelling too). Without them: **4909 of 4942 = 99.33 %**, at or above the 99 % target.
- Leftovers (33 undecoded counted nodes): unknown to the registry table the script reads: `©too` 13, `av01` 6, `mp4a`
  3, `mp4s` 2, `mp4v` 1, `mpod` 1, `©nam` 1, `©ART` 1, `trkn` 1, `fred` 1; registered Leaf boxes without fields:
  `iods` 9, `lhvC` 4, `tyco` 2, `loci` 1 (`loci` is part b). `©too`/`©nam`/`©ART`/`trkn` are iTunes/QuickTime items
  and `av01`/`mp4a`/`mp4s`/`mp4v` are sample entries, which have their own tables rather than box rows, so the script
  counts them as unknown. Ruled in #964 (part b onward): the `ilst` item wrappers (their `data` children carry the
  fields) and the `mp4a` placeholder inside `wave` are left out of both counts, which `tools/wi_4214_at3_count.py` now
  applies; part a's 99.33 % stands. Sample-entry nodes without fields stay counted (a bare one is a decoder gap).
  Likely causes to check on the Mini: the `av01` leftovers are `pict`-handler sample entries that the `vide`-keyed
  VisualSampleEntry decoder does not reach, and `mp4s` entries have no decoder.
- Part b run at b6228556 (Mini, 2026-12-02 03:19 UTC, log `mini-965-wi4214b-at3-20261202T031908Z.txt`): the script
  crashed on `result.root` being a list; with that one-line patch, 269 files: total 4926, decoded 4910, unknown 14,
  **99.68 %**. Leftovers: `iods` in `moov` 9, `lhvC` in `ipco` 4, `tyco` in `etyp` 2, `fred` in `ipco` 1. The
  `av01`/`mp4a`/`mp4s`/`©too` leftovers of part a are gone (rule #964 plus the part-b decoders).
- **Part b final figure** (straight run of the fixed `tools/wi_4214_at3_count.py`, Mini, 2026-12-02 03:24 UTC, head
  85f3ce00, 269 files, log `mini-965-wi4214b-85f3ce0-20261202T032455Z.txt`): **4910 of 4926 = 99.68 %**, unknown
  fourcc 14, at or above the 99 % target. Leftovers: `iods` in `moov` 9, `lhvC` in `ipco` 4, `tyco` in `etyp` 2,
  `fred` in `ipco` 1 (`iods`, `lhvC` and `tyco` are registered Leaf boxes without a decoder yet; `fred` is unknown).

## AT1 and AT2 on real files (part b): PASS

`syn_3gp_asset` (`ffmpeg -f 3gp`, recipe 80, carries `perf titl gnre albm yrrc loci`) and `syn_mov_text_chapters`
(`ffmpeg -f mov` over `syn_h264_multislice_cavlc.264` with `tests/corpora/synthetic/chapters.ffmeta`, which adds a
`text` chapter track). Mac Mini, 2026-12-02 04:51 UTC, head 29e49542, log
`mini-965-wi4214b-29e4954-20261202T045123Z.txt`, rc68 recipe 80, generated with the pinned oracle image:
`syn_3gp_asset` sha256 `546ba01cdbab23b2ca61aebbb737da21df9b22303ff2191708095ef7af5ea46d` (18819 bytes) and
`syn_mov_text_chapters` sha256 `8da7a0e78d7dc88b77f36c86435877c22cbebe3402ad8fab144d5f55638a3856` (868875 bytes), both
committed to the manifest. (An earlier run, 03:24 UTC at 85f3ce00, passed on the audio-only form of the recipes before
rc68 fixed them.)

```sh
python3 -I tests/corpora/synthetic/generate.py --only syn_3gp_asset,syn_mov_text_chapters --update-manifest
OVT_REQUIRE_CORPORA=1 ovt_tests_container "[needs-corpus][phase4]"
```

Result: 2 test cases, 30 assertions, none skipped (`syn_3gp_asset: ... (AT1)`, `syn_mov_text_chapters: ... (AT2)`).
The `text` entry FFmpeg writes has the 3GPP tx3g layout under the `text` fourcc, so `CNT-1007` (reserved field)
appears on it; the AT2 test allows exactly that code (#966).

## AT4 (`syn_mp4_sv3d_equi`, part b): PASS

Mac Mini (Apple M4, macOS 15.8.2), 2026-12-02 03:19 UTC, head b6228556, log
`mini-965-wi4214b-at4-20261202T031908Z.txt`: `syn_mp4_sv3d_equi` sha256
`1edfc631c14d9eeee60fc7a32b3ead2b12440ea12bc6f63f2255bbbf356b820a`, 868379 bytes (committed to the manifest). `ovt
probe` decoded `st3d` monoscopic, `svhd` `OVT inject_sv3d`, `prhd` 0/0/0 and `equi` 0.0625 / 0.125 / 0.03125 /
0.09375, equal to the values `tools/inject_sv3d.py` wrote.

Command, for the record:

```sh
python3 -I tests/corpora/synthetic/generate.py --only syn_mp4_sv3d_equi --update-manifest
f=$(ls "$OVT_CORPORA_DIR"/*/syn_mp4_sv3d_equi.mp4)
ovt probe "$f" --format json | jq '[.result.root | .. | objects | select(.fourcc? | IN("st3d","svhd","prhd","equi"))
  | {fourcc, fields: [.fields[]? | {name, value: (.svalue // .uvalue // .ivalue)}]}]'
```

## AT1 and AT2

Both run on hand-built boxes on every CI platform in `core/tests/container/phase4_decoders_test.cpp`
(`dec3 built from the Annex F layout ...`, `sv3d: proj/equi bounds decode ...`).

## Part c: MP4Box and mp4ff goldens (WI-4.214c)

Goldens for `syn_3gp_asset`, `syn_mov_text_chapters` and `syn_mp4_sv3d_equi`
(`tests/golden/isobmff/<id>.mp4box-diso.json` and `<id>.mp4ff-info.json`), generated on the Mac Mini inside the
locally built oracle image at the existing pins (MP4Box 2.4-rev0-g5d70253, mp4ff-info v0.48.0), commit 51e9645; a
second run was byte-identical (AT2). Command:

```sh
python3 -I tools/goldens/gen_isobmff.py generate --only syn_3gp_asset syn_mov_text_chapters syn_mp4_sv3d_equi \
  --oracles mp4box-diso mp4ff-info --cache-dir "$OVT_CORPORA_DIR"
```

What the goldens hold: the box tree (path, size, order). Neither oracle prints the decoded values of these boxes
(MP4Box `-diso` has `version`/`flags` only for `st3d`, `svhd`, `prhd`, `equi`; mp4ff v0.48.0 has no field output for
any of them), so the field values stay checked by AT1/AT2 of parts a and b. `tools/goldens/gen_isobmff.py check`
compares the two oracles (six documented MP4Box-only boxes in `KNOWN_DIFFS.md`); the Catch2 case `isobmff_phase4: ...`
compares OVT's tree with both goldens.

Not covered, and why (see the PR body): the other phase-4 fourccs (`dfLa`, `dac3`, `dec3`, `chnl`, `ccst`, `padb`,
`stdp`, `stsh`, `grpl`, `ipro`, `xml` (with a trailing space), `bxml`) occur in no corpus file cached on the Mini
(scan 2026-12-19); and the `cta_cmaf_video_cmfv.mp4boxjs.json` golden needs a single-track CTA file that the manifest
does not have (#517).

AT1 run (Mac Mini, Apple M4, macOS 15.8.2, debug build, `ovt_tests_container`, `OVT_REQUIRE_CORPORA=1`, corpora from
the oracle image), head 89217b10, 2026-12-20 01:56 UTC: `isobmff_phase4: box trees of the phase-4 corpus files match
the MP4Box and mp4ff goldens (AT1)` passed (0.09 s); a direct run reports 12 assertions in 1 test case (3 files x 2
oracles), no diff.
