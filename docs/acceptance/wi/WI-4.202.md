# WI-4.202 acceptance record

## AT1: `dv_p5.mkv` is Dolby Vision profile 5 (part a)

Status: **run once on the real clip (cloud container); CI cannot fetch it until the manifest entry lands.**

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

Still owed: the `hdr_dovi_p5` manifest entry (`url`, hash, CC BY 4.0 credit) so the CI fetch builds `syn_mkv_dv_p5`;
that follows in part b or a small PR.

## AT2: `hdr10.mkv` MaxCLL/MaxFALL equal `mediainfo` (part a)

Status: **owed on the real `syn_mkv_hdr10` corpus file; run on a stand-in here.**

`syn_mkv_hdr10` (recipe 71) cannot be produced in the cloud container:
`tools/fetch_corpora.py --ids syn_mkv_hdr10` reports "not fetchable (no url, manual download or unverified hash)".
The CI corpus job builds it, but `mediainfo` is installed only in the oracle image, so the test
`corpus: hdr10.mkv MaxCLL and MaxFALL equal mediainfo` skips in CI.
It runs only where both the corpus file and `mediainfo` exist.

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

Status: **run on a stand-in file locally; skips in CI.** The test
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
