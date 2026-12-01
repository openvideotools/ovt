# WI-1.215 acceptance record

## Owed real-file runs

AT2 (Pixel camera `.mp4`) has a synthetic `©xyz` test that runs on every CI platform. Its real-file half is
`misc_pixel_motion_photo: ©xyz equals ffprobe's location tag to 4 decimals (AT2)` in
`core/tests/container/decoders_udta_test.cpp`, tagged `[needs-corpus][slow]`. The corpus entry is a `manual_download`
maintainer capture with no file in the manifest yet, so the test skips everywhere. Owed once the capture is placed in
the corpus cache: run `ovt_tests_container "misc_pixel_motion_photo*"` with `OVT_REQUIRE_CORPORA=1` and record the
command, output, date and machine here.

AT1 `trkn` "3/12" on `syn_m4a_itunes` waits on spec question #936 (recipe 70 sets no track tag). The `trkn`
derivation is asserted on a hand-built `ilst` on every CI platform.

## Mini commands (manual, corpus lanes skip in hosted CI)

Generate the synthetic corpora in the pinned oracle image, then run the corpus tests:

```sh
python3 -I tests/corpora/synthetic/generate.py --only syn_m4a_itunes --out ~/wi1215/corp --check
python3 -I tests/corpora/synthetic/generate.py --only syn_mp4_nero_chapters --out ~/wi1215/corp --check
OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=~/wi1215/corp ctest --preset macos-arm64-debug \
  -R "syn_m4a_itunes|syn_mp4_nero_chapters" --output-on-failure
```

AT3 oracle named by the spec (`MP4Box -info`): the test compares with `ffprobe -show_chapters`, which reads the same
`chpl`. For the MP4Box record, on the Mini in the oracle image:

```sh
MP4Box -info ~/wi1215/corp/syn_mp4_nero_chapters/syn_mp4_nero_chapters.mp4 | grep -i -A8 chapter
ffprobe -v error -show_chapters -of csv=p=0 -show_entries chapter=start_time \
  ~/wi1215/corp/syn_mp4_nero_chapters/syn_mp4_nero_chapters.mp4
```

Both lists of chapter start times must agree with the `chapters/chapter[i]/start_time` fields (100 ns ticks / 1e7).
