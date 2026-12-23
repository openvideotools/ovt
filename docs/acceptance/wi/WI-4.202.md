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
