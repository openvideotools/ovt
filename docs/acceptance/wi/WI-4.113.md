# WI-4.113 acceptance record

Status: code complete in PR #2037 (merged); acceptance tests 1 and 2 are now recorded against HM-18.0 and JM 19.0
(follow-up #2042). **Not marked Done until Reviewer C accepts it.**

| AT | Reference named by the WI | State |
| --- | --- | --- |
| 1 | HM's RPS subsets (RPS_A_docomo_5 and eight more streams) | done: `ref_state: RPS subsets, lists and sps_max_* equal HM's (WI-4.113 AT1, HM goldens)`, nine streams: StCurrBefore, StCurrAfter, StFoll, LtCurr, LtFoll, RefPicList0/1, collocated fields, `pic_output_flag`, `sps_max_*`., `dpb_fullness_after` on every picture. |
| 2 | JM's FrameNumWrap/PicNum/LongTermPicNum and the parsed marking (MR9_BT_B) | done: `ref_state: MR9_BT_B marking equals JM's MMCO operations, reference stores and picture numbers (WI-4.113 AT2, JM goldens)`. |
| 3 | index goldens differ only in the new fields | done: `cli_golden.frames_hevc_mp4_json`, `cli_golden.cache_list_after_index` |

## HM goldens (AT1)

`tests/golden/h265/<id>.hm-rps.json.gz`, from `tests/oracles/hm_rps_dump.cpp` (built into the oracle image by
`build_hm.sh` from now on; not patched HM). Recorded on the Mac Mini, 2026-12-31, **not in the oracle image** (no Docker
there): `hm_rps_dump.cpp` (sha256 `1c7905b4…a72e`, round 5) compiled with Apple clang against the OVT build's own unpatched
HM-18.0 libraries (`fb4486d5ab5d0cd3b6a71659c7d5eb4509f2a4ce`,
`RExt__HIGH_BIT_DEPTH_SUPPORT=1`, as `third_party/hm/CMakeLists.txt` sets it). Two runs per stream were byte-identical.
The nine streams: RPS_A_docomo_5, RPS_B_qualcomm_5, RPS_C_ericsson_5, RPS_D_ericsson_6, RPS_E_qualcomm_5, RPS_F_docomo_2,
NUT_A_ericsson_5, LTRPSPS_A_Qualcomm_1, POC_A_Bossen_3. A re-record in the oracle image should give the same files
(`build_hm.sh` links the same sources); if it does not, the difference is a finding.

Rules the test applies, and why:

- **Long-term entries.** HM's `msb_present` is `getCheckLTMSBPresent` (the flag the decoder acts on). The first dump
  used `getDeltaPocMSBPresentFlag`, which the HM-18.0 decoder does not set, so every value was 0; FFmpeg's
  `trace_headers` confirmed the correct reading: RPS_D has 48 slice-header flags set to 1 (the golden has exactly 48
  `msb_present: 1`), RPS_E and LTRPSPS_A have none. Where the flag is 1 HM's `poc` is the full POC and must equal the
  index's `PicOrderCntVal`; where it is 0 HM holds the signalled LSB and the index holds the full POC of the picture it
  resolved from the DPB (8.3.2 matches by LSB), so the test compares them modulo `MaxPicOrderCntLsb`. The number of
  entries with the flag set must agree.
- **BLA pictures** (`nal_unit_type` 16 to 18). HM's dump has an empty RPS there (HM resets the slice-header RPS, no HM
  patch is allowed). The index follows chapter 7 §7.4.4: an IRAP with `NoRaslOutputFlag` marks the DPB unused, then the
  five lists are derived from the signalled RPS, so the entries are "no reference picture" (`decode_index` -1). Only the
  Curr subsets are compared at a BLA picture and HM's Foll subsets must be empty (same exclusion as §7.6.4 / #553). The
  ITU text of 8.3.2 was not checked against this; the project spec was.
- **NUT_A_ericsson_5.** HM does not decode 2 RASL pictures. They follow a BLA, not a CRA: the stream starts with an IDR
  (`nal_unit_type` 20), its one CRA (decode index 14, POC 180) is not first, and the only BLA type that can have RASL
  pictures is BLA_W_LP, which HM's golden shows once, at decode index 23 (POC 54, `nal_unit_type` 16); the two missing
  pictures are the RASL pictures of that BLA (deduced from the golden: HM's POC list has the gap, the index's frame list
  was not printed). The index has them with
  `shown = false`, `pic_output_flag = 0`. The test aligns by decode order and POC, allows only such frames to be missing,
  and pins the count (2 for NUT_A, 0 for the others).

### `dpb_fullness_after` (compared on every picture)

`hm_rps_dump` emulates `TAppDecTop`'s output process without writing files (`xWriteOutput`'s frame branch with HM's
reorder and `sps_max_dec_pic_buffering` limits, the extra bumping after every VCL NAL unit, `xFlushOutput` at an IDR or
BLA picture and at the end of the stream) and prints `dpb_fullness`: the pictures that wait for output or are still
referenced, right after that picture's bumping. The test compares it with `dpb_fullness_after` on every picture of all
nine streams.

The last picture of a stream is bumped too. `TAppDecTop` goes from it straight to `xFlushOutput`, so a faithful copy
leaves it un-bumped and prints one more than C.5.2.3 gives (RPS_C_ericsson_5 decode index 39, POC 400: 4 against 3;
RPS_D_ericsson_6 decode index 67, POC 1410: 4 against 3). Reviewer C ruled that C.5.2.3 applies to every picture,
so the tool runs HM's own bumping loop after the last picture before printing it. The other 24,172 comparisons agree
without any such step.

## JM goldens (AT2)

`tests/golden/h264/jvt_MR9_BT_B.jm-marking.txt.gz`: JM 19.0 (`ef2362d159339d583fc18cea2de4d4bed5a1417c`, the pin of
`build_jm.sh`) `ldecod` with `tests/oracles/patches/jm-reflist-print.patch` (existing) and
`tests/oracles/patches/jm-marking-print.py` (new: six exact-anchor edits of `ldecod/src/mbuffer.c`), built with
`make -C ldecod CC="cc -fcommon"` on the Mac Mini, run with `OVT_MARKING_OUT=<file>`. JM source is patched only by this
scratch print (not part of the oracle image build, like the reflist print); the reflist output is byte-identical with
and without it. It prints, per base-view picture, JM's parsed MMCO operations (`MMCO` lines, before the picture) and
every frame store after marking (`S` lines) with FrameNumWrap, PicNum, LongTermPicNum, marks and a flag `upd` saying
whether `update_pic_num` ran since the previous picture.

The test compares per picture: the MMCO operations (operation 0 left out; the operands each operation uses), the set of
reference stores after marking by (frame_num, POC), the long-term marks and, for frame pictures, `LongTermPicNum` of the
long-term stores and `FrameNumWrap` / `PicNum` of the short-term stores where `upd = 1` (JM refreshes them only when it
builds lists or runs MMCO; the current picture's own store is not refreshed and is skipped). For a field picture only the
marks are compared (fields number fields, 8.2.4.1). The test pins 5 pictures with MMCO operations (pictures 1, 10, 31, 48,
61).

H.264 `AvcRefPic.is_output_needed` is not computed (always false; #2036 point 2) and has no oracle; H.264 non-reference
stores waiting for output (JM `ref = 0`) are not part of `dpb_after`.

## Reproducing

```sh
# HM (from a tree with HM-18.0 libraries): hm_rps_dump -b <stream>.bit > <id>.hm-rps.json ; gzip -n -9
# JM
python3 -I tests/oracles/patches/jm-marking-print.py <JM>/ldecod/src/mbuffer.c
OVT_MARKING_OUT=out.txt ldecod -p InputFile=MR9_BT_B.h264 ...
```
