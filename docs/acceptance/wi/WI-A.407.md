# WI-A.407 acceptance record

WI-A.407 reads the code values under the cursor on a GLES pl_gpu. Where a plane texture is not host readable or not
R8/R16 UNORM (GLES without the readback probe, and the R16F planes of WI-A.411), the §10.5.7 probe window goes through
a copy pass (render/src/gl/probe_readback.cpp) that writes each sample's code as two bytes into an RGBA8 target, two
samples per texel, so a 64x64 window is 8 KB. The RGBA8 target instead of R16/R32UI is spec-question #2003.

## Automated (CI)

| AT | Test |
| --- | --- |
| 1. The Y/U/V codes under the cursor equal the decoded picture's | `render_test_pick_gles: 10-bit codes under the cursor equal the CPU copy (WI-A.407 AT1)` (gles, gles_r16 and Vulkan lanes, copy forced), `R16F planes give their codes, not their half-float bits`, `8-bit codes through the copy`, `a picture smaller and narrower than the window, odd sizes`, `12- and 16-bit codes through the copy, or refused on the R16F lane`; on a device `ProbeCodesTest`, record below |
| 2. 300 cursor moves keep the §10.5.7 budget (≤ 8 KB per plane download, re-download only past 32 samples) | `render_test_pick_gles: 300 cursor moves keep the §10.5.7 download budget (WI-A.407 AT2)` |

## AT1 on devices (record)

```sh
adb shell am instrument -w -e class org.openvideotools.studio.ProbeCodesTest <runner>
adb logcat -d -s OVT_PROBE_AT
```

`OvtNativeTest.probeCodes` makes a GLES context of its own, uploads a 256x128 10-bit PQ BT.2020 ramp and picks every
sample. Each run logs two lines: `force_half=0` (the device's own plane format) and `force_half=1` (the R16F fallback
forced). `ProbeCodesTest` fails unless `wrong=0`, `error=` is empty and `window_bytes` is at most 8192.

Run on 2026-12-30 on the Mac Mini (M4) runner, debug APK (foss, arm64) of PR #2004's first commit on main 3ed3638.

| Device | GL (from the line) | force_half=0 | force_half=1 |
| --- | --- | --- | --- |
| Android emulator ovt-api36-arm64, `-gpu swiftshader_indirect` | OpenGL ES 3.1 (ANGLE 2.1.1), compute no, r16 no, subnormals yes | samples=32768 wrong=0 window_bytes=8192 downloads=1025 (R16F: no R16) | the same (R16F) |
| Pixel Fold (Android 17), unfolded | OpenGL ES 3.2 v1.r54p3, compute no, r16 yes, subnormals yes | samples=32768 wrong=0 window_bytes=8192 downloads=1025 (R16 UNORM) | the same (R16F) |

Both devices report `centre_nits=732.40` on both lines and `ProbeCodesTest` OK (1 test). The emulator's `-gpu host`
mode does not boot on the Mini (no ES 3), as in earlier runs. The commit after the run (12- and 16-bit host tests)
changes no Android or render source.

## AT1 in the app (record)

On the emulator, with `syn_h265_main10_pq_hdr.mp4` (10-bit HEVC PQ) open, a long-press in the picture shows

```text
Probe x 952 y 518 · Y 629 U 293 V 685 · 2572…
```

in the status bar: the codes and the start of the nit tail (WI-1.474b). At the 1280 dp panel layout the tail is cut off
with an ellipsis; that layout issue is #2008, outside this WI. Screenshot of the status bar strip (app window only):
the Mini's `wi-A407-emu-statusbar.png` of 2026-12-30, not committed.
