# SI/TI (`si_ti`)

The `si_ti` metric computes ITU-T P.910 Spatial Information (SI) and Temporal Information (TI) on the luma plane. It
is a no-reference metric (`kind = NoReference`), registered in-tree by `core/src/metrics/kernels/si_ti.cpp`. The
specification is chapter 9 §9.4.9 (`docs/spec/09-metrics.md`); this page records what the implementation does where
the two oracles it is checked against fix a detail the spec leaves open (spec question #1378).

Options: `{"definition": "2008" | "2023", "domain": "pq" | "pu21"}`; the defaults are `2023` and `pq`. Per frame the
values are `[si, ti]` (`ti` is NaN for the first frame). `finish()` returns `[si_max, ti_max, si_mean, ti_mean]`; the
TI mean and maximum run over frames 1 to N-1.

## Common steps

SI of a frame is the population standard deviation of the Sobel gradient magnitude `sqrt(Gx² + Gy²)` over the interior
pixels (the 1-pixel border is excluded). TI of a frame is the population standard deviation of the sample-by-sample
difference to the previous frame, over the whole frame. The sequence values are the maximum and the mean over frames.

## 2008 definition (oracle: FFmpeg `siti`)

The luma plane is taken at 8 bits (deeper samples are shifted right by `bit_depth - 8`). When the colour description
is not full range, the 8-bit value is expanded to full range as FFmpeg's `vf_siti.c` does:
`255 * clamp(Y - 16, 0, 219) / 219` in integer arithmetic. SI and TI are then computed on these integers and not
scaled further. FFmpeg 6.1.1 `libavfilter/vf_siti.c`, `convert_full_range()` (l. 153-166), `convolve_sobel()` (l. 169-212)
and `calculate_motion()` (l. 214-249) are the reference; FFmpeg computes a 10-bit clip on its native samples (4 times the
8-bit values), so the oracle feeds it the clip already shifted to 8 bits.

## 2023 definition (oracle: siti-tools 0.6.0)

Each luma code value is normalised to `[0, 1]`, converted to display luminance (SDR and HLG) or kept as the PQ signal
(PQ), re-encoded with the PQ OETF or PU21, and SI and TI are computed on the result and multiplied by 255. The mode comes
from the colour description: `transfer` 16 is `hdr10`, 18 is `hlg`, everything else is `sdr`; `full_range` selects the
normalisation. A PQ stream is used as the signal itself for both domains (siti-tools: "we are already in PQ domain"),
so on a PQ stream the `pu21` domain gives the PQ-domain numbers. Every number below is quoted from
`siti_tools/siti.py` of siti-tools 0.6.0, the version pinned in `tests/oracles/requirements.txt`.

| Constant | Value | siti-tools 0.6.0 reference | OVT symbol (`si_ti.cpp`) |
| --- | --- | --- | --- |
| SDR gamma | 2.4 | `siti_tools/siti.py:97` | `kSdrGamma` |
| SDR black luminance `l_min` | 0.1 cd/m² | `siti_tools/siti.py:98` | `kSdrLMin` |
| SDR peak luminance `l_max` | 300 cd/m² | `siti_tools/siti.py:99` | `kSdrLMax` |
| HLG black luminance `l_min` | 0.01 cd/m² | `siti_tools/siti.py:100` | `kHlgLMin` |
| HLG peak luminance `l_max` | 1000 cd/m² | `siti_tools/siti.py:101` | `kHlgLMax` |
| Limited range, 8 bit | 16 to 235 | `siti_tools/siti.py:105` | `limited_range()` |
| Limited range, 10 bit | 64 to 940 | `siti_tools/siti.py:106` | `limited_range()` |
| Limited range, 12 bit | 256 to 3760 | `siti_tools/siti.py:107` | `limited_range()` |
| Limited-range normalisation | `(Y - lo) / (hi - lo)` | `siti_tools/siti.py:545` | `normalise()` |
| Full-range normalisation | `Y / (2^bit_depth - 1)` | `siti_tools/siti.py:548` | `normalise()` |
| SDR display model | `(l_max - l_min) * V^gamma + l_min`, `V` clamped to `[0, 1]` | `siti_tools/siti.py:357` | `value_2023()` |
| BT.1886 input clamp | `[0, 1]` | `siti_tools/siti.py:285` | `value_2023()` |
| PQ branch (`hdr10`) | no conversion | `siti_tools/siti.py:633` | `value_2023()` |
| HLG constant `a` | 0.17883277 | `siti_tools/siti.py:487` | `kHlgA` |
| HLG constant `b` | 0.02372241 | `siti_tools/siti.py:488` | `kHlgB` |
| HLG constant `c` | 1.00429347 | `siti_tools/siti.py:489` | `kHlgC` |
| HLG system gamma (`l_max <= 1000`) | 1.2 | `siti_tools/siti.py:491` | `kHlgGamma` |
| HLG curve | `V²/3` up to 0.5, else `exp((V - c)/a) - b` (no division by 12) | `siti_tools/siti.py:495` | `value_2023()` |
| HLG display model | `(l_max - l_min) * E^gamma + l_min` | `siti_tools/siti.py:503` | `value_2023()` |
| PQ OETF `m` | 78.84375 | `siti_tools/siti.py:370` | `pq_inverse_eotf()` |
| PQ OETF `n` | 0.1593017578125 | `siti_tools/siti.py:371` | `pq_inverse_eotf()` |
| PQ OETF `c1` | 0.8359375 | `siti_tools/siti.py:372` | `pq_inverse_eotf()` |
| PQ OETF `c2` | 18.8515625 | `siti_tools/siti.py:373` | `pq_inverse_eotf()` |
| PQ OETF `c3` | 18.6875 | `siti_tools/siti.py:374` | `pq_inverse_eotf()` |
| PU21 mode | `banding` | `siti_tools/siti.py:96` | `kPu21P` |
| PU21 `p[0]` to `p[6]` | 1.070275272, 0.4088273932, 0.153224308, 0.2520326168, 1.063512885, 1.14115047, 521.4527484 | `siti_tools/siti.py:400` | `kPu21P` |
| PU21 `p_min` | -1.5580e-07 | `siti_tools/siti.py:409` | `kPu21Min` |
| PU21 `p_max` | 520.4673 | `siti_tools/siti.py:410` | `kPu21Max` |
| PU21 formula | `p6 * (((p0 + p1*L^p3) / (1 + p2*L^p3))^p4 - p5)` | `siti_tools/siti.py:455` | `pu21_oetf()` |
| PU21 scaling | `(V - p_min) / (p_max - p_min)` | `siti_tools/siti.py:467` | `pu21_oetf()` |
| SI/TI output scale | 255 | `siti_tools/siti.py:519` | `unit` in `si_ti_score()` |

The PQ OETF is `pq_inverse_eotf()` of `core/src/metrics/normalize/transfer.cpp` (WI-3.303), whose constants are the
ST 2084 values quoted above. The PU21 constants are not the §9.2.5 `banding_glare` ones used by `pu21_psnr`.

siti-tools 0.6.0 raises "Invalid mode specified for PU21" for its own default `Pu21Mode.BANDING`, because it compares the
mode with the string `"banding"` (l. 399). The oracle script `tests/oracles/run_siti_tools.py` passes the string.

## Oracles and goldens

| Oracle | Script | Golden | Tolerance |
| --- | --- | --- | --- |
| FFmpeg `siti` (2008) | `tests/oracles/run_ffmpeg_siti.py` | `core/tests/metrics/golden/si_ti_ffmpeg.json` | 1e-3 on the 6-decimal sequence values; 0.0051 on the 2-decimal per-frame values |
| siti-tools 0.6.0 (2023) | `tests/oracles/run_siti_tools.py` | `core/tests/metrics/golden/si_ti_siti_tools.json` | 1e-6 (acceptance: 1e-3) |

The checked-in FFmpeg golden was made with Ubuntu's FFmpeg 6.1.1 (`ffmpeg_version` in the file), not the 7.1.1 pinned
in the oracle image (`tests/oracles/ORACLE_VERSIONS.md`). `libavfilter/vf_siti.c` is the same in n6.1.1 and n7.1.1
apart from two `#include` lines (checked by `diff`). The `box_8full_2008` case marks the clip full range
(`XCOLORRANGE=FULL` in the Y4M header), so it exercises the path without the expansion.

Both scripts build the same synthetic clips from `tests/oracles/siti_clips.py` (64 x 48, 8 frames; the C++ test mirrors
the integer formulas), so the goldens need no media. The case table, with the clip, bit depth, transfer, range, definition
and domain of each case, is in that file and in `core/tests/metrics/test_metrics_si_ti.cpp`.

`tools/check_doc_refs.py docs/si_ti.md` checks that every row of the constants table above carries a
`siti_tools/siti.py:<line>` reference, and `tools/tests/test_check_doc_refs.py` runs it on this page.
