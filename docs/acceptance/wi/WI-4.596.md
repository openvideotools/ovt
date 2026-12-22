# WI-4.596 acceptance record: golden suite for `ovt-plugin-hm` and `ovt verify --hash-sei` (part a)

Split by the coordinator (#1237): part a = the corrupt set `tests/golden/h265/corrupt/` and the library-level picture
hash tests; part b = the CLI-level AT2 after WI-4.543 (`ovt verify`); AT1 (RExt `hm-grid` golden) stays in part a
and passes on the Mac Mini (last section; #1241, #1247). Mismatch code: `VER-0004` (#1240).

## What no hosted CI lane runs

- `verify_picture_hash_de265` needs the `de265` plugin library. Whether a hosted PR lane builds that plugin is
  checked in the PR's CI log (see the PR body); the run below is the local record.
- `verify_picture_hash_hm` is registered only with `-DOVT_BUILD_PLUGIN_HM=ON` (nightly and the Mac Mini). No hosted
  PR lane builds HM, so this test is **not run by PR CI**; its record is the Mini run in the last section.
- The RExt `hm-grid` golden and its test entry (AT1) are in this PR. The CellGrid comparison needs the HM plugin, so
  it runs only on the Mini (last section).
- AT2 at the CLI (`ovt verify --hash-sei`, `DEC-H265-0001` read as `VER-0004`) is part b.

## Local run with de265, 2026-12-22

- **Machine:** cloud container (Ubuntu 24.04, x86-64, GCC 13), system libde265 1.0.14 (unpatched), no corpora.
- **Build:** `cmake --preset linux-x64-debug -DOVT_USE_VCPKG=OFF -DOVT_SYSTEM_DE265=ON -DOVT_BUILD_PLUGIN_DE265=ON ...`

```console
ctest -R verify_picture_hash
    Test #1: verify_picture_hash_de265 ... Passed
```

All 24 pictures of each clean stream match (MD5, CRC, checksum). With the hash SEI of picture 17 damaged, exactly
picture 17 reports `VER-0004`, and its declared and computed hashes differ in plane 0 only. With slice data of
picture 17 damaged, pictures 17 to 23 report `VER-0004` and 0 to 16 match. The same for all three hash types.

## Independent check of the CRC rewrite (x265 vs OVT)

Question: are x265's chroma CRCs wrong, or is OVT's chroma CRC wrong? Evidence, 2026-12-22, system libde265 1.0.14
(its own CRC code, hash check switched on with `DE265_DECODER_PARAM_BOOL_SEI_CHECK_HASH`; 20-line C driver that pushes
the file, decodes it and prints errors and warnings):

| Stream | libde265 |
| --- | --- |
| x265 `hash=1` (MD5), `hash=3` (checksum), as written | no error |
| x265 `hash=2` (CRC), as written | `image checksum mismatch` |
| `crc_clean.bit` (CRCs rewritten by `tools/h265_set_crc_sei.py`) | no error |
| `md5_slice_f17.bit`, `checksum_slice_f17.bit`, `crc_slice_f17.bit` | `image checksum mismatch` |

So an independent decoder rejects the original x265 CRC stream and accepts the rewritten one, and detects the slice
damage for all three hash types. The luma CRC of the original stream equals ours; the chroma CRCs differ, and the
bitwise D.3.19 computation in `tools/h265_set_crc_sei.py` (written from the specification text, not from
`picture_hash.cpp`) equals OVT's `plane_crc` on every plane of every picture (the de265 run of
`verify_picture_hash_de265`, CRC clean stream, passes on 24 pictures). Limit: libde265 did not flag the SEI-damaged
streams (it appears to check hashes only once per stream or ignores the damaged value); that case is covered by OVT's
comparator alone. No non-x265 CRC stream is available offline, so a CRC stream from the JCT-VC corpus is not
checked yet. The HM plugin run of `verify_picture_hash_hm` (owed below) adds a second decoder's planes against the
rewritten CRCs.

## Mac Mini run, 2026-12-22, PR head e51016f (HM plugin)

- `verify_picture_hash_hm`: **fails**. 2 of 3 cases pass (557 assertions): the clean streams match and the damaged-SEI
  streams mismatch exactly picture 17, for MD5, CRC and checksum. The case "damaged slice data mismatches the picture
  and every picture that references it" aborts the process (SIGABRT) on the MD5 stream at picture 17:
  `Assertion failed: (binVal), function decompressSlice, file TDecSlice.cpp, line 255` (HM asserts on a corrupt
  `end_of_slice_segment_flag`). `plugins/ovt-plugin-hm/README.md` already documents that HM handles malformed input
  with `exit()` and `assert()` and that untrusted streams belong to `de265` (issue #442). Reviewer D ruled (PR
  #1244) that the case is scoped to de265: damaged-slice stream: de265 only; HM asserts on malformed slices
  (TDecSlice.cpp:255), #442. The HM CTest run leaves that case out (tag `[de265-only]`, no skip); HM keeps the clean
  and SEI-damaged cases. Running HM out of process would be a separate work item under #442.
- RExt golden (AT1): `gen_h26x.py ... --only jctvc_Main_422_10_A_RExt_Sony_2 --oracles hm` wrote
  `h265/jctvc_Main_422_10_A_RExt_Sony_2.hm-grid.json.gz`, 94 694 bytes gzipped (3.8 MB of text), 2 pictures, which is
  the generator's `BLOCK_PICTURES` budget used for 26 of the other 32 hm-grid goldens, not an early stop of HM (the
  header goldens of the same stream hold 6 pictures). It is committed with its `h26x-index.json` entry and listed in
  `kGridGoldens`.

## Mac Mini run, 2026-12-22, PR head cb11e81: CellGrid against the RExt golden (failure, fixed in aa7460f, #1247)

`ctest -R "hm plugin: CellGrid matches hm_cu_dump"` with all 33 goldens present and nothing skipped: 199 553 of
199 555 assertions pass. The 32 existing goldens pass. `jctvc_Main_422_10_A_RExt_Sony_2` fails only in
`intra_mode_c`:

- Frame 0: 4 908 cells differ; first at cell 8 (x4 8, y4 0): got 31, want 34.
- Frame 1: 3 052 cells differ; first at cell 88 (x4 88, y4 0): got 3, want 6.

Both first mismatches are Table 8-3 entries (34 to 31, 6 to 3). Reviewer D's ruling (PR #1244): the plugin is right
(chapter 06 §6.2 defines `intra_mode_c` as `IntraPredModeC` after the 4:2:2 mapping) and the oracle normaliser
`hm_grid.py` was wrong, because it copied HM's raw value. Fixed in this PR: `hm_grid.py` maps 4:2:2 frames through
Table 8-3 (resolving `DM_CHROMA_IDX` first), with fixtures in `tools/tests/test_normalizers.py`, and the golden is
regenerated from the unchanged raw dump. The Mini rerun on the fixed head is recorded below.

## Table 8-3 check (#1247), 2026-12-22

The first regeneration (normaliser at caf3763) left 128 cells of frame 0 and 112 of frame 1 differing by one value
(got 12, want 11). Cause: my first draft of Table 8-3 had `11 -> 11` and `14 -> 16`. The tables compiled into FFmpeg
6.1.1 (`libavcodec`, `tab_mode_idx`) and libde265 1.0.14, two independent decoders, were read from the shipped
binaries and are identical to each other and to the plugin's wherever Sony_2 looks: `11 -> 12` and `14 -> 17`
(frame 0 holds 56 cells of 11 and 72 of 16 in the first draft's output, 128 together; frame 1 holds 64 and 48, 112
together, so these two entries account for every reported cell). `hm_grid.py` now carries the corrected table with
this note. The published H.265 text (ITU-T, free download) could not be fetched from the cloud container, so the
edition-level check against the text is still to do. `tools/tests` pins `11 -> 12` and `14 -> 17`.

The committed golden is the first regeneration with those two values substituted (`11 -> 12`, `16 -> 17` on 4:2:2
intra cells; both maps are injective there). Diff against the golden of cb11e81 (raw `intra_mode_c`): only
`intra_mode_c` differs, on intra cells only (50 996 cells of frame 0, 47 496 of frame 1, no non-intra cell). A fresh
Mini regeneration on the same head is recorded below.

## Mac Mini run, 2026-12-22, PR head aa7460f (AT1 passes; #1247 fixed)

Logs: `/mnt/project-files/wi4596-v3-golden.log`, `-cellgrid.log`, `-verify.log`, `-hm-422-table.txt`.

- Fresh regeneration of `jctvc_Main_422_10_A_RExt_Sony_2` on the Mini: byte-identical to the committed golden
  (sha256 `9249e52c...bcd669`). Log: `jctvc_Main_422_10_A_RExt_Sony_2: ok (1 goldens)`, exit 0.
- CellGrid test with `OVT_REQUIRE_CORPORA=1`, no skips: 33 of 33 goldens pass, 199 555 assertions. This is AT1.
- `verify_picture_hash_hm` (filter `[verify]~[de265-only]`): passed, no abort.
- HM-18.0's own table (`TComRom.cpp`, lines 652 to 654) also has `11 -> 12` and `14 -> 17`, which matches the table
  in `hm_grid.py`. The edition-level check against the ITU text is still to do (Reviewer D).
