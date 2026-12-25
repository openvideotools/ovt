<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: CC-BY-SA-4.0
-->
# WI-1.210 acceptance record

## AT1: `sgpd(seig)` of the key-rotation file (hosted CI skips `syn_*`)

- Date: 2026-11-29. Machine: Apple M4 (arm64) build host, macOS 15.8.2, preset `macos-arm64-debug`. Tested head: `cda5f83`.
- The file is `syn_mp4_cbcs_keyrot` (recipe 68), generated in the pinned oracle image; `generate.py --check` returned
  rc=0, so its SHA-256 equals the manifest (`bfcf88d3575cb688c61aeb5f07bc46ea19527b803e9ef2b43132c3a6e3184750`).

Commands (`CORP` is a fresh corpus cache directory):

    tools/fetch_corpora.py --cache-dir $CORP --ids mpegff_video_cenc_roll_frag1s
    docker run --rm --platform linux/amd64 -v "$PWD:/repo:ro" -v "$CORP:/corpora" -w /repo -e HOME=/tmp \
      ovt-oracles:local python3 -I tests/corpora/synthetic/generate.py --only syn_mp4_cbcs_keyrot --out /corpora --check
    cmake --preset macos-arm64-debug && cmake --build --preset macos-arm64-debug --target ovt_tests_container
    OVT_CORPORA_DIR=$CORP OVT_REQUIRE_CORPORA=1 ctest --preset macos-arm64-debug \
      -R 'cenc_cbcs_keyrotation|mpegff_video_cenc_roll_frag1s' --output-on-failure

Output: `100% tests passed out of 2`; a direct run of `cenc_cbcs_keyrotation*` printed
`All tests passed (16 assertions in 1 test case)`. Every `sgpd(seig)` entry has `crypt_byte_block 1`,
`skip_byte_block 9`, `isProtected 1`, `Per_Sample_IV_Size 0`, `constant_IV 0a610676cb88f3020a610676cb88f302` and a
KID in {`0123456789abcdef0123456789abcdef`, `fedcba9876543210fedcba9876543210`}; `mpegff_video_cenc_roll_frag1s`
decodes every sample group box without a finding.

Cross-check, `MP4Box -diso` (GPAC 2.4, oracle image): the `seig` entry shows `IsEncrypted="1" IV_size="0"
KID="0xFEDCBA98..." constant_IV_size="16" constant_IV="0x0A610676CB88F3020A610676CB88F302"`, and both recipe-68 KIDs
appear in the file.

## AT2

`rap` group half, a real HEVC file against MP4Box: `mpegff_alst_hvc1` and `mpegff_subs_slice_hvc1` (MPEG FileFormatConformance
rev 767a5bc). Expected values are those of the `*_gpac.json` MP4Box `-diso` dumps in that repository: one `sgpd` v1
entry with `num_leading_samples_known = no`, and the `sbgp` runs. Tests: `mpegff_alst_hvc1: sgpd and sbgp of 'rap '
equal the MP4Box values` and the `mpegff_subs_slice_hvc1` twin. Both pass locally on the corpus files (sha256 equals the
manifest), 189 assertions.

Mac Mini record, 2026-11-29 12:50 UTC, Apple M4 (arm64), macOS 15.8.2, preset `macos-arm64-debug`, PR head 7909511.
Result: PASS.

1. `tools/fetch_corpora.py --cache-dir <dir> --ids mpegff_alst_hvc1,mpegff_subs_slice_hvc1`: both `ok`, sha256 equal to the
   manifest (`7e41104a...2e8c` and `c9ecfa42...c819`).
2. Pinned `MP4Box -diso` (GPAC 2.4-rev0-g5d70253-HEAD, oracle image): `sgpd` of grouping type `rap` has 1 entry, `num_leading_samples_known="no"`
   (raw entry byte 0x00). `sbgp` of grouping type `rap` runs: alst_hvc1 `25/0,1/1,31/0,1/1,31/0,1/1,31/0,1/1,31/0,1/1,31/0,1/1,14/0`
   (200 samples); subs_slice_hvc1 `25/0,1/1,38/0` (64 samples). Both equal the test's values.
3. `OVT_CORPORA_DIR=<dir> OVT_REQUIRE_CORPORA=1 ctest --preset macos-arm64-debug -R "mpegff_(alst|subs_slice)_hvc1"`:
   2 of 2 passed.

`roll` check (AT2 b): no public HEVC file has `sgpd(roll)`, so the test is synthetic. Spec rc69 amends AT2 to this split
(#878, owner decision 2026-12-03); a real-file `roll` check follows as its own WI once a corpus file exists.
