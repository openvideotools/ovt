# WI-4.202 acceptance record

## AT1: `dv_p5.mkv` is Dolby Vision profile 5 (part a)

Status: **owed, manual on the Mini.**

The Dolby clip `hdr_dovi_p5` is a manual download under per-clip demo-content terms
(`LicenseRef-HDR-Demo-Content`, not redistributable) and has no recorded hash, so
`tools/fetch_corpora.py` skips `syn_mkv_dv_p5` in every CI lane and the corpus test skips.
The same logic is covered by the synthetic test
`matroska model: a Dolby Vision BlockAdditionMapping gives DolbyVision profile 5`.

Commands to run on the Mini, once Karl has supplied a profile 5 clip:

```sh
mkdir -p "$OVT_CORPORA_DIR/syn_mkv_dv_p5"
mkvmerge --no-date --deterministic 1 -o "$OVT_CORPORA_DIR/syn_mkv_dv_p5/dv_p5.mkv" <profile-5 clip>
touch "$OVT_CORPORA_DIR/syn_mkv_dv_p5/.ok"
ctest --preset macos-arm64-debug -R matroska_model --output-on-failure
```

Expected: test `corpus: dv_p5.mkv is Dolby Vision profile 5 ...` runs (not skipped) and passes.

| Command | Output | Date | Machine |
|---|---|---|---|
| (owed) | | | |

## AT2: `hdr10.mkv` MaxCLL/MaxFALL equal `mediainfo` (part a)

Status: **owed on the real `syn_mkv_hdr10` corpus file; run on a stand-in here.**

`syn_mkv_hdr10` (recipe 71) cannot be produced in the cloud container:
`tools/fetch_corpora.py --ids syn_mkv_hdr10` reports "not fetchable (no url, manual download or unverified hash)".
The CI corpus job builds it, and the test `corpus: hdr10.mkv MaxCLL and MaxFALL equal mediainfo` runs there.

Stand-in run (not the corpus file): a small `mkvmerge`-built Matroska with `--colour-max-cll 1000 --colour-max-fall 400`
and mastering-display options (18 144 bytes, not the corpus file's sha256), Ubuntu `mediainfo` 24.01.1-1build2
(MediaInfoLib v24.01), Ubuntu 24.04 cloud container, 2026-12-23 ~03:45Z.

```sh
mediainfo --Output=JSON hdr10.mkv | grep -E "MaxCLL\"|MaxFALL\""
  "MaxCLL":"1000",  "MaxFALL":"400"
OVT_CORPORA_DIR=/tmp/corpora ./test "corpus: hdr10.mkv*"
  All tests passed (7 assertions in 1 test case)
```

The model's `max_cll`/`max_fall` equal mediainfo's 1000 and 400. To close AT2 on the corpus file, run
`ctest --preset linux-x64-debug -R matroska_model --output-on-failure` with the CI corpus cache and add the output here.
