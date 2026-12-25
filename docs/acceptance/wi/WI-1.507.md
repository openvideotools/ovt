# WI-1.507 acceptance record (chapter 12 §12.2.6)

Automated: acceptance test 2 is `ovt_tests_cli "ovt dump --bitdepth 8 on 10-bit writes C420jpeg and half the bytes
(AT2)"`. Acceptance test 1 is the CTest `cli_dump_md5_vs_ffmpeg` (`cli/tests/dump_md5_vs_ffmpeg.sh`, label
`needs-corpus`), which needs the corpus file and an `ffmpeg` on PATH and skips (77) without them; the same comparison
runs in every lane as `ovt_tests_cli "ovt dump --md5 equals ffmpeg -f framemd5 and -f md5 (AT1 on the seeds)"` against
the committed `ffmpeg -f framemd5` goldens of six seeds. This file records the corpus run.

## Test 1: `ovt dump --md5` on `hevc_main10.mp4` equals `ffmpeg -i f -f framemd5 -`

Command (from a `macos-arm64-release` build of the PR head):

```sh
sh cli/tests/dump_md5_vs_ffmpeg.sh build/macos-arm64-release/cli/ovt <corpora dir>
```

Input: corpus entry `syn_h265_main10_pq_hdr` (recipe 10), `syn_h265_main10_pq_hdr.mp4` sha256 `120026c4…5100f`,
`syn_h265_main10_pq_hdr.265` sha256 `6d82a7e7…63d5` (both as in `tests/corpora/manifest.json`).

Output:

```text
ok: 60 frame MD5s equal ffmpeg -f framemd5
```

Exit 0. PASS.

Machine: Mac Mini M4, macOS 15.8.2; ffmpeg 8.0.1 (Homebrew; not the n7.1.1 pin). Commit 7a59a85, 2026-12-21T18:33:37Z.

Why the FFmpeg version does not matter here: HEVC decoding is bit-exact by the standard (ITU-T H.265 clause 8 fixes
every output sample; conformance is checked by comparing decoded pictures with the reference decoder's), so every
conforming decoder, libavcodec 8.0.1 as much as the n7.1.1 pin of `third_party/VERSIONS.md`, writes the same samples,
and `-f framemd5` hashes them in the same layout (cropped planes, little-endian 16-bit for Main 10). A difference would
be a decoder bug, which the comparison is there to find; it is not a reason to rerun at the pin. The ffmpeg-6.1.1
goldens of the seed test agree with this. Reviewer C's note on PR #1192; added with WI-1.507b.
