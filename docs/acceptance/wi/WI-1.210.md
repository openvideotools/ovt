<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: CC-BY-SA-4.0
-->
# WI-1.210 acceptance record

## AT1: `sgpd(seig)` of the key-rotation file (manual run, hosted CI skips `syn_*`)

- Date: 2026-11-29. Machine: Linux x86-64 cloud container (not the oracle image).
- File: built with `MP4Box -for-test -crypt tests/corpora/synthetic/drm_cbcs_keyrot.xml` (recipe 68) from a 150-frame
  320x180 x264 stream (keyint 60) with ffmpeg 6.1.1, x264 via ffmpeg, GPAC 2.2.1. The pinned tools (GPAC 2.4,
  ffmpeg n7.1.1, x264 0.164) are not installed here, so the file is not byte-identical to the manifest entry
  `syn_mp4_cbcs_keyrot`; the crypt XML is the same, so the KIDs, pattern and constant IV are.
- Command: `OVT_CORPORA_DIR=/tmp/corp ./ovt_tests_container "cenc_cbcs_keyrotation*"` with the file placed as
  `/tmp/corp/syn_mp4_cbcs_keyrot/syn_mp4_cbcs_keyrot.mp4`.
- Output: `All tests passed (16 assertions in 1 test case)`: every `seig` entry has `crypt_byte_block 1`,
  `skip_byte_block 9`, `isProtected 1`, `Per_Sample_IV_Size 0`, `constant_IV_size 16`,
  `constant_IV 0a610676cb88f3020a610676cb88f302` and a KID in {`0123456789abcdef0123456789abcdef`,
  `fedcba9876543210fedcba9876543210`}.
- `mp4ff-info -l all:1` (v0.48.0) on the same file prints `cryptByteBlock: 1`, `skipByteBlock: 9`, the same KID
  and `constantIV: 0a610676cb88f3020a610676cb88f302` for the `sgpd` entry.
- To do on the oracle image: repeat with the manifest file `syn_mp4_cbcs_keyrot.mp4` (hosted CI skips it).
