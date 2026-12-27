# WI-4.202 acceptance record

## AT1: `dv_p5.mkv` is Dolby Vision profile 5 (part a)

Status: **passed in the nightly on the real clip (2026-12-25), after a first run by hand (2026-12-23).**

Nightly run 51763255533 (schedule, 2026-12-25, main at `c18a89a5`), job `corpora-linux` (160023186483):
`hdr_dovi_p5` fetched (`ok hdr_dovi_p5`), `syn_mkv_dv_p5` generated in the oracle image (sha256
`c5747b497ec2d17bb67f995c43fe3b70ed631bfee1749c82b2419eda8e31515f`), and
`#637 corpus: dv_p5.mkv is Dolby Vision profile 5 with an mkv_blockadd_dv signal ... Passed`.
The hand run that came first follows.

Clip: `SolLevante_Netflix/BL_RPU_dvhe-05_1920x1080@24fps_0_6313.mp4` from
`DolbyLaboratories/dolby-vision-contents`, commit `957c53ac160e11ae581aa1f4fe811a8ad6cf27df`
(Git LFS, 141 871 521 bytes, sha256 `87fe0115f3002a621d2380a9f91852ef91a15854a446efe26de8744f77ef5346`, checked).
Licence CC BY 4.0 (Netflix; modified by Dolby), per "SolLevante by Netflix.docx" in the same folder; Karl OK'd use in
containers and CI 2026-12-23. The clip is not committed to the repo.

```sh
curl -o dv5.mp4 https://media.githubusercontent.com/media/DolbyLaboratories/dolby-vision-contents/957c53ac160e11ae581aa1f4fe811a8ad6cf27df/SolLevante_Netflix/BL_RPU_dvhe-05_1920x1080@24fps_0_6313.mp4
mkvmerge --no-date --deterministic 1 -o $OVT_CORPORA_DIR/syn_mkv_dv_p5/dv_p5.mkv dv5.mp4   # mkvmerge v82.0
mkvinfo dv_p5.mkv   # Block addition ID type: 1685480259 (dvcC), extra data 0x01 0x00 0x0a 0x1d ...
OVT_CORPORA_DIR=/tmp/corpora ./test "corpus: dv_p5.mkv*"
  All tests passed (4 assertions in 1 test case)
```

Date 2026-12-23 05:09Z, Ubuntu 24.04 cloud container, tree at `6b900b0` (matroska_model_test built with the mini
g++ script, not the CMake preset). `0x0a` gives `dv_profile` 5, `0x1d` gives level 6 (`dv_level` is not asserted).

The manifest entry (`hdr_dovi_p5`) and the `syn_mkv_dv_p5` recipe are on main (#1311 follow-up), so CI builds the
file itself.

## AT2: `hdr10.mkv` MaxCLL/MaxFALL equal `mediainfo` (part a)

Status: **passed in the nightly on the corpus file (2026-12-25) after the recipe fix (#1526); stand-in run below.**

Nightly run 51763255533 (main at `c18a89a5`, job 160023186483): `#1067 corpus: hdr10.mkv MaxCLL and MaxFALL equal
mediainfo --Output=JSON ... Passed`. The 12-24 nightly failed this test because mkvmerge did not copy the HDR10
statics into the Matroska `Colour` element (they were only in the HEVC SEI); recipe 71 now passes them explicitly
(#1526), and `syn_mkv_hdr10_sei_only` keeps the old build for WI-4.217.

Stand-in run in the cloud container, which could not produce `syn_mkv_hdr10` (recipe 71):
`tools/fetch_corpora.py --ids syn_mkv_hdr10` reports "not fetchable (no url, manual download or unverified hash)".
The CI corpus job builds it. In the nightly the test runs with the runner's own `mediainfo` (it failed on 12-24 and
passed on 12-25, see above); the stand-in run below is from before that.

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
`ctest --preset linux-x64-debug -R matroska_model --output-on-failure` in the oracle image (or any machine with
`mediainfo` and the `syn_mkv_hdr10` corpus file) and add the output here.

## AT3 (part b): `lacing_xiph.webm` frames equal `mkvinfo -v -v -z`

Status: **passed in the nightly of 2026-12-26 with the pinned `mkvinfo` v82.0 (job 160542945670).** The test
`corpus: lacing_xiph.webm frames equal the mkvinfo -v -v -z listing` needs `mkvinfo`, which only the oracle image has,
so it skips in the CI lanes that lack that image. It runs where both the corpus file and `mkvinfo` exist.

Local run, 2026-12-23, Ubuntu 24.04 cloud container, distribution `mkvinfo`, tree at the head of the part-b PR
(`matroska_model_test` built with the mini g++ script, not the CMake preset). The file is the output of the recipe 71
steps for `syn_webm_lacing_xiph`, run by hand:

```sh
ffmpeg -y -f lavfi -i sine=f=440:d=3 -c:a libopus -b:a 64k -f webm sine_opus.webm
python3 tools/make_mkv_lacing.py --lacing xiph --frames-per-block 4 --input sine_opus.webm syn_webm_lacing_xiph.webm
sha256sum syn_webm_lacing_xiph.webm
  0726ea47ecb041af219c9b8b75150e08e6ca5869631b9c127b2b605a08903200
```

That hash is **not** the manifest's (`e54ae954...a1a3`): this container's ffmpeg/libopus encode differently, so the
tested file is a **stand-in**, not the manifest file. The comparison is structural (every frame's offset and size
against mkvinfo), so it does not depend on the exact bytes, but the manifest file itself has not been run.

```sh
OVT_CORPORA_DIR=/tmp/corpora ./test "[matroska]"
  All tests passed (4444 assertions in 18 test cases)
```

That run includes the `lacing_xiph.webm` comparison and the same comparison for `mkv_test1`, `2`, `3`, `5`, `6` and
`8` (offset and size of every frame, per track). `test4.mkv` and `test7.mkv` have unit tests instead (frame counts
1642/3762 and 864/1691 equal `mkvinfo`'s counts; no oracle comparison of offsets).

Owed: run the same test in the oracle image on the manifest's `syn_webm_lacing_xiph` file and add the output here.

## AT3 evidence of 2026-12-25 (WI-4.203 follow-up)

Why the nightly skips it: `corpora-linux` exposes only `ffprobe` from the oracle image (a `docker run` wrapper on
`PATH`); `mkvinfo` is not on the hosted runner, so `tool_exists("mkvinfo")` is false. The nightly of 12-25 (job
160023186483) shows `#313`, `#491` and `#928` as `Skipped`. A change that wraps `mkvinfo` and `mediainfo` the same
way is ready (`/mnt/project-files/patches/wi-4.202/nightly-oracle-tools-mkvinfo-mediainfo.patch`); it waits for the CI
workflow PRs. Until a nightly runs it, the evidence is the local run below.

Local run, 2026-12-25, Ubuntu 24.04 cloud container, `mkvinfo` v82.0 (the oracle image's version, `mkvmerge` 82.0),
tree at `588d22e` plus the same sources. The inputs `mkv_test1` to `mkv_test8` are the manifest files (sha256 of each
checked against `tests/corpora/manifest.json`); the lacing file is the stand-in described above.

```sh
mkvinfo --version
  mkvinfo v82.0 ('I'm The President') 64-bit
OVT_CORPORA_DIR=/tmp/corpora ./test "[needs-oracle:mkvinfo]"
  All tests passed (84 assertions in 3 test cases)
```

The three cases are the track listing of every Matroska test file, the frames of `mkv_test1`, `2`, `3`, `5`, `6`,
`8` and the lacing file, and the damaged `test7`. WI-4.203 adds the same comparison as committed goldens
(`tests/golden/ebml/mkv_test*.mkvinfo-frames.txt`), which run without `mkvinfo` in every lane.

Nightly run 51925661955 (schedule, 2026-12-26, main at `1f67976f`), job `corpora-linux` (160542945670), after #1641
put `mkvinfo` and `mediainfo` from the oracle image on `PATH` (`mkvinfo v82.0`, `MediaInfoLib - v24.01` in the step
log).
The tests that skipped on 12-25 now run and pass:

- `#896 the model of every Matroska test file lists the tracks mkvinfo lists ... Passed` (was `#313`, Skipped)
- `#965 the Matroska test files' frames equal the mkvinfo listing ... Passed` (was `#491`, Skipped)
- `#503 lacing_xiph.webm frames equal the mkvinfo -v -v -z listing ... Passed` (was `#928`, Skipped), on the file the
  oracle image generated, not the stand-in
- `#793 test7 (damaged file) equals mkvinfo on every element it reports as valid ... Passed`
- `#689 hdr10.mkv MaxCLL and MaxFALL equal mediainfo --Output=JSON ... Passed`, now with the oracle `mediainfo` 24.01
- `#579` and the `mkvinfo goldens` cases (WI-4.203) `... Passed`

AT3 is closed. The job itself is red for other tests (ISOBMFF corpus, metrics and syntax cases). Two demux tests are
among them:
`demux_check: every corpus MP4 gives the diagnostics of match_tracks` and the demux packet-position parity test. Both
cover MP4, IVF, ES and Y4M files only, not Matroska; no Matroska test fails.
