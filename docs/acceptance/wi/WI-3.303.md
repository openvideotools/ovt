# WI-3.303 acceptance record (parts a, b and c)

Machine: cloud container, Ubuntu 24.04 x86_64 (4 vCPU Xeon 2.1 GHz), GCC 13.3 (debug) and clang 18 (ASan/UBSan),
system packages plus flatbuffers 25.2.10 and libvmaf 3.0.0 built from source. Date: 2026-12-24. Spec version:
1.0-rc118. CI ran the same tests on every platform for #1328 (part a), #1382 (part b) and #1439 (part c).

Every acceptance test is automated. All of them are in binary `ovt_tests_metrics`, except part c AT2, which is in
`ovt_tests_render_eetf`.

| Part | Acceptance test | Test |
|---|---|---|
| a | 1. PQ E' = 0.5081 is 100 ± 0.1 cd/m² | `metrics_domain_pq_eotf: E' = 0.5081 is 100 cd/m^2 (WI-3.303 AT1)` |
| a | 2. HLG E' = 0.75 at Lw = 1000 is 203 cd/m² within 1 % | `metrics_domain_hlg_ootf: HLG 0.75 at Lw = 1000 is 203 cd/m^2 (WI-3.303 AT2)` |
| a | 3. PU21 anchors of §9.2.5 (e) | `metrics_domain_pu21_anchors: the asserts of section 9.2.5 (e) (WI-3.303 AT3)` |
| a | 4. 10 000 ICtCp triples within 1e-4 of `domain_ref.py` | `metrics_domain_ictcp_oracle: 10 000 random triples vs domain_ref.py (WI-3.303 AT4)` |
| a | 5. transfer 16 with MDCV 4000 resolves to `pq_4000` | `metrics_domain_display_model: presets and auto resolution (WI-3.303 AT5)` |
| b | 1. 4:2:0 pair reaches step 7 as 4:4:4 float RGB, recorded in `applied` | `pipeline_domain AT1: chroma_upsample = auto brings RGB-like domains to 4:4:4 and records it` |
| b | 2. matrix-10 reference through pu21 within 1e-4 of `domain_ref.py` | `pipeline_domain AT2: a matrix-10 reference through pu21 matches domain_ref.py` |
| b | 3. `hlg_1000` at peak 2000 echoes γ ≈ 1.326 | `pipeline_domain AT3: hlg_1000 at peak 2000 echoes gamma 1.326 into the normalization` |
| c | 1. 8-bit BT.709 fixture within ±1 of pinned FFmpeg rgb24 | `metrics_model_rgb AT1: an 8-bit BT.709 limited fixture is within 1 of FFmpeg rgb24` |
| c | 2. BT.2390 EETF within 1e-4 PQ of `pl_tone_map_bt2390`, peaks 1000 and 4000 | `render_eetf_oracle: BT.2390 EETF vs pl_tone_map_bt2390 for peaks 1000 and 4000 (WI-3.303c AT2)` |
| c | 3. 10 000 PQ and 10 000 HLG triples vs `domain_ref.py model_rgb` | `metrics_model_rgb AT3: 10 000 PQ and 10 000 HLG triples match domain_ref.py model_rgb` |
| c | 4. SDR BT.709 R'G'B' is the identity before rounding | `metrics_model_rgb AT4: SDR BT.709 R'G'B' is the identity before rounding` |

Results on this machine: all 16 `[domain]` cases pass (8 023 assertions). Part c measured values: AT1 51 of 12 288
codes differ by 1, none by more; AT2 max |Δ| 7.3e-7 PQ (built against libplacebo 6.338; CI builds v7.349.0); AT3
worst pre-rounding error 5.7e-4 (PQ) and 5.2e-4 (HLG) in 255·E', with 13 and 25 values within 1e-3 of a .5 tie
skipped and no rounded code differing.

## AT1 golden with the pinned FFmpeg (#1441)

The part c AT1 golden `core/tests/metrics/golden/model_rgb_bt709_rgb24_ffmpeg.json.gz` was first made with the
container's FFmpeg 6.1.1. It was regenerated with the pin of `tests/oracles/ORACLE_VERSIONS.md`: FFmpeg n7.1.1, commit
`db69d06eeeab4f46da15030a80d539efb4503ca8`, cloned from github.com/FFmpeg/FFmpeg and built with only what the
command needs (assembly on, as in the oracle image):

```console
$ git clone --depth 1 --branch n7.1.1 https://github.com/FFmpeg/FFmpeg.git ff711 && cd ff711
$ git rev-parse HEAD
db69d06eeeab4f46da15030a80d539efb4503ca8
$ ./configure --disable-everything --disable-doc --disable-network --disable-autodetect \
    --enable-protocol=pipe,file,fd --enable-demuxer=rawvideo --enable-decoder=rawvideo \
    --enable-encoder=rawvideo --enable-muxer=rawvideo --enable-filter=scale,format,null --enable-swscale && make
$ ./ffmpeg -hide_banner -version | head -1
ffmpeg version n7.1.1 Copyright (c) 2000-2025 the FFmpeg developers
$ tests/oracles/domain_ref.py rgb24-ffmpeg --ffmpeg ff711/ffmpeg \
    -o core/tests/metrics/golden/model_rgb_bt709_rgb24_ffmpeg.json.gz
```

All 12 288 codes are identical to the 6.1.1 output. Only the file's `ffmpeg_version` string changes. swscale's
`yuv444p` → `rgb24` path with `accurate_rnd` did not change between the two releases for this input.
