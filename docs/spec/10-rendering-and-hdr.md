# 10 — Rendering, colour management and HDR

> **Scope.** This chapter specifies `libovt-render` (`/render/`, LGPL-2.1-or-later): the `VideoSurface` that draws decoded pictures with libplacebo (ADR-005), the overlay renderer (grids, motion-vector arrows, heatmaps, labels, picking), the per-platform HDR output paths (ADR-004, ADR-014), the per-plane and diagnostic views, and the GPU-side HDR measurements. It conforms to the backbone (§0.5 names, §0.6.4 interface, §0.7 budgets). The GUI that drives it is specified in Chapter 11; the CLI entry points (`ovt render`, `ovt hdr --measure`) in Chapter 12.
>
> **Reader.** An implementer who knows C++20 and basic GPU programming but not colour science. Every colour-science term is in the Glossary (Chapter 2) or in §11 below.

---

## 10.1 Goals and architecture

### 10.1.1 Requirements realised by this chapter

Requirement ids are defined only in chapter 04 (§4.5 BLK, §4.6 PLN, §4.7 HDR, §4.9 GUI, §4.15 NFR). Each row copies chapter 04's sentence, names where this chapter realises it, and gives the acceptance test this chapter adds on top of chapter 04's. Two requirements this chapter needed were added to chapter 04 as FR-HDR-101 and FR-PLN-101.

| Id | Chapter 04 requirement (verbatim) | Realised in | Chapter 10 acceptance test |
|---|---|---|---|
| **FR-HDR-003** | On an HDR-capable display, `VideoSurface` MUST output PQ content without tone mapping when the display headroom allows (content MaxCLL ≤ display peak) and MUST output HLG via the BT.2100 OOTF with system gamma `1.2 + 0.42 · log10(L_W / 1000)` for the display peak `L_W`, with `ToneMap::Auto` selecting the §10.3.4 default curve (the libplacebo spline with contrast recovery and no peak detection, not BT.2390) when the display peak is below content peak (#1096, #1985). | §10.3.2, §10.3.4, §10.4, WI-1.403, WI-1.406, WI-4.450, WI-A.401, WI-A.401b | Given `tests/corpora/patterns/pq_patches_1000.mp4` (id `syn_pat_pq_patches_1000`), When rendered in NATIVE mode on a display with ≥ 1000-nit headroom, Then a colorimeter reads the 203-nit patch within ±10 % of the system UI white and the 1000-nit patch at (4.9 ± 0.5) × the 203-nit patch (ratios: macOS EDR scales absolute luminance with the brightness setting); on Linux and Android, where `DisplayCaps.sdr_white_nits` is known, additionally 1000 ± 50 nits absolute. |
| **FR-HDR-004** | `VideoSurface` MUST offer the tone-mapping functions `Auto`, `BT2390`, `BT2446A`, `Spline`, `Clip` and `None` (`ovt::render::ToneMap`), the gamut-mapping modes `perceptual`, `relative`, `saturation`, `clip`, and MUST expose the selected function and the display peak in the status bar. | §10.2.3, §10.3.4, WI-1.403 | Given `pq_patches_1000.mp4` and `ToneMap::Clip` with `clip_nits = 500`, When rendered to `Rgba8Srgb`, Then the 1000-nit and 4000-nit patches have identical RGB. |
| **FR-HDR-006** | `VideoSurface::measure()` MUST compute per frame in linear light: MaxCLL (max over samples of max(R,G,B) in cd/m²), FALL (mean of max(R,G,B)), the 99.99th percentile luminance, and MUST accumulate MaxFALL over the frames viewed, using the PQ EOTF (ST 2084) or HLG inverse OETF + OOTF, with the result shown in the HDR panel and exported by `ovt hdr --measure` (chapter 12 §12.2.11). | §10.7, WI-4.452, WI-4.457 | Given `pq_patches_1000.mp4` frame 0 (patches at 1/100/203/1000/4000/10 000 nits), When `measure()` returns valid, Then `max_cll_nits` = 10 000 ± 1 % and `fall_nits` equals the area-weighted mean of the patch nits in `pq_patches_1000.expected.json` ± 1 %. |
| **FR-HDR-007** | When the display is SDR, OVT MUST still accept HDR input and MUST label the picture region with a persistent, non-modal badge `Tone-mapped (<function>, 203 → <peak> nit)` naming the tone-map function the renderer actually applies (`ToneMap::Auto` is shown as its resolved §10.3.4 curve, so the default reads `Tone-mapped (Spline, 203 → 100 nit)`; `BT2390` selected reads `Tone-mapped (BT.2390, 203 → 100 nit)`) and the mapping from the 203 cd/m² reference white (BT.2408) to the target peak, so that users never mistake tone-mapped output for true HDR (#1096). | §10.1.2 (EMBEDDED mode), §10.3.4; badge drawn by chapter 11 §11.3.2 | Given an SDR display and a PQ stream, When rendered, Then `active_encoding() == Srgb8` and `DisplayCaps.hdr_active == false` (the GUI derives the badge from these). |
| **FR-HDR-008** | Dithering to the output bit depth MUST be applied in `VideoSurface` (blue-noise, libplacebo `pl_dither_params`) for every output, and the output format MUST be 10-bit or FP16 on HDR surfaces (macOS: `MTLPixelFormatRGBA16Float` with `extendedLinearSRGB` or `bgr10a2Unorm` with ITU-R 2100 PQ; Android: `RGBA_1010102` / `RGBA_FP16` with `ADATASPACE_BT2020_PQ`/`BT2020_HLG`). | §10.3.2, §10.3.5, §10.4.1, §10.4.3 | Given a 10-bit grey ramp rendered to `Rgba8Srgb` with `dither = true` and `false`, When compared, Then the dithered output has no run of ≥ 8 identical consecutive values along the ramp while the undithered one has. |
| **FR-HDR-010** | The picture region MUST offer HDR scopes as toggleable panels rendered from the linear-light texture: false colour with the bands `<1`, `1–100`, `100–203`, `203–1000`, `1000–4000`, `>4000` cd/m² and a legend; luminance waveform with a logarithmic nit axis from 0.0001 to 10 000; vectorscope in BT.2020 with BT.709 and P3 gamut triangles; gamut-clip overlay marking samples outside BT.709 (or P3, selectable); histogram in PQ code values. | §10.7.5–§10.7.8, WI-4.453, WI-4.454 | Given the PQ patches, When false colour is on, Then each patch is uniformly its band colour (golden `false_color_patches.png`). |
| **FR-HDR-011** | Static HDR metadata (ST 2086 primaries/white/luminance, CTA-861.3 MaxCLL/MaxFALL) MUST be passed to the display surface when it is HDR (macOS `CAEDRMetadata.hdr10`; Android `ANativeWindow` SMPTE2086/CTA861.3 metadata via `AHardwareBuffer`/EGL `EGL_EXT_surface_SMPTE2086_metadata`; Linux Wayland `image_description` in phase 4), and MUST be re-sent when the stream changes. | §10.3.6, §10.4.1, §10.4.3, WI-1.411 | Given a PQ source with MDCV 1000/0.005, When hinted, Then the `pl_color_space` passed to `pl_swapchain_colorspace_hint` has `hdr.max_luma == 1000`, `hdr.min_luma == 0.005`. |
| **FR-HDR-012** | HDR10+ (ST 2094-40) per-frame metadata, when present, MUST be passed to libplacebo as `pl_hdr_metadata.scene_max/scene_avg/ootf` so that tone mapping follows the signalled per-scene values, and the HDR panel MUST indicate `dynamic metadata in use`. | §10.3.6, WI-4.455 | Given the three ST 2094-40 sample payloads, When parsed, Then the fields equal FFmpeg's `AVDynamicHDRPlus` dump. |
| **FR-HDR-013** | Dolby Vision profile 5 and 8 RPUs MUST be parsed by the playback path (FFmpeg `AV_FRAME_DATA_DOVI_METADATA`) and applied by libplacebo to produce PQ output, and when the RPU cannot be applied the stream MUST still render as the base layer with diagnostic `DEC-HDR-0002` (Info; registry chapter 7 §7.9.4). | §10.3.7, WI-4.456 | Given the DV P8 corpus sample, When rendered to `SdrPng8` with BT2390, Then the mpv parity gate of §10.9.2 item 3 passes; given profile 7, Then `RND-0030` is raised once. |
| **FR-HDR-014** | Overlays (grids, arrows, labels, heat maps) MUST be composited at the SDR reference white (203 cd/m² on PQ/HLG surfaces, `sdr_white_nits` from `DisplayTarget`) so that overlay colours do not change brightness when the display switches between SDR and HDR modes. | §10.5, WI-2.431 | Given a PQ target, When the overlay layer contains white, Then the measurement texture reads 1.0 (= 203 nits) at that pixel. |
| **FR-PLN-001** | The picture region MUST offer plane modes `YUV` (colour-converted), `Y`, `U`, `V` and `Grey` (Y with the content transfer applied), selected by keys `1`–`4` and `5`, where `U`/`V` modes show the chroma plane upsampled to luma resolution with nearest-neighbour sampling and a neutral mid-grey mapping of the achromatic value (`128 << (bit_depth − 8)`). | §10.6.1, WI-1.408 | Given a 4:2:0 10-bit frame and plane mode U at zoom 32×, When rendered, Then each chroma sample is a 64×64 device-pixel square (chroma is half resolution) with its decimal value drawn centred. |
| **FR-PLN-002** | Plane views MUST operate on the decoded samples at native bit depth (8, 10 or 12) uploaded as `R8`/`R16` textures (ADR-005), MUST NOT round-trip through an 8-bit RGB conversion, and the GUI MUST show the sample value under the cursor in the status bar as `Y=<v> U=<v> V=<v>` (decimal or hex per the `H`/`D` toggle) with the 10/12-bit value, not a scaled 8-bit value. | §10.2.1, §10.3.1, §10.6.3, WI-1.401, WI-2.435 | Given a 10-bit frame with luma code 512 and `raw_code_values`, When plane mode Y is rendered to `Rgba8Srgb`, Then the output grey is 128 and `Pick.code[0] == 512`. |
| **FR-PLN-003** | When zoom ≥ 24 screen pixels per luma sample, the picture region MUST draw each sample's numeric value inside its square for the current plane (luma for `YUV`/`Y`/`Grey`; chroma at chroma resolution for `U`/`V`), in dec or hex per the `H`/`D` toggle, and MUST use nearest-neighbour magnification (no interpolation) at any zoom > 1×. | §10.6.2, WI-1.409, WI-2.433 | Given zoom 32 on an 8-bit frame, When rendered, Then golden `labels_zoom32.png` matches. |
| **FR-PLN-005** | The picture region MUST display any `PlaneStage` present in the current `FrameAnalysis` (`Reconstruction`, `Prediction`, `Residual`, `PreDeblock`, `PreSaoOrCdef`, `PreLoopRestoration`) with the same plane modes, where `Residual` is shown with a signed-to-unsigned offset of `1 << (bit_depth − 1)` and a user gain of 1–16×. | §10.2.1 (`Picture` built by the host from the `PlaneRef` blob), §10.6.1 | Given a `Residual` plane of all zeros at 10-bit, When shown as plane mode Y with gain 1, Then every output pixel is mid-grey (128). |
| **FR-PLN-007** | The picture region MUST support the compare modes of chapter 10 §10.2.4 between surface slots A and B (`VideoSurface::set_compare`): `Single`, `SideBySide`, `Split` (`H`/`V`, draggable divider), `Overlay`, `Difference` (\|A−B\| with gain 1–64× via `[`/`]`, optional per-plane selection and false-colour mapping) and `Flicker`; `C`/`Shift+C` cycle the mode and `X` swaps A and B (chapter 11 §11.4.3). | §10.2.4, §10.6.4, WI-1.410 | Given A and B identical, When `Difference` with gain 32, Then all output pixels are 0 and `region_psnr[0]` is reported as 99.0. The `CompareMode` enum of §10.2.4 is the normative vocabulary (`Split` + `split_axis` = SplitH/SplitV; `Checkerboard` is not offered) |
| **FR-PLN-010** | Frame grabs MUST be exportable as PNG (8-bit, display-referred as rendered) and as 16-bit PNG or raw plane dumps (`.yuv`, planar, native bit depth, little-endian) of the current frame and plane stage, and `ovt dump --frames N --output frame.yuv` MUST produce byte-identical plane dumps. | §10.8, WI-1.412 | Given `pq_patches_1000.mp4`, When exported as `HdrPng16`, Then the PNG has `cICP = 09 10 00 01` and the 1000-nit patch value is within ±32/65535 of 0.7518. |
| **FR-BLK-017** | `ovt-studio` MUST render these overlays from `FrameAnalysis` on the picture region, each toggleable independently and selectable as an F-key mode (chapter 3 UX-2): partition boundaries by level (distinct line widths for CTU/SB, CU/block, PU, TU/TXB), slice/tile boundaries, prediction kind fill (intra/inter/skip/intrabc/palette), intra direction glyphs, MV arrows (L0 and L1 in distinct colours, scaled by zoom with a user gain 0.25–8×), QP/qindex heat map, bits heat map, reference-index map, transform type/size, deblocking boundary strength, SAO/CDEF index, and block labels (`I`/`P`/`B`/`S`, mode names) when zoom ≥ 4×. | §10.5, WI-2.430–WI-2.437 | Given `tests/render/fixtures/synthetic_4k_grid.fb`, When `set_overlays` and `render` are called, Then golden `synthetic_4k_grid.png` matches with ≤ 0.1 % differing pixels. |
| **FR-BLK-018** | Overlay redraw of a 4K frame with MV arrows for every 4×4 cell (≈ 518 400 arrows) MUST complete in ≤ 16 ms on the M1 reference, and panning/zooming MUST not trigger a rebuild of `OverlaySet` GPU buffers. | §10.5.4, §10.5.8, WI-2.434, WI-2.437, WI-2.438 | Given `bench_overlay_4k_mv_arrows` with its chapter 14 §14.9.3 input, When run on `m1-air-8gb` and on `pixel-tablet` (1080p input), Then p95 frame time meets the §14.9.3 budget of each device (the budget values are owned by chapter 14, D19). |
| **FR-GUI-030** | `ovt-studio` MUST render the picture region through `libovt-render`'s `VideoSurface` embedded in a `QQuickRhiItem`/`QSGRenderNode` (ADR-004) using Vulkan (MoltenVK on macOS, Vulkan or GLES on Android, Vulkan on Linux), and MUST NOT draw video or overlays with Qt Quick scene-graph primitives. | §10.1.2, §10.2.2, WI-1.404, WI-1.405 | Given the app showing `sdr709_ramp.mp4`, When the `PictureHost` item is screenshotted, Then it matches `SdrPng8` of frame 0 (≤ 0.1 % pixels differ). |
| **NFR-003** | Overlay redraw at 4K with MV arrows on every 4×4 cell MUST take ≤ 16 ms (95th percentile, as measured by `bench_overlay_*`; chapter 16 §16.6). | §10.5.8, WI-2.438 | As FR-BLK-018 (chapter 14 §14.9.3 records p95 and p99). |
| **FR-HDR-101** | All UI chrome MUST stay SDR; only the video surface is HDR (chapter 10 §10.1.2 rules R-ARCH-1 and R-ARCH-2). | §10.1.2 R-ARCH-1, R-ARCH-2 | Given HDR mode on, When a screenshot of the window is taken, Then no pixel outside the picture panel exceeds SDR white. |
| **FR-PLN-101** | Rendering MUST be deterministic: the same inputs and `ViewState` MUST produce byte-identical offscreen output on the same GPU and driver, so peak detection and any frame-history-dependent tone mapping MUST be off for offscreen, export and test renders (chapter 10 §10.3.4 rule R-TM-1; replaces the retired `NFR-41x` ids of earlier chapter-10 drafts). This holds on screen too: a frame's picture doesn't depend on the frames shown before it (R-TM-1, #1985). | §10.3.4 R-TM-1, §10.9.2 item 5 | Given any fixture, When rendered twice to an offscreen RGBA16F target, Then the two downloads are byte-identical. |

The overlay budget is FR-BLK-018 / NFR-003; the determinism rule is FR-PLN-101.

### 10.1.2 "SDR chrome + HDR video surface"

No toolkit composites SDR UI and HDR video correctly on all three platforms (Appendix B.4). OVT therefore uses one renderer (`libovt-render`) behind one interface (`VideoSurface`) with two **presentation modes**:

```
+--------------------------------------------------------------------------+
| Qt Quick window (always SDR, 8-bit sRGB swapchain)                       |
|                                                                          |
|  +--------------- Picture panel (QML item "PictureHost") -------------+  |
|  |  Mode EMBEDDED: QQuickRhiItem shows the texture libplacebo wrote    |  |
|  |      (RGBA8 sRGB, tone-mapped) — default, works everywhere          |  |
|  |  Mode NATIVE:   a child native surface covers exactly this rect     |  |
|  |      macOS   -> child QWindow(MetalSurface) -> CAMetalLayer, EDR    |  |
|  |      Linux   -> child QWindow(VulkanSurface) -> wl_subsurface       |  |
|  |      Android -> SurfaceView sibling (Kotlin shell), PQ/HLG dataspace|  |
|  |      libplacebo renders video + overlays into it                    |  |
|  +--------------------------------------------------------------------+  |
+--------------------------------------------------------------------------+
```

Rules:

1. **R-ARCH-1.** In both modes the *same* `VideoSurface` object does the drawing; only `DisplayTarget` differs. Overlays are always drawn by `libovt-render` in the same pass as the video (never by QML items), so that the two modes are pixel-identical apart from colour volume.
2. **R-ARCH-2.** NATIVE mode is entered only when the display is HDR-capable (§10.4.5) *and* the user turns on "HDR output" (Chapter 11 §11.3.2). Otherwise EMBEDDED is used. Content type never forces a mode.
3. **R-ARCH-3.** The EMBEDDED texture is kept up to date even in NATIVE mode (rendered on demand when the native surface is hidden), so that a popup covering the picture area can hide the native surface and show the embedded picture instead (Chapter 11 §11.5.5).
4. **R-ARCH-4.** `libovt-render` has no Qt, Android-Java or AppKit types in its public headers. Platform glue lives in `render/src/platform/` behind `#ifdef`s and receives raw handles (`CAMetalLayer*`, `ANativeWindow*`, `wl_display*`/`wl_surface*`, `VkInstance`/`VkSurfaceKHR`).
5. **R-ARCH-5.** libplacebo is used through its Vulkan backend on macOS (MoltenVK) and Linux, and through its OpenGL ES backend on Android (ADR-014). A Vulkan-on-Android path (`AHardwareBuffer`, §10.4.3) is an optional later optimisation.

### 10.1.3 Source layout

```
render/
  include/ovt/render/video_surface.h   VideoSurface, DisplayTarget, ViewState, CompareMode, Pick, Measurements
  include/ovt/render/picture.h         Picture, PlaneData
  include/ovt/render/overlay_set.h     OverlaySet, OverlayBuilder, OverlayConfig, colour tables
  include/ovt/render/display_caps.h    DisplayCaps, display_probe()
  include/ovt/render/render_api.h      OVT_RENDER_API (default visibility under ovt::flags' -fvisibility=hidden; on class VideoSurface, class OverlayBuilder, display_probe())
  include/ovt/render/export.h          export_png(), ExportKind
  src/surface/video_surface_impl.cpp   the one concrete VideoSurface
  src/color/h273_map.cpp               ovt_ColorDescription -> pl_color_repr / pl_color_space (§10.3.3)
  src/color/hdr10plus_map.cpp          ST 2094-40 -> pl_hdr_metadata (§10.3.6)
  src/pipeline/frame_upload.cpp        Picture -> pl_frame / pl_plane_data (§10.3.1)
  src/pipeline/compare.cpp             compare-mode shaders (§10.6.4)
  src/overlay/*.cpp                    builders + passes: grid, arrows, heatmap, labels, idbuffer (§10.5)
  src/measure/*.cpp                    nits conversion, reductions, scopes (§10.7)
  src/platform/macos_metal.mm          CAMetalLayer setup, EDR polling, CAEDRMetadata
  src/platform/linux_wayland.cpp       wp_color_manager_v1 probe, VkSurface creation
  src/platform/android_egl.cpp         EGL + ANativeWindow dataspace
  src/platform/offscreen.cpp           OffscreenTexture targets + interop export
  src/gfx/pl_pass_helpers.cpp          thin helpers around pl_pass / pl_dispatch
  luts/*.h                             generated 256-entry LUTs (tools/gen_luts.py)
  fonts/dejavu_sans_mono_sdf.h         generated SDF atlas (tools/gen_sdf_atlas.py)
  tests/                               Catch2 tests, golden images manifest, fixtures (benchmarks live in tests/perf/render/, chapter 14 §14.9.3)
```

---

## 10.2 `libovt-render` public C++ interface

All declarations are in `namespace ovt::render`. Types from the core (`ovt_ColorDescription`, `FrameId`, `Rect`) are included from `ovt/color.h` and the generated `ovt_model_generated.h`. This section **expands §0.6.4**; §0.6.4 remains the normative shape and these are its full definitions.

### 10.2.1 `Picture`

```cpp
// render/include/ovt/render/picture.h
#pragma once
#include <cstdint>
#include <ovt/color.h>                    // ovt_ColorDescription
#include "ovt_model_generated.h"           // ovt::fb::FrameId, ovt::fb::Rect (generated by cmake/OvtFlatBuffers.cmake into OVT_GENERATED_DIR)

namespace ovt::render {

struct PlaneData {
  const void* data = nullptr;   // first sample of row 0; MUST stay valid until set_frame() returns
  uint32_t width = 0;           // samples in this plane (chroma planes are subsampled)
  uint32_t height = 0;
  uint32_t stride_bytes = 0;    // >= width * sample_bytes; may include padding
  uint8_t  sample_bytes = 1;    // 1 for bit_depth <= 8, 2 for 9..16 (little-endian, LSB-aligned)
};

struct Picture {
  ovt::fb::FrameId id{};
  uint32_t coded_width = 0, coded_height = 0;   // luma samples before cropping
  ovt::fb::Rect crop{};                         // conformance window / render size (§0.1.9)
  uint8_t num_planes = 3;                       // 1 for 4:0:0, otherwise 3
  PlaneData planes[3];                          // 0=Y 1=U(Cb) 2=V(Cr)
  ovt_ColorDescription color{};                 // chroma_format, bit_depth, primaries, transfer, matrix, range, siting, static HDR
  bool interlaced = false, top_field_first = true;   // from FrameInfo (chapter 06); drives ViewState.field_mode (§10.6.1)
  // Dynamic metadata (nullable). Raw payloads as carried in the stream; the renderer parses them.
  const uint8_t* hdr10plus_payload = nullptr; size_t hdr10plus_len = 0;   // ST 2094-40 SEI payload (after itu_t_t35 header) / AV1 METADATA_TYPE_ITUT_T35
  const uint8_t* dovi_rpu = nullptr;          size_t dovi_rpu_len = 0;    // NOT raw RPU bytes despite the name (kept for ABI stability): the parsed Dolby Vision metadata as the libavutil `AVDOVIMetadata` side-data blob (`AV_FRAME_DATA_DOVI_METADATA`, §10.3.7); nullptr when the decoder exposes none
  // Monotonic generation counter. If two consecutive set_frame() calls carry the same generation for the same slot,
  // the surface MUST skip re-upload.
  uint64_t generation = 0;
};

} // namespace ovt::render
```

Rules: `planes[i].width` MUST equal `ceil(coded_width / sub_x)` where `sub_x` = 2 for 4:2:0/4:2:2 chroma and 1 otherwise; `planes[i].height` likewise with `sub_y` = 2 for 4:2:0. For `bit_depth` 9–16 the samples are stored in `uint16_t` with the value in the low `bit_depth` bits (as libavcodec, libde265, libaom and dav1d all do). A `Picture` with `bit_depth > 16` or `sample_bytes` not in {1, 2} MUST be rejected by `set_frame()` (it returns without uploading; `last_error()` reports `RND-0001`; the declaration stays `void`).

### 10.2.2 `DisplayTarget`

```cpp
// render/include/ovt/render/video_surface.h (part 1)
struct DisplayTarget {
  enum class Kind : uint8_t {
    OffscreenTexture,   // render into a texture the host composites (Qt QQuickRhiItem, CLI export, tests)
    MetalLayer,         // macOS: native = CAMetalLayer*
    AndroidWindow,      // Android: native = ANativeWindow* (from SurfaceView via ANativeWindow_fromSurface)
    WaylandSurface,     // Linux: native = wl_surface*, native2 = wl_display*
    VulkanSurface       // Any: native = VkSurfaceKHR, native2 = VkInstance (host created the surface, e.g. QVulkanInstance::surfaceForWindow)
  } kind = Kind::OffscreenTexture;
  void* native = nullptr;
  void* native2 = nullptr;
  int width = 0, height = 0;          // device pixels of the drawable
  float device_pixel_ratio = 1.0f;    // for label sizing; 2.0 on Retina
  // Display description (from display_probe(), §10.4.5). The surface treats these as the current output.
  bool  hdr_capable = false;
  float sdr_white_nits = 203.0f;      // what "SDR white" means on this output in nits (BT.2408 reference = 203)
  float headroom = 1.0f;              // max output luminance / sdr_white (1.0 = SDR). macOS: NSScreen EDR value
  enum class OutputEncoding : uint8_t { Srgb8, ScRgbLinear16F, Pq10, Hlg10 } encoding = OutputEncoding::Srgb8;
  // OffscreenTexture only:
  enum class OffscreenFormat : uint8_t { Rgba8Srgb, Rgba16F, Rgb10A2 } offscreen_format = OffscreenFormat::Rgba8Srgb;
  enum class Interop : uint8_t { None, MetalTexture, VulkanSharedDevice, GlTexture } interop = Interop::None;
  void* interop_device = nullptr;     // VulkanSharedDevice: pointer to struct VulkanDeviceInfo (instance, phys, device, queue family, queue index)
};

struct VulkanDeviceInfo {              // used when the host (Qt RHI, Vulkan backend) owns the device
  void* instance; void* physical_device; void* device; uint32_t queue_family; uint32_t queue_index;
  void* get_instance_proc_addr;       // PFN_vkGetInstanceProcAddr
};

struct ExternalTexture {               // how the host reads a texture the surface produced
  DisplayTarget::Interop interop; void* handle;   // id<MTLTexture> / VkImage / GLuint (cast)
  void* handle2;                      // VkImageView or 0; Interop::GlTexture: the GLsync of the last render (nullptr with OVT_RENDER_GL_FINISH=1), deleted by the surface at the next render() (#477)
  int width, height; DisplayTarget::OffscreenFormat format; uint32_t layout; // VkImageLayout, 0 otherwise
};
```

Interop rules (one per platform, no alternatives in phase 1):

| Host | Qt RHI backend | Interop | Mechanism |
|---|---|---|---|
| macOS | Metal (Qt default) | `MetalTexture` | the surface creates the output `VkImage` itself with `VkExportMetalObjectCreateInfoEXT{METAL_TEXTURE}`, wraps it with `pl_vulkan_wrap` and obtains the `id<MTLTexture>` from `vkExportMetalObjectsEXT` (libplacebo v7.349.0 lists `PL_HANDLE_MTL_TEX` in its caps for import only, so `export_handle = PL_HANDLE_MTL_TEX` cannot work at the pin; the capability check is "the device exposes `vkExportMetalObjectsEXT`", #477); Qt wraps it via `QRhiTexture::createFrom({id<MTLTexture>, 0})` and samples on its own `MTLCommandQueue`, so `render()` ends with `pl_gpu_finish()` (one CPU wait per frame; an `MTLSharedEvent` is a WI-1.405 optimisation). Requires libplacebo built against MoltenVK ≥ 1.2.0; the handle type is declared in `libplacebo/gpu.h` (https://github.com/haasn/libplacebo/blob/master/src/include/libplacebo/gpu.h). |
| Linux | Vulkan (forced via `QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan)`) | `VulkanSharedDevice` | libplacebo imports Qt's device with `pl_vulkan_import()` (`libplacebo/vulkan.h`); the output `pl_tex` is wrapped by Qt via `QRhiTexture::createFrom({VkImage, layout})`. Synchronisation: both use the same `VkQueue`; the surface ends every render with `pl_gpu_flush()` and the host inserts a `QRhiResourceUpdateBatch` barrier; no cross-queue semaphores needed. |
| Android (EMBEDDED) | OpenGL ES (Qt default) | `GlTexture` | libplacebo `pl_opengl_create()` on a context *shared* with Qt's (`EGL_KHR_create_context` share group; created by the shell, §10.4.3); output `pl_tex` wrapped by Qt via `QRhiTexture::createFrom({GLuint, 0})`; sync via a fence: GLES 3.0 core `glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE)` on the surface's context after `pl_gpu_flush()`, and `glWaitSync` on Qt's context before sampling (fence objects and texture names are shared across contexts of one share group, so `GlTexture` requires the share group; when the shared context cannot be created the host falls back to `Interop::None`, #725); `glFinish()` only as the last-resort fallback behind `OVT_RENDER_GL_FINISH=1`. |
| Tests / CLI | none | `None` | CPU download via `pl_tex_download()`; the CLI and tests never share textures. |

### 10.2.3 `ViewState`, `ToneMap`, `GamutMap`

```cpp
enum class ToneMap : uint8_t { Auto, BT2390, BT2446A, Spline, Clip /* analysis: hard clip at clip_nits */, None /* pass-through */ };
enum class GamutMap : uint8_t { Perceptual, Relative, Saturation, Absolute, Desaturate, Darken, Clip, Highlight /* diagnostic */ };
enum class ChromaUpscale : uint8_t { Bilinear, Nearest };
enum class Downscale : uint8_t { Bilinear, Box, Lanczos };

struct ViewState {
  double zoom = 1.0;                  // device pixels per luma sample; 1.0 = pixel-exact; nearest-neighbour when >= 1.0
  double pan_x = 0, pan_y = 0;        // image coordinate (luma samples, coded-picture space) shown at the viewport centre
  int plane_mode = 0;                 // 0 YUV, 1 Y, 2 U, 3 V, 4 gray
  bool raw_code_values = false;       // plane modes 1-3: show code values without range expansion (engineering view)
  bool show_cropped = true;           // true: hide area outside crop (draw it dimmed at 30 %); false: show full coded picture
  ToneMap tone_map = ToneMap::Auto;
  GamutMap gamut_map = GamutMap::Perceptual;
  float clip_nits = 1000.0f;          // ToneMap::Clip threshold
  float target_peak_override = 0;     // 0 = use DisplayTarget.headroom*sdr_white; else force target peak (nits)
  bool false_color = false;           // §10.7.5
  bool gamut_clip_overlay = false;    // §10.7.8
  ChromaUpscale chroma_upscale = ChromaUpscale::Bilinear;
  Downscale downscale = Downscale::Bilinear;
  bool show_sample_values = true;     // text values when zoom >= 24
  bool dither = true;                 // disabled automatically for float targets
  uint32_t background_rgba = 0x202020FF;  // sRGB relative to SDR white; converted for HDR outputs (below). The app's default is black through the picture.background setting (WI-1.472b, #1369, #1505)
  bool background_checkerboard = false;   // FR-GUI-025: 16 x device_pixel_ratio px squares of sRGB #666666 / #999999
  uint16_t rotation = 0;              // 0, 90, 180, 270 degrees clockwise; default from TrackInfo.rotation (§10.6.1)
  enum class FieldMode : uint8_t { Weave, Frame, TopField, BottomField } field_mode = FieldMode::Weave;   // interlaced pictures (§10.6.1)
  bool show_field_tint = false;       // FieldMode::Frame: tint odd rows to make field parity visible
};
```

**Background (FR-GUI-025, WI-1.472b, #1369, #1505).** `background_rgba` (or, with `background_checkerboard`, the two tile colours) is an sRGB value relative to SDR white and is written in the active output encoding, so a grey keeps its luminance relative to SDR white on every output: `Srgb8` as is; `ScRgbLinear16F` the linear value (1.0 = SDR white); `Pq10` the ST 2084 code of value × the SDR white the picture is mapped to (`DisplayTarget::sdr_white_nits`, 203 cd/m² when not finite or ≤ 0); `Hlg10` the BT.2100 HLG signal of a 1000 cd/m² display (the same 1000 cd/m² display `target_color()` describes for Hlg10; inverse OOTF with system gamma 1.2, so SDR white at 203 cd/m² reads 0.75, BT.2408). Alpha is not converted. Before WI-1.472b the value was written unconverted in the output encoding. The checkerboard squares are `16 × max(1, device_pixel_ratio)` device pixels per side, opaque (alpha 1). Note for implementers: libplacebo's `pl_frame_clear_tiles` `tile_size` is the period of two squares, so it is passed twice the square size. The app's Picture background setting (chapter 11 §11.2.5, `picture.background`) maps black to `0x000000FF`, 18 % grey to `0x767676FF` (linear 0.18) and checkerboard to `background_checkerboard`; `ViewState`'s own default stays `0x202020FF`, so render tests and goldens are unchanged.

Viewport mapping (normative, used by picking and the GUI): device pixel `(px, py)` ↔ image coordinate `(ix, iy)`:

```
ix = pan_x + (px - viewport_w/2) / zoom
iy = pan_y + (py - viewport_h/2) / zoom
```

`pan_x/pan_y` are clamped by the host so that at least 64 device pixels of picture stay visible.

### 10.2.4 `CompareMode`

```cpp
struct CompareMode {
  enum class Kind : uint8_t { Single, SideBySide, Split, Overlay, Difference, Flicker } kind = Kind::Single;
  enum class Axis : uint8_t { Vertical /* left|right */, Horizontal /* top/bottom */ } split_axis = Axis::Vertical;
  float split_position = 0.5f;        // Split: fraction of the viewport (0..1) where B begins
  float overlay_alpha = 0.5f;         // Overlay: B over A, alpha of B
  float diff_gain = 1.0f;             // Difference: |A-B| * gain (1, 2, 4, 8, 16, 32 in the GUI)
  bool  diff_false_color = false;     // Difference: map via turbo LUT instead of gray
  int8_t diff_plane = -1;             // Difference: -1 = max over planes; 0 Y, 1 U, 2 V
  bool  diff_signed = false;          // Difference: (A-B)*gain/2 + mid-grey instead of absolute
  uint16_t flicker_period_ms = 500;   // Flicker: A for period, then B for period
  bool  allow_scale_b = false;        // if B's dimensions differ from A's: false = error state RND-0010; true = resample B to A (bilinear)
};
```

### 10.2.5 `OverlaySet`, `OverlayBuilder`, `OverlayConfig`

```cpp
// render/include/ovt/render/overlay_set.h
enum class OverlayLayer : uint32_t {       // bitmask; draw order = ascending bit index (§10.5.6)
  Heatmap      = 1u << 0,
  PredFill     = 1u << 1,  // prediction-kind tint per block
  SkipHatch    = 1u << 2,
  GridTU       = 1u << 3,  GridPU = 1u << 4,  GridCU = 1u << 5,  GridCTU = 1u << 6,  // AV1: TXB/—/Block/SB; H.264: Tx/SubMB/—/MB
  GridPartition= 1u << 7,  // slice / tile boundaries
  MvL0 = 1u << 8, MvL1 = 1u << 9, MvBi = 1u << 10,
  DeblockEdges = 1u << 11,
  IntraDirs    = 1u << 12, // short direction stroke per intra block
  RefIdxFill   = 1u << 13, // colour per ref slot
  Selection    = 1u << 14,
  Labels       = 1u << 15,
  Probe        = 1u << 16, SelectionRect = 1u << 17
};

enum class HeatmapSource : uint8_t { None, QP, BitsX8, MvMagnitude, TxSize, FilterIdx, RefIdx, IntraMode, MetricMap /* from MetricsResult map blob */ , Custom /* host-provided per-cell u16 */ };
enum class Lut : uint8_t { Viridis, Turbo, Cividis, Jet, Hot };
enum class LabelContent : uint8_t { None, BlockSize, PredMode, QP, Bits, MvValues, IntraMode, TxType, RefIdx, BlockId };

struct OverlayConfig {
  uint32_t layers = 0;                              // OverlayLayer bits
  HeatmapSource heatmap = HeatmapSource::None; Lut lut = Lut::Viridis;
  float heatmap_alpha = 0.6f; float heatmap_min = 0, heatmap_max = 0;   // 0,0 = auto (min/max over the frame; bits are log2-scaled only then); an explicit range is in the source's natural unit, linear (bits = bits_x8/8, QP, luma samples for MV magnitude)
  LabelContent label = LabelContent::None;
  float label_zoom_threshold = 24.0f;              // device px per cell below which labels are not drawn
  float mv_scale = 1.0f;                           // arrow length multiplier (MVs are drawn in luma samples × mv_scale)
  float mv_min_px = 2.0f;                          // arrows shorter than this on screen are drawn as 2×2 dots
  float line_px = 1.0f;                            // grid line width in device pixels (scaled by device_pixel_ratio)
  uint32_t selected_block = 0xFFFFFFFFu; int32_t selected_mv = -1;  // selected_mv outlines MotionVector.rect with row 15 (#746)
  uint32_t hovered_block = 0xFFFFFFFFu;            // row-16 hover outline, drawn before the selection outline; set by the chapter 11 §11.3.2 hover wiring; draw-time uniform, not in the WI-2.437 cache key (#746)
  bool cvd_palette = false;                        // colour-blind-safe palette: the palette and halo textures come from `kOverlayColorsCvd`/`kOverlayHaloCvd` (§10.5.2); set by the `K` toggle of chapter 11 §11.4.2; part of the WI-2.437 cache key (#1034)
  uint8_t highlight_class = 0xFF;                  // §10.5.2 colour-table row of the legend entry under the mouse (chapter 11 §11.3.3); 0xFF = none; draw-time uniform, not in the cache key; the fill passes dim blocks of every other class to 20 % (WI-2.431b, #1034)
  ovt::fb::Rect selection_rect{};                  // zero w/h = none
  int probe_x = -1, probe_y = -1;                  // image coordinates of the pixel probe; -1 none
};

class OverlaySet;                                   // opaque; owns GPU buffers; created by a surface

class OVT_RENDER_API OverlayBuilder {
 public:
  explicit OverlayBuilder(VideoSurface& owner);
  // Builds GPU data for one frame. fa = FrameAnalysis root already verified by the caller; a CellGrid vector whose length differs from cells_w*cells_h is ignored and noted.
  // The overload build(const uint8_t* buf, size_t size, ...) runs VerifyFrameAnalysisBuffer first and returns nullptr on failure. custom_cells (optional) is cells_w*cells_h u16 values
  // for HeatmapSource::Custom or MetricMap (host converts a metric map blob to the cell grid before calling).
  // Thread-safe for the CPU part; GPU upload happens inside set_overlays().
  std::unique_ptr<OverlaySet> build(const ovt::fb::FrameAnalysis* fa, const OverlayConfig& cfg, const uint16_t* custom_cells = nullptr);
};
```

### 10.2.6 `Pick` and `Measurements`

```cpp
struct Pick {
  bool hit = false;                 // false when outside the picture
  int image_x = -1, image_y = -1;   // luma sample coordinates (coded picture)
  int cell_x = -1, cell_y = -1;     // image_x/4, image_y/4
  uint32_t block_id = 0xFFFFFFFFu;  // CellGrid.block_id at the cell (CPU lookup)
  int32_t mv_index = -1;            // index into FrameAnalysis.mvs if the cursor is on an arrow (GPU id buffer), else -1
  int32_t code[3] = {-1, -1, -1};   // Y, U, V code values of picture A at the sample (chroma: co-sited sample per siting)
  int32_t code_b[3] = {-1, -1, -1}; // picture B when a compare mode is active
  float rgb_linear[3] = {0, 0, 0};  // linear light, content primaries, 1.0 = 203 nits (libplacebo convention)
  float nits_luminance = -1;        // Y of CIE XYZ in cd/m² (-1 when unavailable)
  float nits_maxrgb = -1;           // max(R,G,B) in cd/m²
  float pq_code = -1;               // PQ-encoded max(R,G,B) in [0,1]
  float cie_x = 0, cie_y = 0;
};

struct ScopeTexture { ExternalTexture tex; bool valid; };

struct Measurements {
  bool valid = false;               // false until the first readback completes; results refer to measured_frame
  ovt::fb::FrameId measured_frame{};
  float max_cll_nits = 0;           // max over pixels of max(R,G,B) in nits (CTA-861.3 definition)
  float max_cll_p9999_nits = 0;     // 99.99th percentile of the same quantity (from the 1024-bin PQ histogram)
  float fall_nits = 0;              // mean over pixels of max(R,G,B) in nits (frame-average light level)
  float min_nits = 0;               // min over pixels of max(R,G,B)
  uint32_t histogram_pq[1024] = {}; // bin i covers PQ code [i/1024, (i+1)/1024) of max(R,G,B); counts are over *sampled* pixels (§10.7.3)
  uint32_t sampled_pixels = 0;      // number of pixels contributing (subsampling factor applied)
  uint32_t out_of_gamut_709 = 0, out_of_gamut_p3 = 0;   // sampled pixel counts outside BT.709 / P3 gamut (§10.7.8)
  float false_color_band_fraction[6] = {};              // fraction of pixels in each band of Table 10.7-1
  float region_psnr[3] = {-1, -1, -1};                  // Difference mode only: PSNR (dB) of the visible region per plane, code-value domain (§10.6.4)
  ScopeTexture waveform, vectorscope, cie_xy, histogram_image;
  double gpu_time_ms = 0;           // last render()+measure pass GPU time (0 if timers unavailable)
};
```

### 10.2.7 `VideoSurface`

```cpp
class OVT_RENDER_API VideoSurface {
 public:
  static std::unique_ptr<VideoSurface> create(const char* log_prefix = "render");
  virtual ~VideoSurface() = default;

  virtual bool init(const DisplayTarget&) = 0;              // creates pl_gpu, swapchain or offscreen target; false on failure (log RND-0002..)
  virtual bool resize(int width, int height) = 0;           // drawable size changed
  virtual void retarget(const DisplayTarget&) = 0;          // switch EMBEDDED <-> NATIVE; keeps uploaded frames while the GPU is unchanged; when the switch changes the pl_gpu (Android EMBEDDED <-> NATIVE) the picture slots are cleared and the host re-sends them (#1630)
  virtual void set_frame(const Picture& a) = 0;             // slot A; uploads planes as R8/R16 textures
  virtual void set_compare(const Picture& b, const CompareMode&) = 0;   // slot B + mode; Kind::Single clears B
  virtual void set_overlays(std::unique_ptr<OverlaySet>) = 0;  // nullptr = no overlays
  virtual void render(const ViewState&) = 0;                // one frame; presents (native) or completes the texture (offscreen)
  virtual ExternalTexture output_texture() const = 0;       // OffscreenTexture targets only
  virtual Pick pick(int px, int py) const = 0;              // device pixels; uses last render()'s ViewState
  virtual Measurements measure() = 0;                       // non-blocking; see §10.7.9
  virtual bool export_png(const char* path, ExportKind, const ViewState* view_or_null) = 0;   // §10.8
  virtual DisplayTarget::OutputEncoding active_encoding() const = 0;
  virtual const char* last_error() const = 0;               // "" when none; stable code prefix "RND-nnnn"; errors only (RND-0002, the NATIVE switch), never RND-0080
  // retarget() across a pl_gpu change (#1630, WI-A.401b): the surface rebuilds its GPU objects on the new pl_gpu and clears
  // the picture slots; the host re-sends them. Same pl_gpu (same mode; every retarget on macOS and Linux): frames are kept.
  // Capability query (#1530 addendum, WI-A.408): valid after init(); render thread. Names are suggestions, the semantics are binding.
  [[nodiscard]] virtual RendererCaps caps() const = 0;
  [[nodiscard]] virtual const char* overlay_pass_error(OverlayPass) const = 0;   // reason; "" when available
  [[nodiscard]] virtual const char* measurements_error() const = 0;            // reason; "" when available
};

enum class OverlayPass : uint32_t { Fill = 1u << 0, Lines = 1u << 1, Misc = 1u << 2, Arrows = 1u << 3, Labels = 1u << 4, IdBuffer = 1u << 5 };
struct RendererCaps {
  uint32_t unavailable_overlay_passes = 0;   // OverlayPass bits; a bit may be set after init() (lazy pass creation) but is never cleared during the surface's life
  bool     measurements_available = false;    // false: measure() never becomes valid on this surface (the measurer's init check failed: no compute, SSBO or shared memory, or no RGBA16F/32F)
};
```

Capability rules (#1530 addendum, #1534): a pass that cannot be created sets its bit and its reason, logs `RND-0080 overlay pass {pass} unavailable: {reason}` once per surface and pass, and leaves `last_error()` empty; the other passes keep drawing. The measurer's failed init check sets `measurements_available = false` with `RND-0080 measurements unavailable: {reason}` once per surface. The app reads `caps()` at each stats sync (`PictureHostStats`), as it reads `last_error()` today; it maps modes to passes in one table, adds one Warning `RND-0080` Diagnostics row per newly set bit (reason from `overlay_pass_error()`, no badge), shows the dependent modes as "n/a (renderer)" in the mode menu and the Legend, and the monitor view adds no rows. "n/a (renderer)" for the scopes comes from `measurements_available == false`, never from `measure().valid` (which is also false before the first readback, between file opens and after a resize); while `measurements_available` is true and `valid` is false the panels keep their waiting state. Every `VideoSurface` implementation (`VideoSurfaceImpl`, the stub, the test fakes) provides the methods; the stub and fakes report everything available. `render/include/ovt/render/video_surface.h` is libovt-render's in-tree C++ interface to the app, not a public C header under `core/include`, so this change needs no owner gate.

Threading: a `VideoSurface` is confined to the thread that called `init()` (the render thread). `OverlayBuilder::build()` may run on any thread; `set_overlays()` on the render thread. `pick()` is cheap (≤ 50 µs; the id buffer readback is one 4-byte copy already completed for the last frame; §10.5.7).

---

## 10.3 libplacebo pipeline specification

libplacebo version pin: **≥ 7.349.0** (`third_party/VERSIONS.md`); API names below are from `libplacebo/renderer.h`, `utils/upload.h`, `colorspace.h`, `tone_mapping.h`, `gamut_mapping.h`, `shaders/dithering.h` (`pl_dither_params`, `PL_DITHER_BLUE_NOISE`; there is no `dither.h`) (https://github.com/haasn/libplacebo). The surface owns exactly one `pl_renderer` per target and one `pl_gpu`.

### 10.3.1 Filling `pl_frame` / `pl_plane_data`

For each `Picture` slot the surface keeps up to three `pl_tex` (R8 or R16 UNORM) and one `pl_frame`. **GLES without a sampleable `r16` (accepted `spec-question` #1736, Reviewer D; WI-A.411):** libplacebo offers `r16`/`rg16`/`rgba16` on GLES 3.0 only with `GL_EXT_texture_norm16`; on a `pl_gpu` without a sampleable unorm `r16`, `frame_upload` converts each LSB-aligned 9- to 11-bit plane on the CPU to half float at `code / 65535` (exactly what `R16` UNORM samples: `sample_depth` 16, `color_depth = bit_depth`, so both paths give every consumer, `repr.bits`, labels, compare and plane views, the same values) and uploads it as `R16F` (core and filterable in GLES 3.0), describing it as a float plane; at `/65535` every code below 2048 keeps its own exact half float (11 significant bits), so codes up to 11 bits stay distinct, so the picture is unchanged, at the cost of one CPU pass per frame (measured at 4K on an available Android device with the fallback forced by the test-only switch (`OVT_RENDER_FORCE_NO_R16=1` on hosts; on Android the debug-only JNI hook `OvtNativeTest.timeHdrUpload` → `force_half_planes_for_test()`, which forces the same condition in `plane_format()`, because an app process inherits no environment `adb` can set; accepted `spec-question` #1748), against the `pixel-tablet` budgets of chapter 14 §14.9.3). Planes of 12 to 16 bits are refused on such a GPU with `RND-0001` and the reason `{bd}-bit planes need a sampleable r16 format` (12-bit codes share half floats; real HDR10 and HLG video is 10-bit). `R16UI` is not used: it is not filterable and libplacebo's scalers need normalised or float planes. Where `r16` exists nothing changes. `ovt doctor` reports the presence under `gpu.r16_unorm` and the NATIVE GL log line records `r16 yes|no` and `subnormals yes|no` (WI-A.401b). Known limit: at this scale codes 1 to 3 are half-float subnormals (below 2^-14) and GLES 3.0 does not guarantee that sampling preserves them; the device check reads codes 0 to 3 back, and a device that flushes them to zero is a `spec-question` (the fix would be a `code / (2^bit_depth − 1)` variant for that GPU alone). Upload per plane `i`:

```c
struct pl_plane_data d = {
  .type = PL_FMT_UNORM,
  .width = pic.planes[i].width, .height = pic.planes[i].height,
  .pixel_stride = pic.planes[i].sample_bytes,
  .row_stride = pic.planes[i].stride_bytes,
  .component_size = { pic.planes[i].sample_bytes * 8 },   // 8 or 16
  .component_pad = { 0 },
  .component_map = { i },        // 0=Y, 1=Cb, 2=Cr
  .pixels = pic.planes[i].data,
};
pl_upload_plane(gpu, &frame.planes[i], &tex[i], &d);       // reallocates tex[i] when size/format changes
frame.num_planes = pic.num_planes;
frame.planes[i].components = 1;
frame.planes[i].component_mapping[0] = i;                  // PL_CHANNEL_Y / CB / CR
```

Bit depth is declared on the frame, not per plane:

```c
frame.repr.bits = (struct pl_bit_encoding){
  .sample_depth = pic.planes[0].sample_bytes * 8,   // 8 or 16
  .color_depth  = pic.color.bit_depth,              // 8, 10, 12, 16
  .bit_shift    = 0,                                // LSB-aligned storage (R-10.2.1)
};
```

libplacebo normalises `color_depth`-bit values stored in `sample_depth`-bit textures itself; the surface MUST NOT pre-shift samples. Chroma siting:

| `ovt_ColorDescription.chroma_siting` | `pl_chroma_location` |
|---|---|
| 0 unknown | `PL_CHROMA_LEFT` for H.264/HEVC (H.273 default `chroma_sample_loc_type_top_field = 0`) and for AV1 `CSP_UNKNOWN` (dav1d/libplacebo convention) |
| 1 left | `PL_CHROMA_LEFT` |
| 2 center | `PL_CHROMA_CENTER` |
| 3 top-left | `PL_CHROMA_TOP_LEFT` |

Apply with `pl_frame_set_chroma_location(&frame, loc)` after the planes are set (this writes `planes[1..2].shift_x/shift_y`). 4:2:2 and 4:4:4 use the same call; libplacebo derives the subsampling from texture sizes. 4:0:0: `num_planes = 1`, `repr.sys = PL_COLOR_SYSTEM_BT_709` is irrelevant; set `repr.sys` from the matrix anyway and libplacebo renders luma only (verified behaviour: monochrome frames render as grey).

Crop: `frame.crop = (pl_rect2df){ crop.x, crop.y, crop.x + crop.w, crop.y + crop.h }` when `ViewState.show_cropped`, else the full coded rect. Zoom/pan are expressed through `target.crop` (the destination rect in device pixels, may extend outside the drawable; libplacebo clips).

Scaling filters: `params.upscaler = zoom >= 1.0 ? &pl_filter_nearest : NULL`; `params.downscaler` = `&pl_filter_bilinear` / `&pl_filter_box` / `&pl_filter_lanczos` per `ViewState.downscale`; `params.plane_upscaler = chroma_upscale == Nearest ? &pl_filter_nearest : &pl_filter_bilinear`. `params.skip_anti_aliasing = true` when zoom ≥ 1 (pixel-exact view). `params.antiringing_strength = 0`.

### 10.3.2 Target frame

| `DisplayTarget.encoding` | Swapchain / texture format | `target.color` | `target.repr.bits.color_depth` | dither |
|---|---|---|---|---|
| `Srgb8` | `RGBA8` sRGB / `VK_FORMAT_B8G8R8A8_UNORM` + `SRGB_NONLINEAR` | primaries BT.709, transfer `PL_COLOR_TRC_SRGB`, `hdr.max_luma = 203` (= `PL_COLOR_SDR_WHITE`) | 8 | blue noise |
| `ScRgbLinear16F` (macOS EDR) | `RGBA16_SFLOAT` + `VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT` once libplacebo maps it (`PL_COLOR_TRC_SCRGB`, master); at the pinned v7.349.0 `map_color_space()` rejects that pair, so the NATIVE target uses `RGBA16_SFLOAT` + `VK_COLOR_SPACE_BT2020_LINEAR_EXT` chosen with `pl_swapchain_colorspace_hint({BT.2020, LINEAR})` — the same extended-range linear EDR encoding (1.0 = SDR white) with BT.2020 primaries, which MoltenVK 1.2.11 maps to `kCGColorSpaceExtendedLinearITUR_2020` with `wantsExtendedDynamicRangeContent = YES` (#470) | primaries BT.709 (BT.2020 at the pin), transfer `PL_COLOR_TRC_LINEAR`, `hdr.max_luma = headroom × sdr_white_nits` | 16 (float → `dither_params = NULL`) | none |
| `Pq10` (Linux, Android, macOS "system PQ") | `A2B10G10R10_UNORM_PACK32` + `VK_COLOR_SPACE_HDR10_ST2084_EXT` / Android `ADATASPACE_BT2020_PQ` | primaries BT.2020, transfer `PL_COLOR_TRC_PQ`, `hdr.max_luma` = display max (DisplayCaps) or 1000 when unknown | 10 | blue noise |
| `Hlg10` (Android HLG-only displays) | `A2B10G10R10` + `ADATASPACE_BT2020_HLG` | primaries BT.2020, transfer `PL_COLOR_TRC_HLG`, `hdr.max_luma = 1000` | 10 | blue noise |

`pl_frame_from_swapchain(&target, &sw_frame)` fills format and size for native targets; for offscreen targets the surface sets `target.planes[0].texture` and `target.repr/color` from the table (`Rgba8Srgb` → row 1; `Rgba16F` → row 2; `Rgb10A2` → row 3).

### 10.3.3 `ovt_ColorDescription` → `pl_color_repr` / `pl_color_space`

Implemented in `render/src/color/h273_map.cpp` as pure functions with unit tests (`render/tests/test_h273_map.cpp`). `RND-0020 "unknown H.273 code N for <field>, assuming <value>"` is emitted once per stream (keyed by the description hash) only for codes outside the tables (reserved or unsupported values such as primaries 3/13–21, transfer 3/9/10/≥ 19, matrix 3/4/11/≥ 15) and for transfer 11 and 12; codes 0 and 2 for primaries/transfer and 2 for matrix are the legitimate "unspecified" and fall back to the guess silently. The pure functions return the notices; the surface writes them to stderr with its prefix (as `RND-0002`) until an exported core log entry point exists (§10.10).

**Primaries (H.273 Table 2)**

| code | meaning | `pl_color_primaries` |
|---|---|---|
| 1 | BT.709 / sRGB | `PL_COLOR_PRIM_BT_709` |
| 4 | BT.470 M | `PL_COLOR_PRIM_BT_470M` |
| 5 | BT.470 BG / BT.601-625 | `PL_COLOR_PRIM_BT_601_625` |
| 6, 7 | SMPTE 170M / 240M (601-525) | `PL_COLOR_PRIM_BT_601_525` |
| 8 | generic film (C) | `PL_COLOR_PRIM_FILM_C` |
| 9 | BT.2020 / BT.2100 | `PL_COLOR_PRIM_BT_2020` |
| 10 | CIE XYZ (ST 428-1) | `PL_COLOR_PRIM_CIE_1931` |
| 11 | DCI-P3 (ST 431-2) | `PL_COLOR_PRIM_DCI_P3` |
| 12 | Display P3 (ST 432-1) | `PL_COLOR_PRIM_DISPLAY_P3` |
| 22 | EBU Tech 3213-E | `PL_COLOR_PRIM_EBU_3213` |
| 0, 2, other | unspecified | `PL_COLOR_PRIM_UNKNOWN` → `pl_color_primaries_guess(width, height)` (≥ 1280 wide → 709, else 601-625/525 by height; libplacebo's rule) |

**Transfer (H.273 Table 3)**

| code | meaning | `pl_color_transfer` |
|---|---|---|
| 1, 6, 14, 15 | BT.709 / 601 / 2020 (10/12-bit) OETF → displayed via BT.1886 | `PL_COLOR_TRC_BT_1886` |
| 4 | gamma 2.2 | `PL_COLOR_TRC_GAMMA22` |
| 5 | gamma 2.8 | `PL_COLOR_TRC_GAMMA28` |
| 7 | SMPTE 240M | `PL_COLOR_TRC_BT_1886` |
| 8 | linear | `PL_COLOR_TRC_LINEAR` |
| 11, 12 | IEC 61966-2-4 (xvYCC), BT.1361 | `PL_COLOR_TRC_BT_1886` (+ `RND-0020`) |
| 13 | sRGB / sYCC | `PL_COLOR_TRC_SRGB` |
| 16 | PQ (ST 2084) | `PL_COLOR_TRC_PQ` |
| 17 | ST 428-1 | `PL_COLOR_TRC_ST428` |
| 18 | HLG (ARIB STD-B67) | `PL_COLOR_TRC_HLG` |
| 0, 2, other | unspecified | `PL_COLOR_TRC_UNKNOWN` → `PL_COLOR_TRC_BT_1886` |

**Matrix (H.273 Table 4)**

| code | meaning | `pl_color_system` |
|---|---|---|
| 0 | identity / RGB (GBR) | `PL_COLOR_SYSTEM_RGB` |
| 1 | BT.709 | `PL_COLOR_SYSTEM_BT_709` |
| 5, 6 | BT.470 BG / SMPTE 170M | `PL_COLOR_SYSTEM_BT_601` |
| 7 | SMPTE 240M | `PL_COLOR_SYSTEM_SMPTE_240M` |
| 8 | YCgCo | `PL_COLOR_SYSTEM_YCGCO` |
| 9 | BT.2020 non-constant luminance | `PL_COLOR_SYSTEM_BT_2020_NC` |
| 10 | BT.2020 constant luminance | `PL_COLOR_SYSTEM_BT_2020_C` |
| 14 | ICtCp | transfer 16 → `PL_COLOR_SYSTEM_BT_2100_PQ`; transfer 18 → `PL_COLOR_SYSTEM_BT_2100_HLG`; any other transfer → `PL_COLOR_SYSTEM_BT_2100_PQ` + `RND-0020` ("assuming BT.2100 PQ ICtCp") |
| 12, 13 | chromaticity-derived NCL/CL | `PL_COLOR_SYSTEM_BT_709` + `Diagnostic` `RND-0021` (unsupported, rendered approximately) |
| 2, other | unspecified | `PL_COLOR_SYSTEM_UNKNOWN` → `pl_color_system_guess_ycbcr(width, height)` |

Dolby Vision overrides the matrix: when `color.has_dolby_vision && dovi_rpu` is present, `repr.sys = PL_COLOR_SYSTEM_DOLBYVISION` and `repr.dovi` points at a `pl_dovi_metadata` filled from the RPU (§10.3.7).

**Range and the rest**

```c
repr.levels = color.full_range ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
repr.alpha  = PL_ALPHA_NONE;
space.hdr.min_luma = color.mdcv_min_luminance ? color.mdcv_min_luminance * 1e-4f : 0;      // 0.0001 cd/m² units → nits
space.hdr.max_luma = color.mdcv_max_luminance ? color.mdcv_max_luminance * 1e-4f : 0;      // 0 → libplacebo infers (PQ: 10000, HLG: 1000, SDR: 203)
space.hdr.max_cll  = color.max_cll;  space.hdr.max_fall = color.max_fall;
for c in 0..2: space.hdr.prim.{red,green,blue}.{x,y} = color.mdcv_primaries[c][0..1] * 2e-5f;   // 0.00002 units → chromaticity
space.hdr.prim.white.{x,y} = color.mdcv_white_point[0..1] * 2e-5f;
```

MDCV primaries order differs per source: the H.265/H.264 `mastering_display_colour_volume` SEI (H.265 D.2.28) and the ISOBMFF `mdcv` box (ST 2086) carry **G, B, R**; the AV1 `metadata_hdr_mdcv()` OBU (AV1 §5.8.4/§6.7.4) carries **R, G, B** in 0.16 fixed point; FFmpeg `AVMasteringDisplayMetadata` is already R, G, B. **OVT rule (Chapter 7 §7.3.5 row 15 and §7.3.6 row 9, normative):** the neutral `ovt_ColorDescription.mdcv_primaries[3][2]` is **always R, G, B** (`[0]` red, `[1]` green, `[2]` blue, 0.00002 units) and every parser/plugin maps from its source order when filling it; the raw box view (the `display_primaries_x/y` `Field` children of the `mdcv` `BoxNode`, Chapter 8 §8.3 group C) keeps the box order unreordered. The map here therefore assigns `[0]→red, [1]→green, [2]→blue` with no reordering. Unit test: `test_h273_map.cpp/"mdcv order"` feeds the Chapter 7 WI-2.172 x265 PQ vector (`mdcv_primaries == {{34000,16000},{13250,34500},{7500,3000}}`) and expects `prim.red == (0.680, 0.320)`, `prim.green == (0.265, 0.690)`, `prim.blue == (0.150, 0.060)`.

### 10.3.4 Tone mapping and gamut mapping

`pl_render_params params = pl_render_default_params;` then `params.color_map_params = &cmap;` with:

| `ViewState.tone_map` | `cmap.tone_mapping_function` | other |
|---|---|---|
| `Auto` | `&pl_tone_map_spline` (libplacebo default) | `peak_detect_params = NULL` (static, deterministic); `cmap.contrast_recovery = 0.3` |
| `BT2390` | `&pl_tone_map_bt2390` | `peak_detect_params = NULL` (static, deterministic) |
| `BT2446A` | `&pl_tone_map_bt2446a` | `peak_detect_params = NULL` |
| `Spline` | `&pl_tone_map_spline` | `peak_detect_params = NULL` |
| `Clip` | `&pl_tone_map_clip` | target `hdr.max_luma = ViewState.clip_nits`; everything above clips to display peak; used with false colour to find over-range content |
| `None` | `&pl_tone_map_clip` | target `hdr.max_luma` = source `hdr.max_luma` (pass-through; on an SDR display the swapchain clips) |

Rule R-TM-1: peak detection is **off** for every `ViewState.tone_map`, in every mode (EMBEDDED, NATIVE, offscreen, export and tests), because it makes a frame's output depend on the frames shown before it (determinism, FR-PLN-101, §10.1.1). A given frame and `ViewState` draw the same way however and whenever they are shown (owner decision of 2026-12-30, accepted `spec-question` #1985). Contrast recovery stays in `Auto`: it is computed from the frame being drawn only.

`cmap.gamut_mapping` = `&pl_gamut_map_perceptual` / `_relative` / `_saturation` / `_absolute` / `_desaturate` / `_darken` / `_clip` / `_highlight` per `ViewState.gamut_map` (names from `libplacebo/gamut_mapping.h`). `Highlight` paints out-of-gamut pixels as a diagnostic gamut-map choice; the gamut clip overlay of §10.7.8 is a separate target-independent pass and `ViewState.gamut_clip_overlay` does not touch `cmap.gamut_mapping` (#490).

`cmap.metadata = PL_HDR_METADATA_ANY` (use HDR10+ scene metadata when present, else static metadata, else libplacebo's static inference from the colour space; never peak detection, R-TM-1).

### 10.3.5 Dithering

`params.dither_params = &dither;` with `dither = pl_dither_default_params; dither.method = PL_DITHER_BLUE_NOISE; dither.lut_size = 6; dither.temporal = false;` The target depth is taken from `target.repr.bits.color_depth` (8 or 10). For float targets `params.dither_params = NULL`. `ViewState.dither = false` sets it to NULL for all targets (shows banding deliberately — useful to inspect source banding).

### 10.3.6 HDR metadata output

After `init()` and whenever the source colour space changes, the surface calls `pl_swapchain_colorspace_hint(sw, &hint)` with `hint` = the target `pl_color_space` of §10.3.2 whose `hdr` block is filled with the **content's** static metadata (max/min luma, MDCV primaries, MaxCLL/MaxFALL) when `encoding == Pq10/Hlg10`. libplacebo forwards it with `vkSetHdrMetadataEXT` (Vulkan), and on Android the EGL path (§10.4.3) sets `EGL_EXT_surface_SMPTE2086_metadata` / `EGL_EXT_surface_CTA861_3_metadata` attributes itself, because libplacebo's GL swapchain carries no metadata.

HDR10+ (ST 2094-40, `Picture.hdr10plus_payload`): parsed by `render/src/color/hdr10plus_map.cpp` (own parser over `BitReader`, fuzz target `fuzz_hdr10plus`) into `frame.color.hdr` dynamic fields exactly as libplacebo's `pl_frame_from_avframe` does for `AV_FRAME_DATA_DYNAMIC_HDR_PLUS` (reference: `src/include/libplacebo/utils/libav_internal.h` in the libplacebo tree): processing window 0 only; `scene_max[c] = maxscl[c]` (nits), `scene_avg = average_maxrgb` (nits), `ootf.target_luma = targeted_system_display_maximum_luminance`, `ootf.knee_x/knee_y` from the Bezier knee point, `ootf.anchors[]` from the Bezier anchors, `ootf.num_anchors`. With `cmap.metadata = PL_HDR_METADATA_ANY` libplacebo uses them per scene. The HDR panel shows the raw fields (Chapter 11 §11.3.14).

### 10.3.7 Dolby Vision policy

1. RPU fields are **displayed** (Syntax tree and HDR panel) from the core's RPU parser (Chapter 7). For rendering, `render/src/color/dovi_map.cpp` consumes the **`AVDOVIMetadata`** (`libavutil/dovi_meta.h`, public) that the libavcodec playback decoder attaches as `AV_FRAME_DATA_DOVI_METADATA` side data; FFmpeg has no public standalone RPU parser (`ff_dovi_rpu_parse` is libavcodec-internal), so the core passes the side-data blob through `Picture::dovi_rpu` as the serialised `AVDOVIMetadata` (`av_dovi_metadata_alloc` layout, `dovi_rpu_len = size`) rather than the raw NAL payload. Pictures that did not come through libavcodec (analysis-path decoders) carry `dovi_rpu = nullptr` and render as base layer with `RND-0031` absent. `dovi_map.cpp` converts the struct with libplacebo's `pl_map_dovi_metadata()` (`libplacebo/utils/libav.h`) into `pl_dovi_metadata`; it is the only file in `render/` allowed to include libavutil headers.
2. Profiles **5** (IPT-PQ-c2, no base layer compatibility) and **8** (PQ/HLG/SDR-compatible base layer) are **reshaped to PQ** by libplacebo (`PL_COLOR_SYSTEM_DOLBYVISION` + `repr.dovi`), as mpv/VLC do. Profile 7 enhancement layers (dual-layer) are **not** composed; the base layer is shown and `Diagnostic RND-0030 "DV profile 7 EL ignored"` is raised. Profile 4/other → base layer only.
3. The GUI MUST show the label **"Dolby Vision: RPU-reshaped PQ rendering — not Dolby-certified"** (`qsTr`) in the Picture panel's status strip whenever `has_dolby_vision` is set, and the HDR panel repeats it. OVT never claims to show the Dolby display-management result.
4. No Dolby SDK, no `libdovi` dependency (its licence is MIT but it is Rust; the FFmpeg parser suffices).

---

## 10.4 Per-platform HDR output paths

### 10.4.1 macOS (EDR via CAMetalLayer, libplacebo on MoltenVK)

**Decision (binding, from the task brief):** the video surface uses **libplacebo → Vulkan → MoltenVK → CAMetalLayer**; Qt keeps its default Metal backend and an SDR swapchain. Qt's own `QRhiSwapChain::HDRExtendedSrgbLinear` is **not** used, because (a) it would make the whole QQuickWindow HDR and all QML chrome would need SDR-white scaling (Appendix B.4, QTBUG-134590), (b) libplacebo's MoltenVK path is the one mpv ships and tests (https://github.com/mpv-player/mpv/discussions/14138).

Native target creation (app side, Chapter 11 §11.2.1): the Picture panel creates a child `QWindow` with `setSurfaceType(QSurface::MetalSurface)`, parented to the main `QQuickWindow`, geometry = panel rect in device-independent pixels. `app/src/platform/mac_native_host.mm` (WI-1.463) obtains the layer:

```objc
NSView* view = reinterpret_cast<NSView*>(window->winId());
CAMetalLayer* layer = (CAMetalLayer*)view.layer;          // Qt creates a CAMetalLayer for MetalSurface windows
```

and passes `DisplayTarget{Kind::MetalLayer, layer, nullptr, w*dpr, h*dpr, dpr, caps...}`. `render/src/platform/macos_metal.mm` then:

```objc
layer.wantsExtendedDynamicRangeContent = YES;                 // EDR on
layer.pixelFormat = (enc == ScRgbLinear16F) ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGR10A2Unorm;
layer.colorspace  = (enc == ScRgbLinear16F) ? CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB)
                  : (enc == Pq10)           ? CGColorSpaceCreateWithName(kCGColorSpaceITUR_2100_PQ)
                                            : CGColorSpaceCreateWithName(kCGColorSpaceITUR_2100_HLG);
layer.edrMetadata = (enc == Pq10) ? [CAEDRMetadata HDR10MetadataWithMinLuminance:min_nits maxLuminance:max_nits opticalOutputScale:10000]
                  : (enc == Hlg10) ? [CAEDRMetadata HLGMetadata] : nil;   // scRGB: none; we tone-map ourselves
layer.displaySyncEnabled = YES;
```

(Apple docs: https://developer.apple.com/documentation/metal/using-color-spaces-to-display-hdr-content, https://developer.apple.com/documentation/quartzcore/caedrmetadata.) Then `vkCreateMetalSurfaceEXT(instance, &(VkMetalSurfaceCreateInfoEXT){ .pLayer = layer }, …)` and `pl_vulkan_create_swapchain(vk, &(struct pl_vulkan_swapchain_params){ .surface = surf, .present_mode = VK_PRESENT_MODE_FIFO_KHR, .surface_format = { VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT } })` — in spirit: `struct pl_vulkan_swapchain_params` of the pinned libplacebo v7.349.0 has no `surface_format` field and `pick_surf_format()` never picks `EXTENDED_SRGB_LINEAR_EXT`, so at the pin the surface passes `pl_swapchain_colorspace_hint({BT.2020, LINEAR})` and gets `{R16G16B16A16_SFLOAT, BT2020_LINEAR_EXT}`, and the `CAMetalLayer` colour space is `kCGColorSpaceExtendedLinearITUR_2020` to match what MoltenVK sets (switch back to `EXTENDED_SRGB_LINEAR_EXT` / `kCGColorSpaceExtendedLinearSRGB` once a libplacebo bump brings `PL_COLOR_TRC_SCRGB`; `active_encoding()` reports `ScRgbLinear16F` either way; WI-4.450 accepts `BT2020_LINEAR_EXT` too, #470). MoltenVK also sets the layer colourspace from the requested `VkColorSpaceKHR`; the explicit assignments above are belt-and-braces and make the "system PQ" option possible.

Default encoding on macOS = **`ScRgbLinear16F`** (libplacebo tone-maps to `headroom × sdr_white`, 1.0 = SDR white; deterministic, same code path as Linux/Android apart from the target). Option **"System PQ pass-through"** = `Pq10` + `kCGColorSpaceITUR_2100_PQ` + `CAEDRMetadata.hdr10` with `ToneMap::None`, for checking what macOS does with the signal. `sdr_white_nits` is not exposed by macOS (EDR is relative to the user's brightness); it is reported as "relative" in the Display panel and nits in `Pick`/`Measurements` are content-side values (always true: measurements are computed from the source, §10.7).

Headroom polling: `[NSScreen maximumExtendedDynamicRangeColorComponentValue]` read on `NSApplicationDidChangeScreenParametersNotification`, on window-screen change, and every **500 ms** by a timer while NATIVE mode is active (the value changes with ambient brightness and with HDR content appearing elsewhere). `maximumPotentialExtendedDynamicRangeColorComponentValue` > 1.0 defines `hdr_capable`. A change > 5 % triggers `retarget()` with the new `headroom` (libplacebo re-derives the tone curve; no swapchain recreation).

### 10.4.2 Linux (Vulkan + Wayland `color-management-v1`; X11 → SDR)

Requirements: Wayland session; compositor with `wp_color_manager_v1`: **KWin ≥ 6.4** (Plasma 6.4 ships the final v1 protocol; earlier Plasma 6.x used the `xx-` drafts), **Mutter ≥ 48** (GNOME 48), wlroots ≥ 0.19 / Sway 1.12 (Vulkan renderer); **Mesa ≥ 25.1** Vulkan WSI (exposes `VK_EXT_swapchain_colorspace` HDR spaces and `VK_EXT_hdr_metadata` over Wayland when the compositor supports the protocol: https://www.phoronix.com/news/Mesa-Vulkan-WSI-HDR-CM, protocol: https://www.phoronix.com/news/Wayland-CM-HDR-Merged). NVIDIA proprietary and X11/Xwayland: `hdr_capable = false`, reason string shown in the Display panel.

Target creation: the Picture panel creates a child `QWindow` with `setSurfaceType(QSurface::VulkanSurface)` and `setVulkanInstance(ovtVulkanInstance)` where `ovtVulkanInstance` is a `QVulkanInstance` created by the app with extensions `VK_KHR_surface`, `VK_KHR_wayland_surface`, `VK_EXT_swapchain_colorspace`, `VK_KHR_get_surface_capabilities2`. Qt Wayland implements child windows as `wl_subsurface`s (desynchronised), so the child moves/resizes with the panel without protocol work in OVT. The app obtains `VkSurfaceKHR surf = QVulkanInstance::surfaceForWindow(child)` and passes `DisplayTarget{Kind::VulkanSurface, (void*)surf, (void*)vkInstance, …}`. The surface then enumerates `vkGetPhysicalDeviceSurfaceFormatsKHR`; HDR is available iff the list contains `{A2B10G10R10_UNORM_PACK32, HDR10_ST2084_EXT}` (preferred → `Pq10`) or `{R16G16B16A16_SFLOAT, EXTENDED_SRGB_LINEAR_EXT}` (→ `ScRgbLinear16F`). Otherwise `init()` falls back to `Srgb8` and sets `last_error() = "RND-0040 no HDR surface format"`. Mesa's WSI performs the `wp_color_management_surface_v1` tagging; OVT MUST NOT create its own colour-management surface object for that `wl_surface` (a surface may have only one; protocol error otherwise). Qt's own Wayland colour-management client (a later Qt 6.x than the pinned 6.8.3 LTS, D5) only acts on windows that request an HDR `QRhiSwapChain` format, which OVT never does.

Display luminance (for `DisplayCaps`): `render/src/platform/linux_wayland.cpp` binds its own `wl_registry` on the `wl_display*` from `qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()->display()` (public API since Qt 6.5), binds `wp_color_manager_v1` and every `wl_output` (v4, with `name` events), calls `wp_color_manager_v1_get_output()` → `wp_color_management_output_v1_get_image_description()` → `wp_image_description_v1_get_information()` and reads the events `primaries`, `target_primaries`, `target_luminance (min, max)`, `target_max_cll`, `target_max_fall`. Outputs are matched to `QScreen` by `wl_output.name == QScreen::name()`. If the manager is absent: `hdr_capable=false, reason="compositor lacks wp_color_manager_v1"`.

### 10.4.3 Android (SurfaceView + dataspace, EGL path; ADR-014)

The Kotlin shell (Chapter 11 §11.5) owns a `SurfaceView` sibling of the `QtQuickView`, below the Qt UI at the `SurfaceView` default z-order (chapter 4 FR-AND-002 wins; no `setZOrderMediaOverlay` call, #436), positioned at the Picture panel rect. In `surfaceCreated`, the shell passes the `Surface` to JNI; `render/src/platform/android_egl.cpp` does:

```c
ANativeWindow* win = ANativeWindow_fromSurface(env, jsurface);
// 1. Dataspace BEFORE the EGL surface exists, and AGAIN after eglCreateWindowSurface (libEGL resets the window
//    dataspace from EGL_GL_COLORSPACE) before the first eglSwapBuffers; a non-zero rc of either call is RND-0050 (#436)
int32_t ds = (enc == Pq10) ? 163971072 /* ADATASPACE_BT2020_PQ  = STANDARD_BT2020|TRANSFER_ST2084|RANGE_FULL */
           : (enc == Hlg10)? 168165376 /* ADATASPACE_BT2020_HLG = STANDARD_BT2020|TRANSFER_HLG|RANGE_FULL */
           : 281083904 /* ADATASPACE_BT709 = STANDARD_BT709|TRANSFER_SMPTE_170M|RANGE_LIMITED (SDR, chapter 4 FR-AND-002; log name SRGB; #436) */;
int rc = ANativeWindow_setBuffersDataSpace(win, ds);           // <android/native_window.h>, API 28; 0 on success
// 2. EGL config: RGB10A2 for PQ/HLG, RGBA8 for SDR
EGLint attribs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                     EGL_RED_SIZE, 10, EGL_GREEN_SIZE, 10, EGL_BLUE_SIZE, 10, EGL_ALPHA_SIZE, 2, EGL_NONE };
// 3. Surface attribs: if EGL_EXT_gl_colorspace_bt2020_pq / _hlg are present, also tag the EGL surface
EGLint sattr[] = { EGL_GL_COLORSPACE_KHR, (enc == Pq10) ? EGL_GL_COLORSPACE_BT2020_PQ_EXT : EGL_GL_COLORSPACE_BT2020_HLG_EXT, EGL_NONE };
EGLSurface s = eglCreateWindowSurface(dpy, cfg, win, has_ext ? sattr : NULL);
// 4. Static metadata (EGL_EXT_surface_SMPTE2086_metadata, EGL_EXT_surface_CTA861_3_metadata): EVERY attribute is the real value × EGL_METADATA_SCALING_EXT (= 50000)
eglSurfaceAttrib(dpy, s, EGL_SMPTE2086_DISPLAY_PRIMARY_RX_EXT, (EGLint)(prim.red.x * EGL_METADATA_SCALING_EXT)); /* ... GX,GY,BX,BY,WX,WY */
eglSurfaceAttrib(dpy, s, EGL_SMPTE2086_MAX_LUMINANCE_EXT, (EGLint)(max_nits * EGL_METADATA_SCALING_EXT)); eglSurfaceAttrib(dpy, s, EGL_SMPTE2086_MIN_LUMINANCE_EXT, (EGLint)(min_nits * EGL_METADATA_SCALING_EXT));
eglSurfaceAttrib(dpy, s, EGL_CTA861_3_MAX_CONTENT_LIGHT_LEVEL_EXT, (EGLint)(max_cll * EGL_METADATA_SCALING_EXT)); eglSurfaceAttrib(dpy, s, EGL_CTA861_3_MAX_FRAME_AVERAGE_LEVEL_EXT, (EGLint)(max_fall * EGL_METADATA_SCALING_EXT));
// 5. libplacebo on this context
pl_opengl gl = pl_opengl_create(log, &(struct pl_opengl_params){ .egl_display = dpy, .egl_context = ctx, .make_current = ..., .release_current = ... });
pl_swapchain sw = pl_opengl_create_swapchain(gl, &(struct pl_opengl_swapchain_params){ .swap_buffers = ovt_egl_swap, .framebuffer = { .id = 0, .flipped = false }, .max_swapchain_depth = 2 });
```

The numeric dataspace constants are those of `<android/data_space.h>`; the implementer MUST compile against the NDK header names and keep the literal values only in the unit test `test_android_dataspace.cpp` as a guard. `ANativeWindow_setBuffersDataSpace` returning non-zero → `hdr_capable=false` for this session and `RND-0050`. Android HDR dataspaces are full range by definition; libplacebo's PQ target (`PL_COLOR_LEVELS_FULL`, set by `pl_frame_from_swapchain` for GL swapchains with our explicit `target.repr.levels = PL_COLOR_LEVELS_FULL`) matches.

Shell-side calls (Kotlin, `android/app/src/main/kotlin/org/openvideotools/studio/HdrSurfaceView.kt`, WI-0.052/WI-A.400):

- `window.colorMode = ActivityInfo.COLOR_MODE_HDR` (API 26) before the surface is created.
- API ≥ 35: `surfaceView.setDesiredHdrHeadroom(2.0f)` in the mixed SDR/HDR layout (the panel layout, §11.5.2), `8.0f` in the player layout (§11.5.8), controls shown or hidden (`systemBarsMode` `player` or `immersive`; switching with the controls would make HDR highlights pump); the call is made on every API ≥ 35 display, SDR ones included, and is not guarded by `hdr_capable`, since it only affects how an HDR layer is composited (accepted `spec-question` #1998). Both values are ceilings: while HDR content is shown the app requests `min(content_peak / 203, cap)`, rounded to 0.01 and never below 1.0 (the platform refuses values between 0 and 1; `requested = max(round(min(peak / 203, cap) × 100) / 100, 1.0)`, and the same value is logged as `desiredHeadroom=<v>` with two decimals; accepted `spec-question` #2039), with the cap 8.0 in the player layout and 2.0 in the panel layout; when the content's peak is unknown (no MaxCLL and no mastering metadata), or no HDR content is shown, it requests the cap itself; the compositor limits the request to what the display supports, so "max supported" of FR-AND-003 needs no extra step (accepted `spec-question` #2000; the content-derived half is WI-A.404b). The Activity's window (`COLOR_MODE_HDR`) is asked for the same value with `Window.setDesiredHdrHeadroom` (API 35): without it the window's automatic request holds the display above the panel layout's ceiling. In the player layout the platform caps the window at that automatic value (informative: `maxHdrHeadroomOn8bit`, 5 on AOSP main for 8-bit HDR windows), and the higher value reaches the display through the SurfaceView's request (accepted `spec-question` #2022). (Google's guidance: https://android-developers.googleblog.com/2025/09/hdr-and-user-interfaces.html).
- API ≥ 34: `display.isHdrSdrRatioAvailable` / `display.hdrSdrRatio` + `registerHdrSdrRatioChangedListener` → `headroom` → `retarget()`.
- Supported HDR types: `display.mode.supportedHdrTypes` (`Display.Mode.getSupportedHdrTypes()`, API ≥ 34); on API 28–33 `display.hdrCapabilities.supportedHdrTypes` (`Display.getHdrCapabilities()` is deprecated in API 34). Luminance: `display.hdrCapabilities.desiredMaxLuminance/desiredMaxAverageLuminance/desiredMinLuminance` (still the only API for these values) → `DisplayCaps` (https://developer.android.com/media/grow/hdr-playback).
- `TextureView` MUST NOT be used (API ≥ 33 forces SDR; ADR-014).

**Encoding choice on Android:** `Pq10` if `HDR_TYPE_HDR10` or `HDR10_PLUS` is supported; else `Hlg10` if `HDR_TYPE_HLG`; else `Srgb8` (EMBEDDED mode only). NATIVE exists on Android only for `Pq10`/`Hlg10`: a NATIVE start that ends in `Srgb8` for any reason, a refused dataspace (RND-0050) or no 10-bit (RGB10A2) window config from the driver (as a software GL may offer none), goes back to EMBEDDED `Srgb8` exactly as RND-0050 does; the item draws the picture, the host lets the sibling's window go, the NATIVE-mode hole is not cut and View ▸ HDR output is unavailable for the rest of the process. PictureHost checks the surface's active encoding after a NATIVE retarget to an Android window and after each NATIVE frame (a dataspace refused once the EGL surface exists rebuilds it as `Srgb8`, step 5) and falls back then. sRGB on the sibling's window is a bug (accepted `spec-question` #1826, Reviewer D). Two failure classes (#1844): `RND-0050` (the window refused the HDR dataspace) and `RND-0051` (no 10-bit window config) turn HDR off for the whole process, View ▸ HDR output stays unavailable and nothing retries; any other NATIVE failure (`RND-0002`) is latched in the host only, the menu stays available, and the host retries only when the request changes (HDR output turned off and on) or the item moves to another window, on desktop also on a change of the probed `hdr_capable`. Source HLG on an HDR10-only display is converted to PQ by libplacebo (correct per BT.2100 with 1000-nit OOTF).

**`AHardwareBuffer` alternative (optional, phase A later):** Vulkan rendering into `AHardwareBuffer`-backed `VkImage`s (`VK_ANDROID_external_memory_android_hardware_buffer`), presented with `ASurfaceControl` + `ASurfaceTransaction_setBuffer` / `_setBufferDataSpace(ADATASPACE_BT2020_PQ)` / `_setHdrMetadata_smpte2086` / `_setHdrMetadata_cta861_3` (API 29). Chosen only if GLES performance misses the 33 ms Android budget (FR-BLK-018 / D5) on the Android reference device (chapter 14 §14.9.2) by > 2×; it keeps the dataspace path and avoids Vulkan swapchain colourspaces (unreliable per Arm: https://community.arm.com/support-forums/f/graphics-gaming-and-vr-forum/54708/).

### 10.4.4 ChromeOS spike (WI-A.402) — procedure and pass/fail

Purpose: decide whether an Android `SurfaceView` tagged `BT2020_PQ` reaches an HDR Chromebook display as HDR through ARCVM/Exo (unverified; Appendix B.4).

Procedure (hardware: one HDR-capable Chromebook or Chromebook + HDR monitor over USB-C; a colorimeter if available):

1. Build `android/spike-hdr/` (a 200-line Kotlin + NDK app, no Qt): full-screen `SurfaceView`, dataspace PQ, RGB10A2, draws six patches at PQ code values for 1, 100, 203, 1000, 4000, 10000 nits. Code = `round(E' · (2^10 − 1))` for full range and `round(E' · 876 + 64)` for limited range, with `E' = ((c1 + c2·Y^m1) / (1 + c3·Y^m1))^m2`, `Y = L / 10000` (ST 2084 inverse EOTF, constants of §10.7.2): **full range 153, 520, 594, 769, 923, 1023; limited range 195, 509, 573, 723, 855, 940** (the generator of §10.9.2 computes them from the same formula and writes them to `*.expected.json`) plus a strip of system-UI white (an ordinary `TextView` background `#FFFFFF`).
2. Log: `Display.getMode().getSupportedHdrTypes()` (API 34+; `getHdrCapabilities().getSupportedHdrTypes()` below), `isHdr()`, `hdrSdrRatio` (API 34+), `ANativeWindow_setBuffersDataSpace` return code, `eglQueryString(EGL_EXTENSIONS)` (look for `EGL_EXT_gl_colorspace_bt2020_pq`), `adb shell dumpsys SurfaceFlinger | grep -i dataspace`.
3. Measure (colorimeter) or observe each patch.

Pass iff **all**: (a) `supportedHdrTypes` non-empty; (b) dataspace call returns 0; (c) the 1000-nit patch measures ≥ 2.0 × the system-UI white patch luminance (or, without a colorimeter, is unmistakably brighter than UI white and the 203-nit patch matches UI white within visual tolerance); (d) the 100-nit patch is darker than UI white. Fail → ChromeOS runs EMBEDDED SDR only, the Display panel says "HDR not passed through by ChromeOS", and the result (device, ChromeOS version, Android version, dataspace rc, measurements) is recorded in `docs/dev/chromeos-hdr-spike.md`. Partial (a,b pass; c fails) → file a ChromeOS bug and keep the SDR fallback.

### 10.4.5 Display-capability detection and the "Display capabilities" panel

```cpp
// render/include/ovt/render/display_caps.h
struct DisplayCaps {
  bool hdr_capable;                 // can enter NATIVE mode now
  bool hdr_active;                  // output is currently HDR (user setting / headroom > 1)
  float headroom;                   // current, 1.0 if SDR
  float potential_headroom;         // maximum the display can reach (macOS "potential"; others = max_nits/sdr_white)
  float sdr_white_nits;             // 203 unless the platform reports it; macOS: NaN ("relative")
  float max_nits, min_nits, max_fall_nits;   // 0 = unknown
  bool supports_pq, supports_hlg, supports_scrgb;
  bool wide_gamut;                  // primaries >= P3
  char primaries_name[16];          // "BT.709", "P3", "BT.2020", "unknown"
  char source[32];                  // "NSScreen", "wp_color_manager_v1", "Display.Mode.supportedHdrTypes", "none"
  char reason[96];                  // why not capable: "X11 session", "compositor lacks wp_color_manager_v1", "no HDR surface format", "HDR disabled in display settings", ...
  char platform_detail[128];        // e.g. "Mesa 25.1.3 radv; KWin 6.4.2", "Android 15 API 35; HDR10,HLG", "macOS 15.5; XDR"
};
OVT_RENDER_API DisplayCaps display_probe(const DisplayTarget& where /* kind + native identify the screen */);
```

Algorithm (one function per platform, same order):

1. Session check: X11 → not capable ("X11 session"). Android API < 26 → not capable.
2. Protocol/API availability: macOS `maximumPotentialExtendedDynamicRangeColorComponentValue > 1.0`; Wayland `wp_color_manager_v1` bound and `wl_output` image description reports `target_luminance.max > 203`; Android `display.mode.supportedHdrTypes` non-empty (SDR panels such as the Pixel Tablet report an empty array → `hdr_capable = false`, `reason = "display has no HDR mode"`).
3. Surface-format check (desktop): create a probe `VkSurfaceKHR` (macOS: on a 1×1 hidden layer; Linux: the real child window) and require an HDR format pair (§10.4.2).
4. Luminance: macOS `headroom = maximumExtendedDynamicRangeColorComponentValue`; Linux `max_nits/min_nits/max_fall` from the image description, `headroom = max_nits / 203`; Android `max_nits = desiredMaxLuminance`, `headroom = hdrSdrRatio` (API 34+) else `max_nits / 203`.
5. `hdr_active = hdr_capable && headroom > 1.05`.

Re-probe triggers: screen change, 500 ms timer (macOS), `wp_image_description` change events (Linux), `HdrSdrRatioChangedListener` (Android), `onConfigurationChanged` (Android).

**Panel contents** (Chapter 11 §11.3.15 renders this table; one row per field): Screen name; HDR capable (yes/no + reason); HDR active; Output encoding in use (`Srgb8`/`ScRgbLinear16F`/`Pq10`/`Hlg10`); Headroom now / potential; SDR white (nits or "relative"); Max / min / max-FALL luminance (nits); Supported transfers (PQ, HLG, scRGB); Primaries; Source API; Platform detail; libplacebo version and `pl_gpu` name (`gpu->glsl`/driver string); last probe time; a button "Re-probe" and a button "Show test pattern" (renders `pq_patches_1000` into the surface).

---

## 10.5 Overlay rendering

Overlays are rendered by `libovt-render` into an **overlay layer**: an RGBA8 sRGB `pl_tex` the size of the drawable, cleared to transparent, drawn with the passes below, and handed to libplacebo as `pl_frame.overlays[0]` (`struct pl_overlay { .tex, .repr = {RGB, FULL, PL_ALPHA_PREMULTIPLIED}, .color = {BT_709, SRGB}, .mode = PL_OVERLAY_NORMAL, .parts = one full-size part }`). libplacebo blends it in linear light and maps its white to **SDR white (203 nits)** on HDR targets, which implements the SDR-white scaling rule R-OVL-1 without any overlay-shader knowledge of the target. (libplacebo's `pl_overlay` is the mechanism mpv uses for OSD/subtitles.) The **id buffer** (§10.5.7) is a second R32_UINT `pl_tex` drawn by the same passes.

All overlay passes are written with libplacebo's raw pass API (`pl_pass_create` / `pl_pass_run`, `libplacebo/gpu.h`), GLSL 3.30 / ES 3.00 compatible, so the same code runs on Vulkan, MoltenVK and GLES. Instancing is implemented by **vertex pulling**: the vertex buffer holds only a `uint8 corner` per vertex and the per-instance data lives in a texture read with `texelFetch(instances, ivec2((VID / K) % W, (VID / K) / W), 0)` where `VID` is `gl_VertexIndex` (Vulkan) or `gl_VertexID` (GL) — `pl_gpu->glsl.vulkan` selects the macro — and `K` is the vertex count per instance. This avoids SSBOs in vertex shaders (not guaranteed on GLES 3.1) and `pl_pass`'s lack of an instance count.

**Backends and the GL dialect (#1530).** Overlays MUST work on Vulkan (Linux), MoltenVK (macOS) and libplacebo's OpenGL ES backend at GLES ≥ 3.0 / GLSL ES 3.00 (Android, ADR-014, R-ARCH-5, FR-GUI-030); a pass that refuses a GPU without `glsl.vulkan` is a defect. On GL the pass constants are `pl_var` uniforms (the GL backend has `max_pushc_size == 0`), per-draw vertices stream through `pl_pass_run_params.vertex_data` (libplacebo uploads them into the pass's own VBO, so they do not depend on `max_buf_size`, which is 0 on GLES: no overlay pass may create a `pl_buf` there), samplers are bound by name (`glUniform1i`, no `layout(binding = N)`), and `VID` is the macro above. Instance data in `RGBA32F` or integer textures is sampled only with `texelFetch` (not filterable on ES 3.00) and uploaded with `pl_tex_upload` without a PBO. Every pass's shader body is a **single source** compiled for both dialects behind a dialect prelude (the version line, the `VID` macro, the constants block and how vertices and constants are bound); forked GLSL files are not allowed. libplacebo is not patched for this (enabling its GLES PBO path would change the Android picture and HDR path). **GLES pass formats (#1530 second addendum):** libplacebo's GLES 3.0 backend registers only 8-bit unorm, 8/16-bit integer and 16F formats (`norm16` needs `GL_EXT_texture_norm16`, 32F and 32-bit integer formats are absent), and 16F is too coarse for coordinates, so on GLES the heatmap value is stored as `R16UI` (the same 65 536 levels as `R16` unorm, `float(v) / 65535.0` in the prelude; every range is normalised to [min, max] before quantisation exactly as on Vulkan, so the two goldens agree to the last level) and line endpoints as `RGBA16UI` **relative fixed point, never absolute integer pixels**: MV arrows and lines store the vector itself in the codec's native MV unit (1/4 sample for H.264 and HEVC, 1/8 for AV1) biased by 32768, the origin being the integer block position from the instance index (exact for every legal MV: HEVC ±2¹⁵ quarter samples and AV1 ±2¹⁴ eighth samples fit; out-of-range values from a corrupt stream are clamped identically on both backends); other lines (block and CTU grids, partition edges, the compare split) use integer sample positions, or 1/16-sample fixed point relative to their cell when a producer has a fractional position. The shader body reads endpoints and values only through prelude macros (for example `OVT_ENDPOINT(i)`, `OVT_HEAT(i)`) that each dialect defines, so the single-source rule holds: one body file, only the prelude and the upload format differ. The WI-A.408 PR body lists every producer of line endpoints and its encoding. The port is WI-A.408 (part a, render side: dialect layer, fill, lines and misc passes, `caps()`, `RND-0080`; WI-A.408c: the app side, "n/a (renderer)" and the Diagnostics rows; WI-A.408b: arrows, labels and sample values, id buffer; merge order a, c, b).

**Where a pass cannot be created** (on any backend: a GPU that lacks a format or limit the pass needs), the picture keeps rendering and `Renderer::init()` still succeeds; the surface sets the pass's bit in `caps().unavailable_overlay_passes` with its reason (`overlay_pass_error()`, §10.2.7), raises **`RND-0080`** once per surface and pass (§10.10), leaves `last_error()` empty (no red badge), and the host shows the overlay modes that need that pass disabled as "n/a (renderer)" in the overlay-mode menu and the Legend, the same pattern as "n/a (plugin)" (chapter 11 §11.3.2). `RND-0002` is reserved for init failures that leave no picture; only those show the chapter 11 error state.

### 10.5.1 Data layouts

| Overlay | GPU data | Size at 4K (518,400 cells) | Rebuilt when |
|---|---|---|---|
| **Grid lines** (per level) | line list: `struct { float x, y; uint8 color_idx; uint8 pad[3]; }` (12 B/vertex), 8 vertices per block rect, generated **only for blocks intersecting the visible image rect and only for levels whose smallest block is ≥ 6 device px** | bounded by viewport: ≤ (viewport_px / 36) × 8 vertices ≈ 0.46 M vertices for a 1920×1080 viewport (5.5 MB) | frame, zoom crossing a level threshold, pan beyond the 25 % margin pre-fetched around the viewport |
| **Partition (slice/tile) boundaries** | same line list (only `Slice` and `Tile` rects of `PartitionInfo` produce segments; `SliceSegment`, `TileGroup` and `Substream` are not spatial boundaries; shared edges emitted once), colour `GridPartition`, 2 px, dashed via fragment `fract()` on a distance attribute | ≤ 4 k vertices | frame |
| **Pred-mode fill / skip hatch / ref-idx fill** | per-cell attribute texture `cells_w × cells_h` `RGBA8UI`: R = `PredKind`, G = `ref0+1`, B = `ref1+1`, A = flags (bit0 skip, bit1 merge, bit2 bi) | 960×540 × 4 B = 2 MB | frame |
| **Heatmap** | per-cell `R16_UNORM` texture (value normalised to `heatmap_min..max`), plus 5 static 256×1 `RGBA8` LUT textures | 960×540 × 2 B = 1 MB | frame, heatmap source/range change |
| **MV arrows** | instance texture `RGBA32F` + `RGBA32UI` pair, one texel per arrow: `{ox, oy, vx, vy}` (block centre and vector in luma samples) and `{color_idx \| flags<<8, id, 0, 0}`; 9 vertices per arrow as a `PL_PRIM_TRIANGLE_LIST` without index buffer (6 for the shaft quad, 3 for the head; `pl_pass` has no line primitive, issue #645) | 518,400 texels × 32 B = 16.6 MB; 4.67 M vertices (`uint8` corner buffer 4.7 MB, static) | frame, `mv_scale` |
| **Intra directions** | reuse arrow pass with the shaft quad of the arrow template (K = 9, head collapsed): one stroke per leaf `Block` whose cells share one `intra_mode_y`, else one per 4×4 cell (the rule of chapter 6 §6.8.2); a 1-device-px (× dpr) line through the region centre, 80 % of the region's shorter side long, colour row 20, no head, R-MV-1 visibility (cell ≥ 4 device px); angles: H.264 Table 8-2 (0 V, 1 H, 3 DDL, 4 DDR, 5 VR, 6 HD, 7 VL, 8 HU; 16/17 = Intra_16x16 V/H), H.265 Table 8-5 `intraPredAngle` (modes 2–17 horizontal `(−32, A)`, 18–34 vertical `(A, −32)`), AV1 `Mode_To_Angle` + `AngleDeltaY × 3°` from the `Av1Block` extension; DC, planar, plane, smooth, Paeth, PCM, palette and IntraBC draw nothing (issue #644) | ≤ 518 k | frame |
| **Deblock edges** | cell pass over a per-cell `RG8UI` edge-class texture built from `deblock_bs_v/h` (R = class of the left edge, G = of the top edge; 0 none, 1 weak, 2 strong per the §10.5.2 rows 13/14 mapping; 2 B per cell, 1 MB at 4K) (#745) | bounded by viewport pixels, no per-zoom/pan rebuild → **only drawn when cells ≥ 8 device px**; bands pixel-snapped to round(dpr) px with the row-13 halo | frame |
| **Labels** | glyph instance texture `RGBA32F`: `{x, y, glyph_u, glyph_v}` + `RGBA8`: `{scale, color_idx, 0, 0}`; 6 vertices per glyph; glyph atlas `R8` 1024 px wide × as tall as the glyphs need (1024×368 for the 101 glyphs: 22 columns × 5 rows of 45×73 cells; issue #648) SDF (DejaVu Sans Mono, 95 ASCII glyphs + `→ ↑ ↓ ← − ·`, 48 px source, 8 px spread, generated by `tools/gen_sdf_atlas.py` into `render/fonts/dejavu_sans_mono_sdf.h`) | labels exist only when a cell is ≥ 24 device px: ≤ 80×45 = 3,600 cells visible at 1080p → ≤ 36 k glyphs (10 chars) | frame, zoom, pan, label content |
| **Selection / probe / rect** | ≤ 64 vertices immediate | — | every render |
| **Id buffer** | `R32_UINT` drawable-size texture; cleared to 0 | 1920×1080 × 4 B = 8.3 MB | every render |

Cell attribute textures are indexed by image position: fragment shader computes `cell = ivec2(floor(image_xy / 4.0))` from the inverse view transform and uses `texelFetch` (nearest, no filtering).

LUT generation (`tools/gen_luts.py`, run at build time, output checked in): `viridis` from matplotlib's `_cm_listed.py` data (CC0, github.com/BIDS/colormap); `cividis` from pnnl/cmaputil (Nuñez, Anderton, Renslow 2018; Battelle Memorial Institute BSD-style licence recorded as `LicenseRef-Battelle-cmaputil` in `tools/license_policy.toml` and `LICENSES/`, owner decision 2026-11-14 — until that entry lands `render/luts/cividis.h` is not shipped and `Lut::Cividis` falls back to the viridis texture, #471); `turbo` from Google's polynomial approximation (Apache-2.0, https://gist.github.com/mikhailov-work/0d177465a8151eb6ede1768d51d476c7); `jet` and `hot` from matplotlib's segment definitions. Each is 256 RGBA8 entries, index 0 = minimum.

### 10.5.2 Colour conventions (normative RGBA hex, straight alpha; `render/include/ovt/render/overlay_colors.h` `kOverlayColors[]`, included by `overlay_set.h`)

| Index | Meaning | RGBA |
|---|---|---|
| 0 | Intra (`PredKind::Intra`) fill | `#2ECC40` A `0x66` (40 %) |
| 1 | Inter L0 / first ref (arrow, fill) | `#FF851B` A `0xFF` arrows; fill A `0x4D` |
| 2 | Inter L1 / second ref | `#B10DC9` A `0xFF`; fill A `0x4D` |
| 3 | Bi-prediction (both lists; `MotionVector.flags` bit0) | `#00E5FF` A `0xFF`; fill A `0x4D` (arrows for L0 and L1 of a bi block are still drawn in colours 1 and 2 unless layer `MvBi` is on, which draws both in cyan) |
| 4 | Skip (`PredKind::Skip`) | hatch: 45° lines, 4 device px period, `#AAAAAA` A `0x99` over transparent |
| 5 | IntraBC | `#20C997` A `0x66` |
| 6 | PCM / lossless | `#FFDC00` A `0x66` |
| 7 | Palette | `#F012BE` A `0x66` |
| 8 | Grid CTU / SB / MB | `#FFFFFF` A `0xE6` (2 px) |
| 9 | Grid CU / Block | `#FFFF00` A `0xCC` (1 px) |
| 10 | Grid PU / sub-MB | `#00FFFF` A `0xB3` (1 px) |
| 11 | Grid TU / TXB / transform 4×4-8×8 | `#FF00FF` A `0x99` (1 px) |
| 12 | Slice / tile boundary | `#FF4136` A `0xFF` (2 px dashed 8/4) |
| 13 | Deblock edge, weak: any non-zero `deblock_bs` value not in row 14 (H.264 bS 1–2, HEVC bS 1, AV1 filterSize 4/6/8; unknown codec: 1) (#745) | `#7FDBFF` A `0xCC` |
| 14 | Deblock edge, strong: an intra block on either side or the codec's longest filter (H.264 bS 3–4, HEVC bS 2, AV1 filterSize 16; unknown codec: ≥ 2); 0 and 0xFF draw nothing (#745) | `#0074D9` A `0xFF` |
| 15 | Selection outline | `#FFFFFF` A `0xFF` 2 px + outer `#000000` A `0xFF` 1 px |
| 16 | Hover outline | `#FFD700` A `0xFF` 1 px |
| 17 | Probe crosshair | `#FF4136` A `0xFF` 1 px |
| 18 | Selection rectangle | `#39CCCC` A `0xFF` 1 px, fill A `0x33` |
| 19 | Label text | `#FFFFFF` A `0xFF` with `#000000` A `0xCC` 1 px SDF outline |
| 20 | Intra direction stroke | `#2ECC40` A `0xFF` |
| 21 | Global / warped MV (flags bit2) | `#FFDC00` A `0xFF` |
| 22–29 | Ref slot 0–7 fills (`RefIdxFill`) | `#E6194B #3CB44B #FFE119 #4363D8 #F58231 #911EB4 #46F0F0 #F032E6`, A `0x66` |
| 30 | Frame type I (shared with GUI) | `#E53935` |
| 31 | Frame type P | `#1E88E5` |
| 32 | Frame type B | `#43A047` |

These values are also the single source for the GUI legend and timeline (Chapter 11 §11.4.5 imports them via `ovt::render::kOverlayColors`). Colour-blind-safe variant (`kOverlayColorsCvd[]`): L0 `#E69F00`, L1 `#56B4E9`, bi `#0072B2`, intra `#009E73` (Okabe-Ito; bi is Okabe-Ito blue rather than `#CC79A7`, whose protanopia distance to L1 is ΔE2000 14.0 and fails WI-2.439 acceptance test 3 — with `#0072B2` the smallest pairwise distance over normal, protan and deutan vision is 17.9 and the colour holds ≥ 3:1 against both black and white, issue #632); row 20 (intra direction stroke) takes the intra role colour `#009E73` at alpha `0xFF` in the CVD table; heatmaps default to viridis. The 1-px halo of each row is a fixed property of the palette, not a per-frame setting: `kOverlayHalo[]` / `kOverlayHaloCvd[]` hold its RGBA (0 = no halo); the overlay passes read it and the contrast test checks it (issue #633).

The colour tables and the legend helper are render-library symbols (WI-2.439), **not** part of the core C API of chapter 12 §12.3 (`core/include/ovt/*.h`); the GUI links `libovt-render` and includes this header directly:

```cpp
// render/include/ovt/render/overlay_colors.h  (WI-2.439; included by overlay_set.h)
namespace ovt::render {
extern const std::array<uint32_t, 33> kOverlayColors;     // RGBA (straight alpha), index = row of the table above
extern const std::array<uint32_t, 33> kOverlayColorsCvd;  // colour-blind-safe variant; same indices
extern const std::array<uint32_t, 33> kOverlayHalo;       // RGBA of the row's 1-px halo, 0 = none (issue #633)
extern const std::array<uint32_t, 33> kOverlayHaloCvd;    // same for the colour-blind-safe palette
enum class LegendShape : uint8_t { Fill, Line, Arrow, Hatch, Gradient, Text };  // swatch kind (chapter 11 §11.4.5)
constexpr uint8_t kLegendNoColor = 0xFF;                  // color_index of a Gradient entry (bar drawn from cfg.lut)
struct LegendEntry {
  uint8_t      color_index;   // row of the table above, or kLegendNoColor
  uint32_t     rgba;          // from the active palette
  OverlayLayer layer;         // the layer bit this entry explains
  const char*  label_key;     // translation key, e.g. "legend.inter_l0"; the GUI runs it through qsTr
  LegendShape  shape;         // issue #633
};
}  // namespace ovt::render

/// Legend data for the GUI (chapter 11 §11.4.5). Fills `out` (capacity `cap`) with one entry per colour of each layer enabled in `cfg.layers`
/// (a multi-colour layer such as PredFill, RefIdxFill, DeblockEdges or Selection gets one entry per colour, all carrying its layer bit; issue #633),
/// in draw order (§10.5.6), from `kOverlayColorsCvd` when `cvd` is true; returns the number of entries needed (may exceed `cap`;
/// call again with a larger buffer). `noexcept`; never allocates.
size_t ovt_render_legend(const ovt::render::OverlayConfig& cfg, bool cvd, ovt::render::LegendEntry* out, size_t cap) noexcept;
```

### 10.5.3 Grid generation algorithm

```
input: FrameAnalysis.blocks (tree), visible image rect V (expanded by 25 % each side), zoom, cfg.layers
for level in [CTU, CU, PU, TU] (codec mapping: H.264 MB→CTU slot, SubMB→PU slot, 4x4/8x8 transform→TU slot, no CU; AV1 SB→CTU, Block→CU, TXB→TU, no PU):
  if layer bit not set: continue
  min_px = smallest block side at this level (from blocks) * zoom
  if min_px < 6: continue                                      # R-GRID-1: never draw sub-6-px grids
  for block in blocks with kind == level and rect ∩ V ≠ ∅:     # iterate blocks[0].children recursively, prune by rect
    emit 4 lines (8 vertices) for block.rect edges (x, y, x+w, y+h), colour index per level
a shared edge belongs to two neighbouring blocks; to keep a doubly covered edge at the same alpha as a single one, **each edge is emitted exactly once**: every block emits only its **left and top** edges, and blocks touching the right/bottom picture boundary additionally emit those outer edges. (Rationale: libplacebo's `pl_blend_params` has only per-factor fields — `src_rgb/dst_rgb/src_alpha/dst_alpha` — and no blend-equation field, so a MAX equation (`GL_MAX`, available in GLES 3.0 core as `glBlendEquation(GL_MAX)`; `VK_BLEND_OP_MAX`) cannot be requested through `pl_pass`; emitting each edge once is portable and needs no scratch layer.)
```

Pixel snapping: in the vertex shader, line endpoints are transformed to device space and snapped to pixel centres (`floor(p) + 0.5`) so 1-px lines are crisp at every zoom; thickness is drawn as screen-aligned quads (2 triangles per line, so the "line list" is expanded to 6 vertices per line in the vertex shader via vertex pulling of the two endpoints; `K = 6`).

### 10.5.4 MV arrow pass

**List coding (single source for chapter 11 §11.6).** L0 and L1 arrows share one head geometry and differ by colour (§10.5.2) **and** by shaft pattern: L1 shafts are dashed 4 px on / 2 px off in device pixels (bit 1 of the instance `flags` selects the dash; implemented with the cumulative-length attribute of the line pass, §10.5.3), L0 and bi shafts are solid. This keeps the lists distinguishable without colour (FR-GUI-020 accessibility rule, chapter 11 §11.6 item 4).

Per instance `i` (texel `i`): origin `o` = centre of `MotionVector.rect` (luma samples), vector `v = (mv_x, mv_y) / 16 × cfg.mv_scale` (luma samples). The vertex shader computes device-space `O = view(o)`, `T = view(o + v)`, `L = |T − O|`. If `L < cfg.mv_min_px`: emit a 2×2 px dot at `O`. Else shaft = quad of width 1 px from `O` to `T − 4 px`, head = isoceles triangle with 6 px base and 6 px length at `T` (sizes × `device_pixel_ratio`). Colour by `list` and flags: list 0 → index 1, list 1 → index 2, both (bi) with `MvBi` → index 3, flags bit2 (global/warped) → index 21. Sub-block MVs (flags bit3: affine/OBMC) are drawn from their own `rect` centres (the plugin emits one `MotionVector` per sub-block). Field MVs (bit4) are drawn unchanged (vertical component in field units is a known inaccuracy; `Diagnostic RND-0060` once).

Visibility rule R-MV-1: arrows are drawn only when `cell_px = 4 × zoom ≥ 4` (a cell is ≥ 4 device px); above that bound the number of visible arrows is ≤ `viewport_px / 16` (518,400 at a 3840×2160 viewport). Instance textures hold all MVs of the frame (built once per frame); culling is done in the vertex shader by collapsing off-screen instances to degenerate triangles (zero cost beyond vertex processing).

### 10.5.5 Heatmap and label content

Heatmap value per cell `v ∈ [0, 1]` = `(x − min) / (max − min)` with the source column of `CellGrid`: `QP` (default range 0–51 for H.26x, 0–255 for AV1), `BitsX8` (`log2(1 + bits_x8/8)`, auto range), `MvMagnitude` (`sqrt(mv0_x² + mv0_y²)/16`, auto), `TxSize` (`tx_log2_w + tx_log2_h`, 4–12), `FilterIdx`, `RefIdx`, `IntraMode`, `MetricMap` (host-provided u16, e.g. per-block PSNR scaled to 0–65535 over the GUI's chosen range), `Custom`. The fragment shader: `color = texture(lut, v).rgb; alpha = cfg.heatmap_alpha` — cells with "not applicable" (−1 / 0xFF) get alpha 0.

Labels (`LabelContent`): one string per **block** (not per cell) — on the leaf blocks (those `CellGrid.block_id` names) until a later WI adds the cycle level to `OverlayConfig`, after which the GUI's level index (chapter 11 §11.3.9) selects CTU/CU/PU labels (issue #648) — centred in the block, font size = `clamp(cell_px / 2, 9, 18) × dpr`; drawn only when `block_px_min ≥ cfg.label_zoom_threshold` (24). Strings: `BlockSize` "16x8"; `PredMode` "I"/"P"/"B"/"S"(kip)/"IBC"; `QP` "27"; `Bits` "312b" (bits_x8/8); `MvValues` "L0 −12,+3" in **quarter-sample units for H.264/HEVC and eighth-sample for AV1** (codec-native display; conversion from the 1/16 storage is a shift); `IntraMode` codec-numbered with name where known ("DC", "PLANAR", "ANG 26", "D45_PRED"); `TxType` "DCT2", "DST7", "ADST_FLIPADST"; `RefIdx` "L0[0]"; `BlockId` decimal.

### 10.5.6 Draw order (ascending; later passes over earlier)

1. Video (libplacebo `pl_render_image`, with overlays composited last by libplacebo — the overlay layer itself is drawn into in this order:)
2. Heatmap
3. Pred-mode / ref-idx fills
4. Skip hatch
5. Grid TU → PU → CU → CTU (fine first so coarse lines win)
6. Slice/tile boundaries
7. Deblock edges
8. Intra direction strokes
9. MV arrows: L1, then L0, then bi (cyan) so L0 reads on top of L1 by default
10. Hover outline, selection outline
11. Labels
12. Probe crosshair, selection rectangle

Id buffer writes happen in passes 3 (block fills write `block_id + 1`, enabled even when the fill layer is invisible — a separate "id-only" run of the fill pass with colour write masked) and 9 (arrows write `0x80000000 | mv_index`). Later passes do not write ids.

### 10.5.7 Picking algorithm

```
Pick VideoSurface::pick(px, py):
  (ix, iy) = inverse view transform (§10.2.3); hit = inside coded picture
  cell = (ix/4, iy/4); block_id = grid.block_id[cell]                      # CPU, O(1), always available when a FrameAnalysis is set
  id = idbuf_cpu[px, py]                                                   # from the last completed readback
  if id & 0x80000000: mv_index = id & 0x7FFFFFFF                           # arrows take precedence over blocks
  code[] = plane samples read from a 64×64-sample window around the cursor that the surface re-downloads with pl_tex_download
           whenever the cursor moves > 32 samples from the last window centre (≤ 3 × 8 KB per download; Picture memory is
           not retained by the surface, so textures are the source of truth)
  rgb_linear / nits / pq / xy: computed on the CPU from code[] with the same H.273 mapping (render/src/color/cpu_convert.cpp,
           shared with §10.7 tests; PQ EOTF per ST 2084 Eq. 4.1, HLG per BT.2100 Table 5 with Lw = 1000 and gamma 1.2)
```

Id-buffer readback: after each `render()`, the surface issues `pl_tex_download` of the full id buffer into a host-visible `pl_buf` (8.3 MB at 1080p; ~1 ms on UMA, asynchronous) and polls with `pl_buf_poll`; `pick()` uses the latest complete buffer (at most one frame stale — acceptable since the host re-picks on every mouse move). On GLES, where libplacebo offers no host-readable `pl_buf` (#1530), the surface downloads a 1×1 region at the last cursor position instead with `pl_tex_download` into host memory (`ptr`, no `pl_buf`; a synchronous `glReadPixels`, acceptable for the on-demand `pick()`; WI-A.408b; its cost on tilers is WI-A.405's concern) (`pick()` then reflects the previous frame's cursor; the GUI issues a redundant `pick()` after `render()`). `code[]` on GLES (#1089): the `R8`/`R16` plane textures are not `PL_FMT_CAP_HOST_READABLE` there (GLES has no texture download), so the surface reads the sample(s) under the cursor through a renderable copy that mirrors the id-buffer 1×1 rule: either a blit of the plane window into an `R8`/`R16` renderable texture read with `glReadPixels` on an FBO, or a tiny pass that writes the raw code into an `RGBA8`/`R32UI` renderable target and reads that back (WI-A.407). Until WI-A.407 lands `Pick.code[]` is unset on GLES and the FR-PLN-002 status-bar value is missing on Android (gap recorded in WI-A.403, PR #727); `Pick` itself is unchanged.

### 10.5.8 Performance plan (FR-BLK-018 / NFR-003; 4K reference: 3840×2160, 518,400 cells; 8K: 2,073,600 cells)

| Step | 4K cost (M1, measured target) | Technique |
|---|---|---|
| Plane upload (10-bit 4:2:0 as R16: 16.6 + 8.3 MB) | ≤ 2.0 ms | `pl_upload_plane` with persistent staging; skipped when `generation` unchanged |
| libplacebo render (4K → 1080p viewport, bilinear, no peak detect) | ≤ 4.0 ms | `pl_render_image`; shader cache `pl_cache` saved to `~/.cache/ovt/plcache.bin` |
| Cell attribute + heatmap textures (2 MB + 1 MB) | ≤ 0.5 ms | built on a worker thread, uploaded with `pl_tex_upload` |
| MV instance textures (16.6 MB) | ≤ 3.0 ms build (4 threads, SoA → texel), ≤ 1.0 ms upload | built on worker threads in `OverlayBuilder::build()`; cached per (decode_index, frame fingerprint, config) in a per-surface LRU of 8 built sets of CPU arrays (#706) |
| Grid tree (`build_grid_tree`, CPU, outside the frame total: built once per frame fingerprint and cached with the set, #706) | measured by `bench_overlay_build_grid` (chapter 14 §14.9.3; budget set from the idle M4 run plus 25 %, #1143) | built on a worker thread in `OverlayBuilder::build()`; lazy or viewport-limited build is the follow-up if the idle figure exceeds 16 ms |
| Selection rects (`build_selection_rects`, CPU, outside the frame total) | included in `bench_overlay_build_grid` (#1143) | as above |
| Arrow pass (4.67 M vertices, K = 9) | ≤ 3.0 ms | vertex pulling; off-screen instances collapsed |
| Grid lines (≤ 0.46 M vertices) | ≤ 0.5 ms | viewport culling R-GRID-1 |
| Labels (≤ 36 k glyphs) | ≤ 0.3 ms | SDF atlas |
| Id buffer + readback | ≤ 1.0 ms | async |
| **Total** (frame; the CPU build rows are gated by `bench_overlay_build` and `bench_overlay_build_grid`, not by this sum) | **≤ 15.3 ms** | measured by `bench_overlay_4k_mv_arrows` (chapter 14 §14.9.3), GPU timers via `pl_timer` |

8K rule R-8K-1: with 2.07 M cells the full-frame MV instance textures are 66 MB and 14.5 M vertices; the builder therefore switches to **viewport-culled instance building** when `cells > 1,048,576`: only MVs whose rect intersects the 25 %-expanded viewport are written (≤ 1.3 M at a 4K viewport with 4-px cells), rebuilt when the viewport leaves the margin. Grid, heatmap and labels are already bounded by the viewport. Android/ChromeOS budget (D5): p95 ≤ 33 ms (30 fps) at 1080p content on the Android reference device (Pixel Tablet, chapter 14 §14.9.2); 4K content on Android uses R-8K-1 culling at `cells > 262,144`.

---

## 10.6 Per-plane and diagnostic views

### 10.6.1 Plane modes (shader behaviour)

| `plane_mode` | Behaviour |
|---|---|
| 0 YUV | Normal libplacebo path (`pl_render_image`). |
| 1 Y | The surface builds a **second `pl_frame`** whose single plane is the Y texture with `repr.sys = PL_COLOR_SYSTEM_RGB`, declared with `components = 3`, `component_mapping = {R, G, B}` (the single-channel texture samples as `(r, 0, 0)`; libplacebo merges only a plane's first `components` channels into the frame, so a `{0, −1, −1}` mapping would leave G and B untouched and the picture would come out red, #465), and a custom shader hook (`pl_hook` at `PL_HOOK_RGB_INPUT` with `input = PL_HOOK_SIG_TEX`, body `color.rgb = color.rrr;`) that replicates Y to R,G,B before the merge. The hook takes the texture, not the pre-sampled colour, because input stages are resizable and the returned shader must fix its own output size; and it applies `pl_color_repr_normalize` itself, because a hook shader replaces libplacebo's plane sampling and with it the bit-depth scaling of LSB-aligned 10/12-bit codes in R16 textures (#465). `repr.levels` = content range (so limited 64–940 expands to black–white) unless `raw_code_values`, in which case `repr.levels = PL_COLOR_LEVELS_FULL`, `transfer = SRGB` on both source and target and **dithering off for that render** (§10.3.5; pass-through is exact only without it, #465) so code values pass through unchanged to display values (`display = code >> (bit_depth − 8)` for 8-bit targets; 10-bit targets show the top 10 bits). `color.primaries = BT_709`. In HDR content, plane views are **always SDR views of code values** (never tone-mapped): they show what the encoder stored. |
| 2 U / 3 V | Same construction with the chroma texture as the single plane at **chroma resolution** (the frame reports the chroma plane size; crop scaled by `sub_x/sub_y`), upscaled with **nearest** to the viewport; `repr.levels = PL_COLOR_LEVELS_FULL` always (a limited-range expansion would map the neutral code to 130/255, not mid-grey; `raw_code_values` changes only the target pass-through for U/V; FR-PLN-001, #465); value remapping in a tiny custom `pl_shader` (`pl_shader_custom`): `g = (c − 0.5) + 0.5` i.e. identity on normalised full-range chroma, so neutral chroma (code 512 of 10-bit) is mid-grey. A tint (U → blue/yellow axis `rgb = (0.5 − d, 0.5 − d, 0.5 + d)`, V → red/cyan) is **deferred**: `ViewState` (§10.2.3) has no tint flag, adding one is a public header change for a later work item, and WI-1.408 does not implement it (#465). |
| 4 gray | Normal path but chroma planes replaced by a 1×1 neutral texture (planes 1 and 2 of the `pl_frame` point to a constant mid-code texture: 128·2^(b−8) in the plane's bit depth) → correct luma rendering including tone mapping, no colour. |
| rotation / fields | `ViewState.rotation ∈ {0, 90, 180, 270}` (from `TrackInfo.rotation`, chapter 08, or user override) is applied as `pl_frame.rotation = PL_ROTATION_0/90/180/270` so the picture is upright; picking and the view transform operate in the rotated image space. `ViewState.field_mode ∈ {Frame, TopField, BottomField, Weave}` for interlaced pictures (`Picture.interlaced`, `top_field_first`): `TopField`/`BottomField` upload every second row of each plane (stride doubled, height halved) and display it at double vertical zoom; `Weave` is the default frame view; `Frame` shows the stored frame with a 1-px field-parity tint of the odd rows when `show_field_tint`. |

### 10.6.2 Magnification and sample-value text

- R-ZOOM-1: `zoom ≥ 1.0` → nearest-neighbour (`pl_filter_nearest`); `zoom < 1.0` → `ViewState.downscale` filter. Chroma upsampling to luma resolution for display follows `chroma_upscale`.
- R-ZOOM-2: zoom steps in the GUI are powers of two from 1/32 to 64 plus "fit"; the renderer accepts any positive double.
- R-ZOOM-3: sample-value text appears when `zoom ≥ 24` (device px per luma sample) and `show_sample_values`: in plane modes 1–3 the value of that plane's sample (decimal; hex with `0x` once a public-header WI adds `OverlayConfig.hex_values` to §10.2.5 — until then the GUI's Dec|Hex toggle affects the panels but not the picture text, issue #648) centred in each sample; in mode 0 the Y value only; at `zoom ≥ 48` in mode 0 three lines "Y/U/V" (U/V from the co-sited chroma sample). Text colour auto-contrasts: white with black outline over values < 50 % grey, black with white outline otherwise.
- R-ZOOM-4: a 1-px sample grid (`#808080` A `0x66`) is drawn at `zoom ≥ 8`.

### 10.6.3 Pixel probe output

`Pick` (§10.2.6) feeds the GUI's probe read-out. Definitions: `code[]` are the stored code values; `rgb_linear` is linear light in the **content** primaries with 1.0 = 203 nits (libplacebo convention, i.e. `nits = value × 203`); `nits_luminance = Y` of XYZ computed with the content primaries' RGB→XYZ matrix (BT.2020: `Y = 0.2627 R + 0.6780 G + 0.0593 B`; BT.709: `0.2126, 0.7152, 0.0722`; P3-D65: `0.2290, 0.6917, 0.0793`) × 203; `nits_maxrgb = max(R,G,B) × 203`; `pq_code = PQ_OETF(nits_maxrgb / 10000)`; `cie_x = X/(X+Y+Z)`, `cie_y = Y/(X+Y+Z)`. For SDR content (`transfer` BT.1886/sRGB) the same formulas apply with the SDR assumption peak 203 nits.

### 10.6.4 Difference and compare views

All compare modes operate on **picture B resampled into A's coded grid** (identity when sizes match; `allow_scale_b` otherwise). B is converted on the CPU inside `set_compare()` against the slot A present at that moment (chroma nearest, depth shift, bilinear resize with `allow_scale_b`), because the caller's buffers are valid only until the call returns (§10.2.1); a host that changes both calls `set_frame()` first and calls `set_compare()` after every `set_frame()` while a compare mode is active, otherwise B stays converted for the old A until the next `set_compare()` (#478). Modes:

- `SideBySide`: viewport split in two along `split_axis` (Vertical = left|right); each half is its own viewport for the §10.2.3 mapping (pan at the half's centre) and shows its picture with the same zoom/pan (locked); the 2-px `#FFFFFF` divider covers the last pixel of the first half and the first of the second (#478).
- `Split`: one viewport; fragments left/above `split_position` take A, others B; the same 2-px divider at `round(split_position × extent)`; the GUI drags it.
- `Overlay`: `out = (1 − α)·A + α·B` on the linear FP16 intermediates (target primaries, 1.0 = 203 nits) after each is rendered with `pl_render_image` ×2 into offscreen textures; the blend pass applies the target's transfer itself, without dither (#478).
- `Flicker`: alternate A/B every `flicker_period_ms`; the surface requests redraws via the host's timer (it does not own a clock).
- `Difference`: computed in the **code-value domain per plane**, before any colour conversion, in a custom `pl_shader`: with `a, b ∈ [0,1]` = `code / (2^bd − 1)` (B shifted to A's bit depth), per plane `d_p = |a_p − b_p|`. Output grey `g = clamp(gain × d, 0, 1)` — written **directly as the output code value** (`out = round(g × 255)` for 8-bit targets; no transfer function is applied, so 1 code value of difference at gain `G` shows as `round(G × 255 / (2^bd − 1))` grey) — where `d = d_Y` for `diff_plane = 0`, `d_U/d_V` for 1/2 (at chroma resolution, nearest), `max(d_Y, d_U, d_V)` for −1 (chroma sampled nearest to luma). `diff_signed`: `g = clamp(0.5 + gain × (a − b) / 2, 0, 1)` (mid-grey = equal). `diff_false_color`: `rgb = turbo(g)`. The result is presented as a full-range BT.709 sRGB SDR frame (no tone mapping): on `Srgb8` the grey is written as the code value; on `ScRgbLinear16F`, `Pq10` and `Hlg10` the same sRGB SDR value is converted to the target encoding with SDR white = 203 nits (BT.709 → BT.2020 for PQ/HLG), and dividers are SDR white in the target encoding (#478). The GUI shows the gain as "×N" and the implied threshold ("1 code value = N/1023 grey" etc.).
- Status read-out: a reduction pass over the visible region computes `MSE_Y` (and U, V) → `PSNR_p = 10·log10((2^bd − 1)² / MSE_p)` in code values; the result is `Measurements.region_psnr[3]`. `render()` records the visible region; `measure()` runs the row-sum reduction and a small synchronous download (rows × 4 bytes per plane) only when the host asks (WI-4.452 may fold it into the asynchronous readback). Finite values are reported unclamped (they can exceed 99 dB); 99.0 is the documented stand-in for +inf, and a GUI that wants to say "identical" checks `MSE = 0`, not 99.0 (#478). This is a *display* convenience; authoritative metrics come from Chapter 9.
- Overlays (§10.5) describe slot A in the full viewport, so they are drawn in `Single` and in `Flicker`'s A phase only (#478).
- Plane modes (§10.6.1) apply to every slot drawn in `SideBySide`, `Split`, `Flicker` and the `Overlay` blend, so A and B show the same plane; `raw_code_values` applies only to views drawn in the target's own encoding and is ignored in the `Overlay` blend, which renders into the linear FP16 intermediate; `Difference` keeps its own `diff_plane` and ignores `plane_mode` (#623).

Mismatch states: B has different chroma format or bit depth → B is converted (chroma: nearest; depth: shift) with a yellow "converted" badge supplied via `last_error() = "RND-0011 B converted: 4:2:2→4:2:0"`. Different sizes without `allow_scale_b` → `RND-0010`: `SideBySide`, `Split`, `Overlay` and `Flicker` show B at its own size with the shared zoom/pan; `Difference` shows a hatch and `region_psnr` stays −1 (#478).

---

## 10.7 HDR analysis measurements on GPU

### 10.7.1 Linear-light texture

For measurements the surface renders picture A once more (or, when `plane_mode == 0` and no compare mode, re-uses an intermediate) into a **measurement texture** `M`: `RGBA16F` at the **full crop size** (no downsampling: MaxCLL, min and FALL are exact; `s` of §10.7.3 selects only the histogram's sample grid; #473), `target.color = { primaries = source primaries, transfer = PL_COLOR_TRC_LINEAR, hdr.max_luma = 10000 (HLG sources: the source Lw, see below), hdr.min_luma = the source's inferred black (otherwise libplacebo lifts blacks to a 1000:1 SDR contrast, #473) }`, `tone_mapping_function = &pl_tone_map_clip`, no dithering, no peak detection, `upscaler/downscaler = pl_filter_box`. Because the target peak (10000) is ≥ any source peak, libplacebo performs **no tone mapping** and `M = linear light × (1/203)`: `nits = M × 203` (`PL_COLOR_SDR_WHITE`). HLG sources are linearised by libplacebo with the BT.2100 OOTF at `Lw` = the source's MDCV peak (1000 when absent); because `pl_color_space_infer_map` runs the OOTF at the *target* peak when the target is HDR, `M.hdr.max_luma` is set to that Lw for HLG sources (10 000 would read 75 % HLG as 1161 nits instead of 203); HLG output never exceeds Lw, so nothing is tone-mapped (#473). SDR sources are linearised with their EOTF and scaled so that reference white = 203 nits. Dolby Vision is measured after reshaping (what is displayed).

### 10.7.2 Per-pixel quantities (compute in a fragment pass `measure_prep.frag` into `Q`: `RGBA16F`)

```
rgb = texelFetch(M).rgb * 203.0            // nits, content primaries
maxrgb = max(rgb.r, max(rgb.g, rgb.b))     // CTA-861.3 MaxCLL basis
Y = dot(rgb, luma_coeffs)                  // CIE Y (nits), coefficients per primaries (§10.6.3)
pq = PQ_OETF(maxrgb / 10000.0)             // ST 2084 Eq. 5.1 (inverse EOTF): m1=0.1593017578125 m2=78.84375 c1=0.8359375 c2=18.8515625 c3=18.6875
XYZ = rgb_to_xyz(rgb); xy = XYZ.xy / sum(XYZ)
Q = vec4(maxrgb, Y, pq, out_of_gamut_flags)   // flags bit0: outside BT.709, bit1: outside P3 (§10.7.8)
```

### 10.7.3 Reductions and subsampling

- MaxCLL / min / FALL: a fragment-shader reduction chain with 8×8 → 1 steps over `Q.r` writing one `RGBA32F` target per level holding `(max, sum, min, 0)` (#473): 4K → 480×270 → 60×34 → 8×5 → 1×1 (4 passes). The final texel is downloaded (`pl_tex_download`, 16 bytes). `fall_nits = sum / pixel_count`. **No subsampling** for these (exact over all pixels of the crop).
- Histogram (1024 PQ bins), waveform, vectorscope, CIE xy are accumulated by a **compute pass** through `pl_dispatch`: a per-work-group shared-memory histogram and integer `atomicAdd` into a `uint32` storage buffer (`uint[1024]` for the histogram; one buffer per scope texel grid), which a fragment pass then resolves into the scope textures (§10.7.6). Counts are exact and order-independent, so results are deterministic. Point accumulation with additive float blending is **not** used (a `pl_pass` would need `6 × samples` vertices and a custom vertex shader `pl_dispatch` cannot run), so `RND-0070` is never raised and stays registered but unused (D2). A GPU without compute shaders gets no measurements: `measure().valid` stays `false` and one stderr line says why (#473, #512). libplacebo's GLES backend reports no compute shaders (it checks only `GL_ARB_compute_shader` with GLSL ≥ 4.20, and leaves `max_ssbo_size` at 0 outside its PBO block), so on Android `measure().valid` stays `false` on every device, GLES 3.1/3.2 included, and the scope panels show "n/a (renderer)" from `caps().measurements_available == false` with the reason in `measurements_error()` (§10.2.7; chapter 11 §11.3.14; one `RND-0080` Warning `measurements unavailable: {reason}` per surface; #1534). WI-A.409 (M4.3) lifts this with libplacebo patch 0004 (compute on GLES ≥ 3.1, no PBOs) once the WI-A.408 GLES goldens prove the picture unchanged; until then the chapter 16 §16.6.6 phase-4 track-A gate ("Scopes render on HDR Chromebook") cannot pass. Subsampling factor `s = max(1, ceil(sqrt(pixels / 2,073,600)))` (≤ 2.07 M samples: 4K → `s = 2`, 8K → `s = 4`, 1080p → 1); the sample grid is fixed (top-left of each `s×s` block) so results are deterministic. `sampled_pixels` reports the count.
- 99.99th percentile MaxCLL: from the histogram: smallest bin `i` such that cumulative count ≥ `0.9999 × sampled_pixels`; `max_cll_p9999_nits = PQ_EOTF((i + 1) / 1024) × 10000`. Resolution ≈ 0.1 % PQ.

### 10.7.4 Running (sequence) values

The GUI/CLI compute MaxCLL/MaxFALL over a range by stepping frames and calling `measure()`; the surface itself is per-frame. `ovt hdr --measure` (Chapter 12 §12.2.11; this chapter's WIs call it "hdr-scan") uses the CPU twin `ovt_hdr_measure` (chapter 12 §12.3.12, FR-HDR-006 phase 3), not a surface (#1295; chapter 4 wins).

### 10.7.5 False colour (Table 10.7-1)

When `ViewState.false_color`, the displayed frame is replaced by `Q`-derived colours in a dedicated pass (`false_color.frag`) and presented as an SDR sRGB frame:

| Band | Range of `maxrgb` (nits) | Colour (sRGB) |
|---|---|---|
| 0 | < 1 | `#1F1F5C` (deep blue) |
| 1 | 1 – 100 | grey ramp: `#404040` at 1 nit → `#C0C0C0` at 100 nits (log interpolation) |
| 2 | 100 – 203 | `#2ECC40` (green; up to SDR reference white) |
| 3 | 203 – 1000 | `#FFDC00` (yellow) |
| 4 | 1000 – 4000 | `#FF851B` (orange) |
| 5 | > 4000 | `#FF4136` (red) |

Band boundaries are inclusive at the lower end. `Measurements.false_color_band_fraction[6]` is counted in the accumulate pass per sampled pixel on `max(R,G,B)` with the Table 10.7-1 edges (the same test `false_color.frag` uses), over the same sampled pixels as the histogram; the 1/1024 PQ histogram bins straddle the edges (99.91 nits and the 100-nit edge share bin 520), so the histogram cannot reproduce the fractions exactly (#490). For reference the PQ codes of the boundaries are 1 nit ≈ 0.1499, 100 ≈ 0.5081, 203 ≈ 0.5807, 1000 ≈ 0.7518, 4000 ≈ 0.9026. The legend is drawn by the GUI (Chapter 11).

### 10.7.6 Luminance waveform

Target `W`: 1024 × 512 `Rgba16F` holding `log2(1 + count)` per channel (R = G = B in luminance mode; R, G, B are the three parade channels), A = 1: `ExternalTexture.format` is a `DisplayTarget::OffscreenFormat`, which has no `R32F`, and 11 mantissa bits keep counts to about 1 % (#512). Every scope texture is written by the compute accumulation of §10.7.3 and a resolve pass. Column = `clamp(floor(sample_x / crop_w × 1024), 0, 1023)`. Row (two axis modes): **log nits** (default): `row = 511 × (log10(clamp(L, 1e-4, 1e4)) + 4) / 8` (0.0001–10 000 nits over 8 decades); **PQ code**: `row = 511 × pq(L)`; texel `y = 511 − clamp(floor(row), 0, 511)`, so the brightest values are at the top like the other two scopes (#512). `L` is **CIE Y in nits** in luminance mode and R, G or B in nits for the parade (for neutral content Y = maxrgb, #512). The axis mode, parade switch and vectorscope gain are the `MeasureConfig { enum class WaveformAxis { LogNits, PqCode } waveform_axis; bool rgb_parade; float vectorscope_gain; }` of a later work item that adds `VideoSurface::set_measure_config()` (a public header change, owner approval there); until then the surface measures with the defaults log nits, luminance, gain 1, and the options exist internally and are tested (#512). Display: the GUI draws `W.rgb` as log counts through a LUT (intensity, green or white) with horizontal reference lines at 1, 100, 203, 1000, 4000, 10000 nits labelled by the GUI.

### 10.7.7 Vectorscope and CIE xy

Vectorscope `V`: 512 × 512 `Rgba16F` of `log2(1 + count)` like `W` (#512). Per sampled pixel compute **BT.2020 non-constant-luminance** `Cb, Cr` from the PQ-encoded signal: `R'G'B' = PQ_OETF(rgb_2020 / 10000)` (content RGB converted to BT.2020 primaries first via XYZ), `Y' = 0.2627R' + 0.6780G' + 0.0593B'`, `Cb = (B' − Y')/1.8814`, `Cr = (R' − Y')/1.4746`, then `u = 256 + Cb × 512 × gain`, `v = 256 − Cr × 512 × gain` (`gain` 1 or 2), texel = `floor`; a point within one texel outside the plot is clamped onto the edge (at gain 1, 100 % BT.2020 red lands on `v = 0` and blue on `u = 512`), a point further out is dropped (gain 2 drops saturated colours) (#512). Overlays drawn by the GUI: the BT.2020 100 % colour-bar hexagon (R, Y, G, C, B, M points), and the BT.709 and P3 primaries/secondaries converted to BT.2020 `CbCr` at 100 % saturation (precomputed table in `render/src/measure/gamut_tables.cpp`, 12 values each: the 6 colours R, Y, G, C, B, M × (Cb, Cr); "100 %" = linear 1.0 = 10 000 nits in that gamut, converted to BT.2020 via XYZ (D65), PQ-encoded and run through the formula above; P3 is P3-D65; #512).

CIE xy `X`: 512 × 512 `Rgba16F` of `log2(1 + count)` like `W`, covering `x ∈ [0, 0.8]`, `y ∈ [0, 0.9]`: `u = x / 0.8 × 512`, `v = (1 − y / 0.9) × 512`, `floor` and the same edge rule as `V`; pixels with `X + Y + Z = 0` (black) have no chromaticity and are skipped (#512). The GUI overlays the spectral locus (CIE 1931 2° observer, 5-nm table 380–700 nm, 65 points, embedded `cie1931_locus.h`: `x, y` computed from the ISO/CIE 11664-1 colour-matching functions as redistributed by colour-science 0.4.7, BSD-3-Clause, with a one-line attribution in the header and a `THIRD_PARTY_NOTICES.md` row; an analytic fit of the CMFs is not used, being off by up to 0.24 in `xy` at 700 nm; #512), the Planckian/D65 white point and the 709 / P3 / 2020 triangles.

### 10.7.8 Gamut-clip overlay and histogram image

Out-of-gamut flags (§10.7.2): convert linear content RGB to BT.709 RGB (3×3 via XYZ); normative rule (#490): a pixel is outside BT.709 when a component is below `−0.002 × max(largest component, 0.001)` (0.2 % of the pixel's own level, the fixture's `gamut_tolerance_linear`; an exact `< 0` would flag half-float noise of in-gamut pixels) or when a component exceeds the **container peak** × 1.002, where the peak in M units (1.0 = 203 nits) is SDR reference white (1.0), the HLG `Lw` used for linearisation, or 10 000 nits for PQ (not the mastering peak) — so the P3 blue stripe of `p3_saturation` (BT.709 `(0, 0, 1.0976)`) counts as outside; same rule for P3. Display mode `gamut_clip_overlay`: pixels outside 709 are tinted magenta `#FF00FF` A `0x99` and outside P3 cyan `#00FFFF` A `0x99` (a pixel outside P3 gets cyan, magenta marks pixels outside BT.709 only) over a greyscale picture whose grey is the PQ inverse EOTF of CIE Y in nits written as an sRGB code value, target-independent (libplacebo's `pl_gamut_map_highlight` is *not* used here because its output depends on the target gamut). When `false_color` and `gamut_clip_overlay` are both set, false colour wins (both replace the picture). Both views show the conformance window at its place in the viewport (`ViewState` zoom, pan and scaling filters, whatever `show_cropped` says) and are presented as an SDR sRGB frame **without dithering**, so the band colours land as exact code values on 8-bit targets (#490). Counts go to `Measurements`.

`histogram_image`: 1024 × 256 `RGBA8` rendered from `histogram_pq[]` (log scale bars) for hosts without plotting; the GUI may draw its own from the array.

### 10.7.9 Readback strategy

- All measurement passes run **after** the display render in the same `pl_gpu` submission; they are skipped entirely when no consumer asked (`measure()` not called within the last 2 renders; the HDR panel calls it every frame while visible).
- Downloads (`pl_tex_download` into `pl_buf` with `host_readable`) are double-buffered; `measure()` polls (`pl_buf_poll(buf, 0)`), copies completed data into the returned struct, marks `valid`, and never blocks. First call after a frame change returns the previous frame's data with `measured_frame` identifying it; the GUI shows the frame id next to the values.
- Scope textures are returned as `ExternalTexture` handles for the GUI to display through the same interop as the picture; for CLI use `export_png` dumps them.
- GPU timing via `pl_timer_create/pl_timer_query` fills `gpu_time_ms`.

---

## 10.8 Screenshots and export

```cpp
enum class ExportKind : uint8_t {
  HdrPng16,        // 16-bit RGB PNG, BT.2020 primaries, PQ transfer, full range, cICP chunk (9,16,0,1); no overlays; crop applied; native resolution
  SdrPng8,         // 8-bit sRGB PNG, tone-mapped with the supplied ViewState (tone_map, gamut_map), native resolution, no overlays
  ViewPng8,        // 8-bit sRGB PNG of the current viewport exactly as displayed (zoom, pan, overlays, compare), EMBEDDED-mode rendering; colour type 6 (RGBA) when any texel's alpha is below 255, else colour type 2 (#637)
  ScopeWaveformPng, ScopeVectorscopePng, ScopeCiePng   // 8-bit RGB PNG of the scope textures: channel = round(255 * v / v_max), v = log2(1 + count), v_max over the image (#512); measures picture A synchronously
};
```

Rules: `HdrPng16` is produced by an offscreen `Rgb10A2`-equivalent render into an `RGBA16` UNORM texture with `target.color = {BT_2020, PQ}`, `repr.bits.color_depth = 16`, no dither, then written with **lodepng** (zlib licence, vendored `third_party/lodepng`) as colour type 2, bit depth 16, with a `cICP` chunk per the PNG Third Edition (W3C, https://www.w3.org/TR/png-3/#cICP-chunk) — values `colour_primaries = 9, transfer_function = 16, matrix_coefficients = 0, video_full_range_flag = 1`. For HLG sources `transfer_function = 18` and the data stays HLG-encoded (libplacebo target `HLG`). A PQ/HLG source also gets `mDCV` when it has mastering primaries and a mastering peak, and `cLLi` when it has MaxCLL (PNG Third Edition; both before `IDAT`; written through lodepng's native `cicp_*`, `mdcv_*` and `clli_*` `LodePNGInfo` fields, lodepng ≥ 20261102); SDR sources and `SdrPng8` get neither (issue #637). SDR sources exported as `HdrPng16` are written as 16-bit sRGB (`cICP 1,13,0,1`). `SdrPng8` uses the same path with an `RGBA8` sRGB target and `cICP 1,13,0,1`. `view_or_null == nullptr` means the `ViewState` of the last `render()` (the default `ViewState` before the first one); `HdrPng16` always forces 1:1, no dither and no tone mapping (PQ/HLG pass-through), `SdrPng8` forces 1:1 and keeps the view's `tone_map`, `gamut_map`, chroma upscaler and dither (issue #637). File names default to `<stream>_<decode_index>_<display_index>_<kind>.png`.

Per-plane export (`PGM`, `Y4M`) is a **core** function (`ovt_picture_export_plane`, Chapter 12) operating on CPU planes: PGM `P5`, `maxval = 2^bd − 1`, 16-bit big-endian samples when `bd > 8` over the plane's conformance window (#1315); Y4M with the header of `ovt dump --container y4m` (chapter 12 §12.2.6: FFmpeg `yuv4mpeg` chroma tags, `XCOLORRANGE=`, `XCSITING=`), written by the same core builder (WI-2.488b, #1238). The renderer does not duplicate it; the GUI menu "Export plane…" calls core.

Overlay-only export (`ViewPng8` with `background_rgba = 0x00000000` and the picture hidden via a `ViewState` flag `hide_picture`) produces a transparent PNG of the overlays for documentation. `hide_picture` is not yet a `ViewState` member; adding it is a public-header change for a later WI, and until then `ViewPng8` writes RGBA whenever any texel is translucent (issue #637).

---

## 10.9 Test plan

### 10.9.1 Unit tests (`render/tests/`, Catch2, run in CI on all platforms with lavapipe/SwiftShader as the Vulkan device where no GPU exists)

| Test | Checks |
|---|---|
| `test_h273_map` | every row of §10.3.3 tables; MDCV order; unknown-code fallbacks and single logging |
| `test_pq_math` | `PQ_OETF`/`PQ_EOTF` round trip within 1e-6; reference points 1 nit → 0.1499, 100 → 0.5081, 203 → 0.5807, 1000 → 0.7518, 4000 → 0.9026, 10000 → 1.0 (tolerance 5e-4) |
| `test_plane_fill` | `pl_plane_data` for 8/10/12/16-bit × 4:0:0/4:2:0/4:2:2/4:4:4 × siting 0–3: strides, component sizes, `shift_x/y` values (left: −0.5, 0; center: 0, 0; top-left: −0.5, −0.5) |
| `test_overlay_builder` | synthetic `FrameAnalysis` (3 levels, 2 slices): vertex counts per level and viewport, culling at zoom thresholds, instance texel contents for 5 MVs, label strings |
| `test_pick` | id-buffer round trip on a synthetic frame: arrow at known device pixel → `mv_index`; cell → `block_id` |
| `test_hdr10plus_map` | parse the 3 ST 2094-40 payloads `tests/corpora/hdr10plus/{f000,f030,f059}.bin` (extracted from `syn_h265_hdr10plus`, chapter 14 §14.3.3 non-stream fixtures; reference JSON from `ffprobe` frame side data) |
| `test_android_dataspace` | compile-time constants vs NDK header |
| `test_overlay_gles` (in the `ovt_tests_placebo_gles` setup: Mesa surfaceless GLES, GLSL ES pinned to 3.00 even where Mesa offers 3.20; labels `fast`, and `golden` for the golden case) | WI-A.408 / WI-A.408b: the §10.9.2 item 4 overlay goldens *rendered* on GLES and compared under the comparison rule against the lavapipe references; `pick()` round trip; a pass whose creation is forced to fail (test hook) → frame drawn, dependent modes "n/a (renderer)", exactly one `RND-0080` (#1530) |
| `fuzz_hdr10plus`, `fuzz_dovi_rpu_glue` | libFuzzer, 60 s smoke in CI |

### 10.9.2 Golden-image and parity tests (entries of the single manifest `tests/corpora/manifest.json` with tags `patterns` and `render-ref`, chapter 14 §14.3)

1. **Test patterns** generated by `tools/gen_hdr_patterns.py` (NumPy; writes Y4M + encodes with `x265 --lossless` / `aomenc --lossless` into `tests/corpora/patterns/`): `pq_patches_1000.mp4` (6 equal-area patches at 1/100/203/1000/4000/10000 nits — limited-range 10-bit codes 195/509/573/723/855/940, §10.4.4 — 10-bit limited BT.2020 PQ, 1920×1080, 3 frames; the file name records the 1000-nit *reference* patch, the pattern's MaxCLL is 10 000), `hlg_patches.mp4` (HLG 75 % and 100 % white, grey ramp), `sdr709_ramp.mp4`, `p3_saturation.mp4` (P3 primaries outside 709), `siting_checker.mp4` (4:2:0 2×2 checker to verify chroma siting). Corpus ids (chapter 14 §14.3.3 recipe 73, tag `patterns`; there is no separate pattern manifest): `syn_pat_pq_patches_1000`, `syn_pat_hlg_patches`, `syn_pat_sdr709_ramp`, `syn_pat_p3_saturation`, `syn_pat_siting_checker`; the file names above are their aliases (chapter 14 §14.3.5). The HLG demo stream is `syn_hlg_1080p` (recipe 38). Expected values are computed by the generator from ST 2084 and written next to the file (`*.expected.json`: nits per patch, FALL, band fractions, out-of-gamut counts).
2. **Measurement tests**: render each pattern offscreen, `measure()` → MaxCLL within 1 %, FALL within 1 %, band fractions within 0.5 % absolute, `out_of_gamut_709` for `p3_saturation` ≥ 99 % of the saturated area.
3. **libplacebo parity with mpv** (normative definition: Chapter 14 §14.4.15, suite WI-1.575): for the corpus frames listed there (8-bit 709, 10-bit PQ with MDCV, HLG, 4:4:4 12-bit, DV P8, HDR10+), `tests/oracles/mpv_capture.py` produces mpv `gpu-next` references with the fixed flag set of §14.4.15 (same libplacebo major as `third_party/VERSIONS.md`); OVT renders the same frame offscreen (`SdrPng8` with `ToneMap::BT2390`, `dither=false`, `downscale=Bilinear` at 1:1 for the SDR target; PQ pass-through 16-bit PNG for the HDR target). Pass criterion is `tools/imgdiff.py --mode hdr-parity`: **p99 ΔE_ITP ≤ 1.0 and mean ≤ 0.3 for the SDR target, p99 ΔE_ITP ≤ 0.5 for the HDR pass-through** (BT.2124 ΔE in linear light). PSNR gates are not used.
4. **Overlay goldens**: `synthetic_4k_grid.fb`, `synthetic_4k_mv.fb`, `labels_zoom32.fb` rendered to `ViewPng8` at fixed viewport 1920×1080, dpr 1.0 → compared with ≤ 0.1 % differing pixels (SDF text is deterministic; CI uses lavapipe references separate from GPU references, keyed by `pl_gpu` name). **Comparison rule for every 8-bit image golden of this chapter** (overlay, plane-view, compare, measurement and selection goldens alike; #469, #465): golden and render have the same dimensions; a pixel *differs* when any 8-bit channel is more than 2 codes away from the reference (the allowance absorbs last-bit differences of blending and sRGB encode/decode between Vulkan drivers: lavapipe, MoltenVK, Android GPUs); at most 0.1 % of the pixels may differ. A test may assert tighter bounds on named pixels or regions in addition (for example the exact grey 128 of WI-1.408 AT1), never a looser golden rule. On failure the test writes `<name>.actual.png` into the build directory and names both files in the failure message.
5. **Determinism**: every golden render runs twice and must be byte-identical (FR-PLN-101, §10.1.1).
6. **Golden layout**: render image goldens live in `tests/golden/render/<name>.png` (chapter 14 §14.2.2; the goldens named in a work item's Produces line are relative to it; `render/tests/fixtures/` holds inputs only), are rewritten only by `OVT_UPDATE_GOLDEN=1` (chapter 14 §14.4.0, never on CI), and are read and written through the shared test header `render/tests/png_io.h`: 8-bit PNG (colour type 2 or 6) with stored deflate blocks, so the tests need no zlib until WI-1.412 vendors lodepng, after which the header may wrap it (#465, #469).

### 10.9.3 Performance tests

Render benchmarks live in `tests/perf/render/` on the shared Google Benchmark harness of chapter 14 §14.9 (`bench_render_video_4k`, `bench_overlay_4k_mv_arrows`, `bench_overlay_build`, `bench_overlay_build_grid`, `bench_render_first_frame`; run by `tools/perf_run.py` on the self-hosted M1 and Android runners of chapter 14 §14.9.2, budgets in `tests/perf/budgets.json`). Fixtures: `synthetic_4k_mv.fb` (518,400 MVs), `synthetic_8k_mv.fb`, `real_4k_hevc_frame.fb` and `real_1080p_hevc_frame.fb` (from `ovt analyze` of corpus streams; chapter 14 §14.3.3; they supply the coded size only, the rendered picture is a deterministic synthetic 10-bit PQ BT.2020 4:2:0 frame, issue #627), 300 frames each with a scripted pan/zoom path; each benchmark reports p50/p95/p99 CPU and GPU times per step of §10.5.8. Inputs and budgets of all five benchmarks (M1 and `pixel-tablet` rows) are defined only in chapter 14 §14.9.3 and `tests/perf/budgets.json` (D19); this chapter repeats no numbers. The per-pass GPU times of §10.5.8 are reported as benchmark counters, not gated.

### 10.9.4 Manual HDR checklist (release gate, `docs/dev/hdr-checklist.md`)

MacBook Pro XDR: PQ pattern patches measured (i1Display or visual against `Display` panel readout); headroom change when adjusting brightness is tracked within 1 s. Linux Plasma 6.4 + Mesa 25.1 (AMD) and GNOME 48: Display panel reports max nits; PQ pattern 1000-nit patch brighter than UI white. HDR-capable Android device (`android-hdr`, chapter 14 §14.9.2) and HDR Chromebook: §10.4.4 criteria. Pixel Tablet (SDR panel, D12): HDR toggle disabled with reason `display has no HDR mode`, tone-mapped badge shown. Each line has a result cell in the release notes.

---

## 10.10 Diagnostic registry (`RND-*`)

Every `RND-*` code used in this chapter (and by chapter 11, which only displays them) is registered here (chapter 0 §0.7 and chapter 5 §5.7 diagnostic-code rule); the format is `RND-<nnnn>` (no qualifier). Codes marked *log* are reported through `VideoSurface::last_error()` and written through `ovt_log_write(level, "render", code, msg)` of chapter 12 §12.3.4 (ruling of 2026-11-13 on issue #209 item 4; implemented by WI-1.513, wired by WI-1.400b, #1362), through which they reach the GUI log sink of chapter 11 §11.3.16; with no logger installed they are dropped, like the core's own lines (FR-API-006; libplacebo messages take the same path, their levels mapped one to one: fatal → 5, err → 4, warn → 3, info → 2, debug → 1, trace → 0; `libovt-render` cannot tell whether a logger is installed and cannot call the hidden `ovt::log::write` of `libovt_core`; accepted `spec-question` #1932). A coded line's level is its Severity in the table below; a surface created with a non-default `log_prefix` (`"studio"`, `"selftest-reference"`) starts the message with it (`"[RND-0002] studio: renderer init failed: …"`) while the module stays `"render"`; the default prefix adds nothing. A host that wants renderer lines installs its logger before the first `VideoSurface::init()` (the CLI does in `app.cpp`; the Studio installs its logger in `main()` before any QML engine is created, PR #1945, #1938). Codes marked *Diagnostic* are attached to the stream/picture as `Diagnostic` records and reach the Diagnostics panel. Codes are never reused or renumbered.

| Code | Severity | Message template | When raised | Spec reference |
|---|---|---|---|---|
| `RND-0001` | Error (log) | `picture rejected: bit_depth {bd} / sample_bytes {n} unsupported`; or `picture rejected: {bd}-bit planes need a sampleable r16 format` | `VideoSurface::set_frame()` refuses a `Picture` with `bit_depth > 16` or `sample_bytes ∉ {1, 2}` (§10.2.1 rules), or an 12- to 16-bit `Picture` on a `pl_gpu` without a sampleable `r16` (§10.3.1, #1736, WI-A.411); returns without uploading, `last_error()` reports the code | §10.2.1, §10.3.1 |
| `RND-0002` | Error (log) | `renderer init failed: {stage}: {reason}` | `Renderer::init()` cannot create `pl_gpu`, the swapchain or the offscreen target (§10.2.7); `init()` returns `false` and the GUI shows the error state. Init only: an overlay pass that cannot be created is `RND-0080`, never `RND-0002` (#1530). A NATIVE-mode init failure is latched in the host only (View ▸ HDR output stays available): the host retries only when the request changes or the item moves to another window, on desktop also on a change of the probed `hdr_capable`; `RND-0050`/`RND-0051` instead turn HDR off for the whole process (#1844) | §10.2.7 |
| `RND-0010` | Error (log) | `compare slot B is {wb}×{hb}, A is {wa}×{ha}; set allow_scale_b to resample` | compare mode with a B picture of different dimensions and `CompareMode.allow_scale_b == false`; the difference view shows a hatch | §10.2.4, §10.6.4 |
| `RND-0011` | Info (log) | `B converted: {from}→{to}` | compare slot B differs in chroma format or bit depth and is converted (chroma nearest, depth shift); the GUI shows the yellow "converted" badge | §10.6.4 |
| `RND-0020` | Warning (log) | `unknown H.273 code {n} for {field}, assuming {value}` | `h273_map.cpp` meets a `primaries`/`transfer`/`matrix` code outside its tables, transfer 11/12, or matrix 14 with a transfer other than 16/18 (codes 0/2 are silent); once per stream | §10.3.3; H.273 |
| `RND-0021` | Warning (Diagnostic) | `matrix coefficients {n} (chromaticity-derived) are unsupported; rendered approximately as BT.709` | `matrix ∈ {12, 13}` (chromaticity-derived NCL/CL) mapped to `PL_COLOR_SYSTEM_BT_709`; once per stream | §10.3.3 table; H.273 §8.3 |
| `RND-0030` | Warning (Diagnostic) | `DV profile 7 EL ignored` | Dolby Vision profile 7 dual-layer stream: the enhancement layer is not composed, the base layer is shown; once per stream | §10.3.7 |
| `RND-0031` | Info (log) | `DV reshaped` | a Dolby Vision profile 5/8 RPU was applied by libplacebo (`PL_COLOR_SYSTEM_DOLBYVISION`); drives the GUI's "DV" label; absent for pictures without `dovi_rpu` | §10.3.7 |
| `RND-0040` | Warning (log) | `no HDR surface format; falling back to Srgb8` | Wayland/Vulkan or MoltenVK surface offers neither `{A2B10G10R10_UNORM_PACK32, HDR10_ST2084_EXT}` nor an extended-range linear FP16 pair (`{R16G16B16A16_SFLOAT, EXTENDED_SRGB_LINEAR_EXT}`, or `BT2020_LINEAR_EXT` at the pinned libplacebo, #470); `init()` continues in SDR | §10.4.2 |
| `RND-0050` | Warning (log, Diagnostic) | `ANativeWindow_setBuffersDataSpace failed ({code}); HDR output disabled for this session` | Android NATIVE path: the dataspace call returns non-zero; `hdr_capable = false`, EMBEDDED `Srgb8` is used; the app adds one Warning Diagnostics row per surface, no badge (§11.7: badges are for Errors; #1844, Reviewer D). A NATIVE start that ends in `Srgb8` for any other reason (no 10-bit window config) falls back the same way under `RND-0051` (#1826) | §10.4.3 |
| `RND-0051` | Warning (log, Diagnostic) | `10-bit EGL window surface unavailable on this GPU; HDR output disabled for this session` | Android NATIVE path: the driver offers no RGB10A2 window config; `hdr_capable = false`, EMBEDDED `Srgb8` is used; one Warning Diagnostics row per surface, no badge (#1826, #1844, WI-A.454 part b1) | §10.4.3 |
| `RND-0060` | Info (Diagnostic) | `field motion vectors drawn in field units (vertical component approximate)` | first field MV (`MotionVector.flags` bit4) drawn by the arrow pass; once per stream | §10.5.4 |
| `RND-0070` | Info (log) | `float histogram target unavailable (no GL_EXT_color_buffer_float); using 8-bit counts with saturation` | registered, **never raised**: the histogram and scopes use compute atomics, not float blending (#473); kept so the code is not reused (D2) | §10.7.3 |
| `RND-0080` | Warning (Diagnostic) | `overlay pass {pass} unavailable: {reason}` or `measurements unavailable: {reason}` | an overlay pass cannot be created on the current GPU (any backend), or the measurer's init check fails (§10.7, #1534); once per surface and pass (or per surface for measurements); reported through `caps()` (§10.2.7), never through `last_error()`; the picture keeps rendering and the dependent overlay modes or scope panels read "n/a (renderer)" (§10.5, chapter 11 §11.3.2 and §11.3.14; #1530, WI-A.408) | §10.5, §10.2.7 |

---

## 10.11 Work items

Conventions: all paths relative to the repository root; "render tests" = `ctest --test-dir build -R render_`; every WI adds its tests to `render/tests/CMakeLists.txt`. Dependencies on other chapters are named by their WI ranges (Chapter 7 decoders WI-1.1xx, Chapter 6 data model WI-0.0xx, Chapter 11 GUI WI-1.45x).

### Phase 1 — VideoSurface core, libplacebo, macOS EDR, Qt interop, plane views, compare modes

### WI-1.400 — Create `libovt-render` skeleton and libplacebo build integration
**Goal:** An empty `VideoSurface` that initialises a `pl_gpu` on an offscreen target on macOS and Linux.
**Depends on:** WI-0.001 (CMake presets), WI-0.015 (`third_party/libplacebo.cmake`), WI-0.017 (MoltenVK).
**Produces:** `render/CMakeLists.txt`, `render/include/ovt/render/{render_api,video_surface,picture,overlay_set,display_caps,export}.h` (all declarations of §10.2 as given, with `OVT_RENDER_API` and the `"ovt_model_generated.h"` include), `render/src/surface/video_surface_impl.cpp`, `render/tests/test_init.cpp` (reduced per chapter 16 §16.3: `third_party/libplacebo.cmake` is WI-0.015's, MoltenVK acquisition is WI-0.017's).
**Interface:** §10.2.7 `VideoSurface::create/init/resize`; `DisplayTarget::Kind::OffscreenTexture`.
**Steps:** 1. Link `render/` against the libplacebo target of WI-0.015 and the Vulkan loader / MoltenVK of WI-0.017. 2. Write headers verbatim from §10.2. 3. Implement `init()` for `OffscreenTexture` creating `pl_log`, `pl_vk_inst_create`, `pl_vulkan_create`, an `RGBA8`/`RGBA16F` `pl_tex`. 4. `render()` clears to `background_rgba`. 5. `output_texture()` returns the handle; add a download helper for tests. 6. Test: init, render, download, all pixels = background.
**Acceptance tests:** 1. Given `OVT_BUILD_GUI=OFF`, When `cmake --preset linux-x64-debug && cmake --build`, Then `libovt-render.so` links and `render_test_init` passes under lavapipe. 2. Given macOS arm64, When the same, Then it passes with MoltenVK.
**Size:** M.
**Notes / pitfalls:** libplacebo's Meson build needs `glslang` for Vulkan shader compilation; vendor via vcpkg. Keep `pl_log` level at `PL_LOG_WARN` in tests, `PL_LOG_DEBUG` behind `OVT_RENDER_DEBUG=1`. **Overlap:** this WI delivers only the render skeleton and `render/CMakeLists.txt`; WI-0.015 owns `third_party/libplacebo.cmake` and WI-0.017 the MoltenVK acquisition. See chapter 16 §16.3.

### WI-1.400b — `libovt-render` logs through `ovt_log_write` (follow-up to WI-1.400, §16.2.6, #1362)
**Goal:** Route the render library's log lines through the C API emit function instead of stderr, as §10.10 says.
**Depends on:** WI-1.513, WI-1.400.
**Produces:** `render/src/surface/video_surface_impl.cpp` with its two `fprintf(stderr, "[%s] …")` paths (the libplacebo `pl_log` callback and the `RND-*` lines) replaced by `ovt_log_write(level, "render", code, msg)`; `render/tests/test_log_sink.cpp`.
**Interface:** §10.10; chapter 12 §12.3.4.
**Steps:** 1. Map `pl_log_level` to `OVT_LOG_*`. 2. Replace both stderr paths (no stderr fallback: with no logger installed the lines are dropped, #1932). 3. Test with an installed logger.
**Acceptance tests:** 1. Given a test logger installed with `ovt_set_logger`, When `VideoSurface::init()` is forced to fail, Then `RND-0002` arrives through the callback and nothing is printed to stderr. 2. Given no logger installed, When `VideoSurface::init()` is forced to fail, Then nothing is printed to stderr and `last_error()` reports `RND-0002` (#1932).
**Size:** S.
**Notes / pitfalls:** WI-1.400 is Done and is not reopened; no Fable review needed (reviewer D). Accepted `spec-question` #1932: no `ovt_logger_installed()` getter is added; a non-default `log_prefix` starts the message, module `"render"`; a coded line's level is its §10.10 Severity. The Studio's logger is installed at startup, before any QML engine (PR #1945, #1938), so no renderer line is dropped for want of a sink.

### WI-1.401 — Implement `Picture` upload and `pl_frame` construction
**Goal:** `set_frame()` uploads 8/10/12/16-bit planar pictures and fills `pl_frame` per §10.3.1.
**Depends on:** WI-1.400, WI-1.413 (`syn_pat_siting_checker` pattern).
**Produces:** `render/src/pipeline/frame_upload.cpp`, `render/tests/test_plane_fill.cpp`.
**Interface:** §10.2.1 `Picture`, §10.3.1.
**Steps:** 1. Validate `Picture` (R-10.2.1 rules; `RND-0001`). 2. Per plane `pl_plane_data` + `pl_upload_plane` with persistent textures per slot. 3. `repr.bits` from bit depth; chroma siting table; crop. 4. `generation` skip logic. 5. Tests over the format matrix (synthetic ramps), checking `shift_x/y` and that a rendered 4:4:4 8-bit full-range RGB ramp (matrix 0) downloads identically.
**Acceptance tests:** 1. Given a 10-bit 4:2:0 limited ramp, When rendered 1:1 to `Rgba8Srgb`, Then luma code 64 → 0 and 940 → 255 (±1). 2. Given `tests/corpora/patterns/siting_checker.mp4` (`syn_pat_siting_checker`) frame 0, When rendered with siting 1 vs 2, Then chroma shifts by 0.5 sample (golden).
**Size:** M.
**Notes / pitfalls:** never pre-shift 10-bit samples; `pl_upload_plane` may pick a different texture format (e.g. R16 for 8-bit on some GPUs) — read `component_size` back, do not assume.

### WI-1.402 — H.273 → libplacebo colour mapping
**Goal:** Pure functions converting `ovt_ColorDescription` into `pl_color_repr` / `pl_color_space`.
**Depends on:** WI-1.400.
**Produces:** `render/src/color/h273_map.{h,cpp}`, `render/tests/test_h273_map.cpp`.
**Interface:** §10.3.3 tables.
**Steps:** 1. Implement the three tables as `switch` statements. 2. Range, MDCV (`mdcv_primaries` is R,G,B — no reordering here; the SEI/box G,B,R → R,G,B swap is done by the parsers, Chapter 7), CLL. 3. Unknown-code notices (`H273NoticeLog`, once per description hash) returned by the pure functions per §10.3.3's `RND-0020` rule. 4. Tests for every row, the silent 0/2 fallbacks and the ICtCp rule.
**Acceptance tests:** 1. Given each code in the tables, When mapped, Then the enum equals the table. 2. Given primaries 2 and 1920×1080, When mapped, Then `PL_COLOR_PRIM_BT_709`.
**Size:** S.
**Notes / pitfalls:** `mdcv_max_luminance` is in 0.0001 cd/m²; `max_cll` is already in cd/m².

### WI-1.403 — Target frames, tone/gamut mapping, dithering options
**Goal:** `render()` maps the source to any of the four encodings with the `ViewState` options.
**Depends on:** WI-1.401, WI-1.402.
**Produces:** `render/src/pipeline/render_params.cpp`, `render/tests/test_render_params.cpp`.
**Interface:** §10.3.2, §10.3.4, §10.3.5; `ViewState`.
**Steps:** 1. Build `pl_render_params` from `ViewState` (table of §10.3.4; R-TM-1). 2. Target frame per encoding (§10.3.2). 3. Dither rules. 4. Zoom/pan → `target.crop`; filters per §10.3.1. 5. Determinism test: render twice, compare.
**Acceptance tests:** 1. Given `pq_patches_1000.mp4` and `ToneMap::Clip` with `clip_nits = 500`, When rendered to `Rgba8Srgb`, Then the 1000-nit and 4000-nit patches have identical RGB. 2. Given any fixture, When rendered twice, Then byte-identical.
**Size:** M.
**Notes / pitfalls:** peak detection is always NULL (R-TM-1, #1985); `pl_render_params.dither_params` must be NULL for float targets or libplacebo asserts.

### WI-1.404 — Offscreen interop export (Metal texture, shared Vulkan device, GL texture)
**Goal:** The host can wrap the output texture without copies on each platform.
**Depends on:** WI-1.403.
**Produces:** `render/src/platform/offscreen.cpp`, `render/tests/test_interop_*.cpp` (platform-gated).
**Interface:** §10.2.2 interop table; `ExternalTexture`.
**Steps:** 1. Metal texture export on macOS via a self-created `VkImage` with `VkExportMetalObjectCreateInfoEXT`, `pl_vulkan_wrap` and `vkExportMetalObjectsEXT` (#477), return `id<MTLTexture>`. 2. `pl_vulkan_import` from `VulkanDeviceInfo` on Linux with `pl_vulkan_required_features` and no extensions — the host device MUST be Vulkan ≥ 1.2 with `timelineSemaphore` and `hostQueryReset` enabled (WI-1.405 enables them on Qt's device); `init()` rejects `queue_index != 0` with `RND-0002` because libplacebo rotates the family's queues (Qt's RHI uses queue 0); between renders the image is held for the host in `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL` (`pl_vulkan_hold_ex`), `ExternalTexture.layout` reports it (0 = UNDEFINED before the first render) and the host returns the image in the same layout (#477); return `VkImage` + layout. 3. `pl_opengl_create` on a shared EGL context on Android; return `GLuint`. 4. Flush/sync rules.
**Acceptance tests:** 1. Given macOS, When a test creates a Metal device, wraps the exported texture and reads it back, Then pixels equal the libplacebo download. 2. Given Linux with a test `VkDevice`, When imported, Then `init()` succeeds and `output_texture().handle` is a valid `VkImage` readable by the test.
**Size:** L.
**Notes / pitfalls:** MoltenVK needs `VK_EXT_metal_objects` enabled at instance/device creation (libplacebo enables it with its optional extensions when MoltenVK offers it); `pl_gpu->export_caps.tex` never contains `PL_HANDLE_MTL_TEX` at the pin, so check for `vkExportMetalObjectsEXT` instead (#477). On Android the surface loads GL through EGL from the context that is current at `init()` (the shell makes the shared context current first, WI-A.403).

### WI-1.405 — Qt `PictureHost` item using the offscreen texture (EMBEDDED mode)
**Goal:** The Picture panel shows the surface's texture via `QQuickRhiItem`.
**Depends on:** WI-1.404, WI-1.450 (GUI shell).
**Produces:** `app/src/picture_host.{h,cpp}` (`QQuickRhiItem` + `QQuickRhiItemRenderer`), `app/qml/panels/PicturePanel.qml` wiring.
**Interface:** `QRhiTexture::createFrom`, `ExternalTexture`.
**Steps:** 1. Force Qt RHI backend per platform (Metal/Vulkan/GLES) in `main.cpp`. 2. Renderer thread creates the `VideoSurface` with `OffscreenTexture` + interop. 3. On `synchronize()` copy `ViewState` from QML properties; on `render()` call `surface->render()` then draw the wrapped texture full-item. 4. Resize handling.
**Acceptance tests:** 1. Given frame 0 of `syn_pat_sdr709_ramp` built from `tests/corpora/patterns/sdr709_ramp.expected.json` (`code(x) = round(876 × x / 1919 + 64)`, Cb = Cr = 512, 10-bit 4:2:0 limited BT.709 — the pattern is encoded losslessly, so this equals the decoded frame; the decoder path of WI-2.171 and `export_png(SdrPng8)` do not exist yet, #510) fed through `PictureHost::set_picture()`, When shown, Then a screenshot of the item matches the RGBA image that `SdrPng8` encodes — `ovt::render::detail::download_output()` of a separate `Interop::None` surface rendering the same picture 1:1 — with ≤ 0.1 % pixels differing; the "app opens `sdr709_ramp.mp4`" form applies once WI-2.171 and WI-1.456 wire decoding into the panel. 2. Given a window resize, When the item size changes, Then `resize()` is called once per size and no flicker frame of background only is captured.
**Size:** M.
**Notes / pitfalls:** `QQuickRhiItem` renders into its own texture; wrapping an external texture means drawing a textured quad in its renderer — use `QRhiGraphicsPipeline` with a passthrough shader (`.qsb`), or copy via `QRhiResourceUpdateBatch::copyTexture`.

### WI-1.406 — macOS EDR native target (MoltenVK swapchain on CAMetalLayer)
**Goal:** NATIVE mode on macOS with `ScRgbLinear16F` and "system PQ" options.
**Depends on:** WI-1.403.
**Produces:** `render/src/platform/macos_metal.mm`, `render/tests/manual_edr_pattern.cpp` (manual); the app-side glue `app/src/platform/mac_native_host.mm` (child `QWindow(MetalSurface)` → `CAMetalLayer*`) is delivered by WI-1.463 (chapter 11) against the `DisplayTarget` contract of this WI.
**Interface:** §10.4.1.
**Steps:** 1. Child `QWindow(MetalSurface)` in the app; obtain `CAMetalLayer`. 2. Layer properties per §10.4.1; `vkCreateMetalSurfaceEXT`; `pl_vulkan_create_swapchain` with the HDR format pair; fallback to `B8G8R8A8 + SRGB_NONLINEAR`. 3. `retarget()` between EMBEDDED and NATIVE. 4. Headroom polling and `retarget` on change. 5. Manual tool renders `pq_patches_1000`.
**Acceptance tests:** 1. Given an XDR display with HDR enabled, When NATIVE mode is entered, Then `active_encoding() == ScRgbLinear16F` and the 1000-nit patch is measured ≥ 4× the 203-nit patch luminance (colorimeter) or visibly brighter than UI white. 2. Given an SDR external display (a target whose `DisplayTarget.hdr_capable == false`, the field `display_probe()` fills, §10.2.2), When NATIVE requested, Then `init()` falls back to `Srgb8` without raising `RND-0040` (the `DisplayCaps.hdr_capable == false` half is WI-1.407 AT1, #470).
**Size:** L.
**Notes / pitfalls:** Set `layer.colorspace` *before* the first present; changing `wantsExtendedDynamicRangeContent` after presenting causes a visible flash. `winId()` forces native window creation — call it after the parent is exposed.

### WI-1.407 — Display capability probe (macOS first, with Linux/Android stubs)
**Goal:** `display_probe()` fills `DisplayCaps` on macOS; other platforms return "not implemented" reasons.
**Depends on:** WI-1.406.
**Produces:** `render/src/platform/display_caps_{macos.mm,linux.cpp,android.cpp}`, `render/tests/test_display_caps.cpp`.
**Interface:** §10.4.5.
**Steps:** 1. NSScreen queries; 2. probe surface format check; 3. `platform_detail` string; 4. re-probe triggers; 5. tests with a fake screen provider.
**Acceptance tests:** 1. Given an SDR-only Mac, When probed, Then `hdr_capable == false`, `reason == "display has no EDR headroom"`. 2. Given an XDR Mac, When probed, Then `potential_headroom ≥ 1.5`.
**Size:** S.
**Notes / pitfalls:** `maximumExtendedDynamicRangeColorComponentValue` is 1.0 until EDR content is on screen — use the *potential* value for `hdr_capable` and the current value for `headroom`; read both on the main thread.

### WI-1.408 — Plane modes Y/U/V/gray and raw code values
**Goal:** `plane_mode` 1–4 and `raw_code_values` behave per §10.6.1.
**Depends on:** WI-1.403.
**Produces:** `render/src/pipeline/plane_views.cpp`, goldens `tests/golden/render/plane_y_10bit.png`, `plane_u_nearest.png`, `plane_gray_pq.png` (§10.9.2 item 6).
**Interface:** `ViewState.plane_mode`, `raw_code_values`.
**Steps:** 1. Secondary `pl_frame` builders for Y and chroma. 2. Chroma value remap custom shader. 3. Gray mode via neutral chroma texture. 4. Goldens.
**Acceptance tests:** 1. Given a 10-bit frame with luma code 512 and `raw_code_values`, When plane mode Y rendered to `Rgba8Srgb`, Then output grey = 128. 2. Given plane mode U at zoom 8 on 4:2:0, When rendered, Then each chroma sample covers 16×16 device px with sharp edges (golden).
**Size:** M.
**Notes / pitfalls:** `component_mapping` cannot duplicate a channel — declare the plane with three components mapped to R, G, B and replicate Y in the `PL_HOOK_RGB_INPUT` hook, which scales the bit depth itself (§10.6.1, #465); `raw_code_values` turns dithering off; U/V are always full range; keep the plane-view `pl_frame`s cached per slot so switching modes does not re-upload.

### WI-1.409 — Zoom, pan, nearest-neighbour magnification and sample-value text
**Goal:** Viewport mapping, zoom thresholds and value labels per §10.2.3 and §10.6.2.
**Depends on:** WI-1.408.
**Produces:** `render/src/pipeline/view_transform.cpp`, `render/tests/test_view_transform.cpp`.
**Interface:** §10.2.3 formulas; R-ZOOM-1..4.
**Steps:** 1. Transform + inverse; clamping helper for the host. 2. Filter selection by zoom. 3. Sample grid at zoom ≥ 8. 4. Expose the sample value under the cursor to the host (status bar / Selection Info).
**Acceptance tests:** 1. Given zoom 4, pan (100, 50), viewport 800×600, When mapping device (400, 300), Then image (100, 50); device (404, 300) → (101, 50). 2. Given zoom 8 on an 8-bit frame, When rendered, Then the 1-px sample grid is drawn and golden-matches `grid_zoom8.png`; given the cursor over sample (10, 20), When queried, Then the returned value equals the plane sample.
**Size:** S.
**Notes / pitfalls:** snap `target.crop` to whole device pixels at zoom ≥ 1 or nearest-neighbour sampling produces uneven sample widths; the inverse transform must use the same rounding as the forward one. Sample-value text at zoom ≥ 24 and its `labels_zoom32.png` golden belong to WI-2.433 (M2.1); in phase 1 the value under the cursor is shown in the status bar / Selection Info.

### WI-1.410 — Compare modes (SideBySide, Split, Overlay, Flicker, Difference)
**Goal:** `set_compare()` and all `CompareMode` kinds per §10.6.4.
**Depends on:** WI-1.403.
**Produces:** `render/src/pipeline/compare.cpp`, shaders `render/src/shaders/diff.glsl`, goldens `diff_gain8.png`, `split_v.png`.
**Interface:** §10.2.4.
**Steps:** 1. Slot B upload, resample policy, `RND-0010/0011`. 2. Side-by-side and split via two `pl_render_image` calls with scissor (`pl_frame.crop`/target crop). 3. Overlay blend pass. 4. Difference shader (code domain, gain, signed, false colour) + region PSNR reduction. 5. Flicker state.
**Acceptance tests:** 1. Given A and B identical, When Difference gain 32, Then all output pixels are 0 and `region_psnr[0] == +inf` (reported as 99.0; finite values are not clamped, #478). 2. Given B = A + 4 code values (10-bit) on luma, When gain 8, Then the output code value is `round(8 × 4/1023 × 255) = 8` (± 1; §10.6.4 writes `g` directly as the code value, no sRGB encoding).
**Size:** L.
**Notes / pitfalls:** compute the difference on the raw code-value textures before libplacebo's colour pipeline (a custom `pl_hook` or a separate `pl_pass`), never on the tone-mapped output; `region_psnr` must use the same visible-region rectangle as the viewport after clamping.

### WI-1.411 — HDR static metadata signalling and `pl_swapchain_colorspace_hint`
**Goal:** Native targets carry MDCV/CLL of the content.
**Depends on:** WI-1.406.
**Produces:** changes in `video_surface_impl.cpp`; `render/tests/test_hint.cpp` (verifies the hint struct built).
**Interface:** §10.3.6.
**Steps:** 1. Build the hint from the mapped colour space. 2. Call on init and on source change. 3. macOS: also update `CAEDRMetadata` in system-PQ mode.
**Acceptance tests:** 1. Given a PQ source with MDCV 1000/0.005, When hinted, Then the struct passed has `max_luma == 1000`, `min_luma == 0.005`.
**Size:** S.
**Notes / pitfalls:** `pl_swapchain_colorspace_hint` is advisory — re-read the swapchain's actual colour space after the next `pl_swapchain_start_frame` and log when it differs; on Android the EGL attributes are set by WI-A.401, not here.

### WI-1.412 — PNG export (`HdrPng16`, `SdrPng8`, `ViewPng8`)
**Goal:** `export_png()` per §10.8.
**Depends on:** WI-1.403, WI-1.410.
**Produces:** `render/src/export/png_export.cpp`, `third_party/lodepng/` (vendored, zlib licence recorded in `THIRD_PARTY_NOTICES.md`), `render/tests/test_export.cpp`.
**Interface:** `ExportKind`.
**Steps:** 1. Offscreen render per kind. 2. 16-bit PNG + `cICP` (and `mDCV`/`cLLi` when the source carries them) through lodepng's native `LodePNGInfo` fields. 3. 8-bit PNGs (`ViewPng8` RGBA when translucent). 4. Test: re-read PNG, verify `cICP` bytes and a patch value (1000-nit patch → PQ 16-bit code round(0.7518 × 65535) ± 32); `SdrPng8` equals the on-screen `Srgb8` render; the BT.2390 export is reproducible (issue #637).
**Acceptance tests:** 1. Given `pq_patches_1000.mp4`, When `HdrPng16`, Then the PNG has `cICP = 09 10 00 01` and the 1000-nit patch value is within ±32/65535 of 0.7518. 2. Given the same, When `SdrPng8` with BT2390, Then `tools/imgdiff.py --mode hdr-parity` against the mpv reference of chapter 14 §14.4.15 passes (p99 ΔE_ITP ≤ 1.0, mean ≤ 0.3; §10.9.2 item 3) — checked by the WI-1.575 parity suite, which exports through `SdrPng8` and produces those references (`tests/oracles/mpv_capture.py` depends on this WI); this WI ships the step 4 tests (issue #637).
**Size:** M.
**Notes / pitfalls:** lodepng 20261102 writes `cICP`, `mDCV` and `cLLi` from its native `LodePNGInfo` fields, before `IDAT` (no custom-chunk API needed; issue #637); 16-bit samples are big-endian in PNG. lodepng stays vendored under `third_party/lodepng/` (chapter 13 §13.3.1; issue #638).

### WI-1.413 — Test pattern generator and measurement expectations
**Goal:** `tools/gen_hdr_patterns.py` and the `patterns` entries of the single corpora manifest for §10.9.2.
**Depends on:** none (Python 3.11, NumPy; x265/aomenc present in CI image).
**Produces:** `tools/gen_hdr_patterns.py`, `tests/corpora/patterns/*.{mp4,y4m,expected.json}`, the `syn_pat_*` entries (tag `patterns`, SHA-256) in `tests/corpora/manifest.json` (chapter 14 §14.3.3 recipe 73; no separate manifest).
**Interface:** output files consumed by WI-1.403, WI-1.412, WI-4.452.
**Steps:** 1. PQ OETF/EOTF in NumPy. 2. Patch patterns with exact limited/full codes. 3. HLG, SDR, P3 and siting patterns. 4. Expected JSON. 5. Lossless encodes.
**Acceptance tests:** 1. Given the script, When run twice, Then outputs are byte-identical. 2. Given `pq_patches_1000.expected.json`, When read, Then it lists nits per patch = [1, 100, 203, 1000, 4000, 10000], the limited-range codes [195, 509, 573, 723, 855, 940] and FALL = area-weighted mean. 3. Given `tests/corpora/manifest.json`, When `tools/check_fast_subset.py` runs, Then every generated pattern has a `syn_pat_*` entry with tag `patterns` and its SHA-256.
**Size:** S.
**Notes / pitfalls:** `x265 --lossless` keeps the exact codes only with `--input-depth 10 --output-depth 10` and no `--range` conversion; verify the decoded Y4M equals the generated one before committing the `.mp4`.

### WI-1.414 — libplacebo/mpv parity test harness (superseded by WI-1.575; see chapter 16 §16.3)
**Goal:** Automated comparison against mpv `gpu-next` screenshots.
**Overlap:** superseded by WI-1.575 (render parity suite with ΔE_ITP gates and `tests/oracles/mpv_capture.py`); the `render-ref` manifest entries are added by WI-0.552. Not implemented; its acceptance test moves to WI-1.575's PR checklist. See chapter 16 §16.3.
**Depends on:** WI-1.412, WI-1.413.
**Produces:** nothing (all files are produced by WI-1.575: `tests/oracles/mpv_capture.py`, `tests/golden/render/*.png`, `render/tests/test_render_parity.cpp`).
**Interface:** §10.9.2 item 3 = Chapter 14 §14.4.15.
**Steps:** none (superseded).
**Acceptance tests:** 1. Given the §14.4.15 reference frames, When `render_test_render_parity` runs, Then every frame passes `p99 ΔE_ITP ≤ 1.0` (SDR) / `≤ 0.5` (HDR pass-through).
**Size:** S (closed as superseded).
**Notes / pitfalls:** do not resurrect this WI; any change to the parity gate goes into WI-1.575 (chapter 14 §14.4.15 is the normative description).

### WI-1.415 — Render benchmarks (`bench_render_*`) and GPU timers
**Goal:** Performance harness of §10.9.3 (video path only; overlays added in WI-2.438).
**Overlap:** this WI registers the render benchmarks as Google Benchmark binaries in the harness of WI-0.560 (`tools/perf_run.py`, result JSON format, budgets in `tests/perf/budgets.json`); no separate threshold file. See chapter 16 §16.3.
**Depends on:** WI-1.403, WI-0.560.
**Produces:** `tests/perf/render/bench_render_video.cpp` (`bench_render_video_4k`, `bench_render_first_frame`), budget rows in `tests/perf/budgets.json`.
**Interface:** Google Benchmark flags of chapter 14 §14.9.1 plus `--fixture <fb> --frames N --viewport WxH`.
**Steps:** 1. Synthetic 4K picture generator (sized from `--fixture`'s `FrameInfo.coded_size`, issue #627). 2. Scripted zoom/pan path. 3. CPU wall-clock p50/p95/p99 per step in the result JSON; `pl_timer` per-pass GPU times deferred to issue #628 (`gpu_time: null` on every device while the Vulkan timestamp queries stay hidden, #304). 4. Budget rows.
**Acceptance tests:** 1. Given the `m1-air-8gb` runner and the chapter 14 §14.9.3 input, When `bench_render_video_4k` runs, Then p95 meets its §14.9.3 budget. 2. Given the same runner, When `bench_render_first_frame` runs, Then `set_frame` → presented meets its §14.9.3 budget (warm and cold cache rows).
**Size:** S.
**Notes / pitfalls:** GPU timers (`pl_timer`) are unavailable on lavapipe and, until issue #628, hidden on every device (#304) — record CPU times only and mark the row `gpu_time: null`; never gate on a software device. `bench_render_first_frame`: libovt-render has no on-disk shader cache, so `cold_ms` is the first `VideoSurface` creation in the process and `warm_ms` the median of later creations in the same process (PR #625). **Status:** landed as a partial in PR #625 with `gpu_time: null`; the per-pass GPU counters are the WI's only open item and are tracked in issue #628, not in a second WI.

### Phase 2 — Overlays, picking, labels

### WI-2.430 — `OverlayBuilder` CPU side: cell attribute, heatmap and partition data
**Goal:** Build per-cell textures' CPU arrays from `FrameAnalysis` per §10.5.1/§10.5.5.
**Depends on:** WI-1.401, WI-0.083 (FlatBuffers schema, generated headers).
**Produces:** `render/src/overlay/builder.cpp`, `render/src/overlay/heatmap_source.cpp`, `render/tests/test_overlay_builder.cpp`, fixture generator `render/tests/fixtures/make_synthetic.cpp`.
**Interface:** §10.2.5.
**Steps:** 1. Verify the FlatBuffer in the `(buf, size)` overload of `build()` (`VerifyFrameAnalysisBuffer`); the root-pointer overload trusts the caller. 2. RGBA8UI cell attributes. 3. Heatmap normalisation per source incl. auto range and log2 bits. 4. Partition boundaries from `Slice`/`Tile` rects. 5. Multi-threaded: 4 chunks on short-lived `std::thread` workers, the calling thread taking chunk 0, results identical for any thread count (`ovt::jobs::Pool` is a hidden symbol of `libovt_core` and is not exported — decided 2026-11-13, issue #318 closed).
**Acceptance tests:** 1. Given the synthetic fixture, When built with `HeatmapSource::QP`, Then texel (cx, cy) equals `(qp − 0)/51 × 65535` for a known cell. 2. Given a cell with `pred == Skip`, When the attribute texture is built, Then attribute A bit0 is set.
**Size:** M.
**Notes / pitfalls:** verify the FlatBuffer once per `(buf, size)` `build()` and never trust `cells_w × cells_h` against the vector length; sentinel values (−1 / 0xFF) must survive the texel packing.

### WI-2.431 — Overlay layer, LUTs and the heatmap/fill/hatch passes
**Goal:** Draw passes 2–4 of §10.5.6 into the overlay layer and composite via `pl_overlay`.
**Depends on:** WI-2.430, WI-1.403.
**Produces:** `render/src/overlay/overlay_layer.cpp`, `render/src/overlay/pass_fill.cpp`, `render/src/shaders/{fill,heatmap,hatch}.glsl`, `tools/gen_luts.py`, `render/luts/*.h`, golden `heatmap_qp_viridis.png`.
**Interface:** §10.5.1, §10.5.2, §10.5.5.
**Steps:** 1. LUT generator + 5 textures. 2. Overlay RGBA8 layer + `pl_overlay` wiring. 3. Fill pass (one full-viewport quad, `texelFetch` on cell attributes). 4. Hatch procedural. 5. Heatmap pass. 6. Goldens, including an HDR target check that overlay white equals 203 nits: on the `ScRgbLinear16F` and `Pq10` offscreen targets here, and in `M` once WI-4.452 creates it (#466).
**Acceptance tests:** 1. Given the synthetic fixture with QP heatmap, When rendered, Then golden match. 2. Given a PQ target, When the overlay layer contains white, Then the `ScRgbLinear16F` offscreen target reads 1.0 ± 0.005 at that pixel (linear BT.709 with libplacebo's `PL_COLOR_SDR_WHITE` normalisation, the same as `M`'s) and the `Pq10` target's code values decode through the ST 2084 EOTF to 203 cd/m² ± 1 %; the literal `M` readout of this pixel is WI-4.452 AT3, because `M` (§10.7.1) does not exist before that work item (#466, owner OK 2026-11-14).
**Size:** M.
**Notes / pitfalls:** the overlay passes write straight-alpha fragments and blend "over" (`src_rgb = SRC_ALPHA, dst_rgb = ONE_MINUS_SRC_ALPHA, src_alpha = ONE, dst_alpha = ONE_MINUS_SRC_ALPHA`) into a layer cleared to transparent, so the layer holds **premultiplied** colour as §10.5 declares (`pl_blend_params` has no blend equation; this is the only portable "over" for stacking several passes); set `overlay.repr.alpha = PL_ALPHA_PREMULTIPLIED` and `overlay.color` to sRGB BT.709 so white lands at reference white, and libplacebo composites in the target's colour space (#467). The `highlight_class` dimming of chapter 11 §11.3.3 is WI-2.431b (#1034).

### WI-2.431b — Fill passes: `highlight_class` dimming (follow-up to WI-2.431, §16.2.6)
**Goal:** The chapter 11 §11.3.3 legend hover on the Picture: when `OverlayConfig::highlight_class` names a §10.5.2 colour row, the fill passes (`PredFill`, `RefIdxFill`) draw blocks of every other class at 20 % of their alpha, so the hovered class stands out (#1034).
**Depends on:** WI-2.431, WI-2.436, WI-2.481.
**Produces:** a `highlight_class` uniform in `render/src/overlay/pass_fill.cpp` and `render/src/shaders/fill.glsl` (and the ref-index fill of WI-2.436), golden `predfill_highlight_intra.png`, a test in `render/tests/`; the Legend hover in `app/qml/panels/LegendPanel.qml` writes `OverlayConfig::highlight_class` instead of the app-side `OverlayModes.highlightClass`.
**Interface:** §10.2.5 `OverlayConfig::highlight_class`; §10.5.2 colour rows; chapter 11 §11.3.3.
**Steps:** 1. Draw-time uniform plumbing (no cache rebuild, WI-2.437). 2. Fill shaders scale alpha by 0.2 for cells whose class row differs from `highlight_class`. 3. Golden. 4. Legend hover writes the field.
**Acceptance tests:** 1. Given a `PredFill` overlay and `highlight_class` = the intra row, When rendered, Then intra blocks keep their alpha and every other fill has alpha × 0.2 (golden `predfill_highlight_intra.png`). 2. Given `highlight_class = 0xFF`, When rendered, Then the output equals the WI-2.431 golden. 3. Given the Legend panel, When an entry is hovered and then left, Then `highlight_class` is that entry's row and then `0xFF`, without an overlay cache rebuild.
**Size:** S.
**Notes / pitfalls:** a follow-up, not a narrowing: the §11.3.3 dimming was never in WI-2.481's Produces or acceptance tests, so it gets its own render-side item (ruling on #1034, 2026-12-12); changing `highlight_class` must not invalidate the WI-2.437 cache.

### WI-2.432 — Grid line pass with viewport/level culling
**Goal:** Partition grids per §10.5.3 with R-GRID-1.
**Depends on:** WI-2.431.
**Produces:** `render/src/overlay/pass_lines.cpp`, `render/src/shaders/lines.glsl`, golden `synthetic_4k_grid.png`.
**Interface:** `OverlayLayer::Grid*`, `GridPartition`.
**Steps:** 1. Block-tree traversal with rect pruning. 2. Left/top-edge emission rule. 3. Vertex pulling of endpoints → quads; pixel snapping. 4. Dashed partition lines. 5. Rebuild triggers (zoom threshold, pan margin). 6. Vertex-count assertions.
**Acceptance tests:** 1. Given the 4K fixture at fit zoom (0.5), When built, Then TU and PU levels emit 0 vertices and CTU emits `2 × (2·N + C + R)` vertices (N = CTUs, C = CTU columns, R = CTU rows; block rects clipped to the coded picture), i.e. 8 348 vertices (4 174 lines) for the 64-px CTU fixture's 60 × 34 = 2 040 CTUs — the "8 vertices per block rect" of §10.5.1 is the upper bound before the left/top rule of §10.5.3 (issue #624). 2. Given zoom 2 and a 1920×1080 viewport, When built, Then total vertices ≤ 480,000.
**Size:** M.
**Notes / pitfalls:** emit each edge once (left/top rule, §10.5.3); dashed lines need the cumulative length in a vertex attribute, not `gl_FragCoord`, or the pattern jumps at zoom changes.

### WI-2.433 — SDF glyph atlas and label pass
**Goal:** Labels and sample-value text per §10.5.5 and R-ZOOM-3.
**Depends on:** WI-2.431.
**Produces:** `tools/gen_sdf_atlas.py` (Pillow + NumPy distance transform), `render/fonts/dejavu_sans_mono_sdf.h`; `render/src/overlay/pass_labels.cpp`, `render/src/shaders/sdf_text.glsl` and the golden `labels_zoom32.png` are part b's (WI-2.433b, below).
**Interface:** `LabelContent`, `label_zoom_threshold`.
**Steps:** 1. Atlas generation (checked in; licence file for DejaVu; 1024 px wide, height as needed, issue #648). 2. Glyph instance texture builder with string formatting per §10.5.5. 3. SDF fragment shader with outline. 4. Auto-contrast for sample values. 5. Sample-value text at zoom ≥ 24 (moved here from WI-1.409). 6. Goldens.
**Acceptance tests:** 1. Given `label_zoom_threshold = 24` and zoom 5 (cell = 20 px), When built, Then zero glyphs. 2. Given zoom 8 and `LabelContent::QP`, When rendered, Then one string per leaf block (issue #648) and golden match. 3. Given zoom 32 on an 8-bit frame, When rendered, Then OCR-free golden match of `labels_zoom32.png` (sample-value text).
**Size:** M.
**Notes / pitfalls:** the SDF atlas is generated at build time from DejaVu Sans Mono (Bitstream Vera licence file committed next to it); SDF edge width must be scaled by `dpr` or text looks bold on HiDPI.
**Split (§16.2.6, PR #653 merged 8638a95; part b PR #978):** part a (this block) delivers steps 1–2: `tools/gen_sdf_atlas.py`, the checked-in atlas `render/fonts/dejavu_sans_mono_sdf.h` with its licence file and the `LabelContent` string formatting of §10.5.5; part b (WI-2.433b, below) delivers steps 3–6: `pass_labels.cpp` (overlay pass 11), the SDF shader with outline, auto-contrast, the R-ZOOM-3 sample-value text and the goldens. The three acceptance tests are exercised by part b; the WI is Done only when both parts are.

### WI-2.433b — SDF glyph atlas and label pass: label pass, sample values, goldens (follow-up to WI-2.433, §16.2.6)
**Goal:** The label pass part a left out: overlay pass 11 of §10.5.6 drawing the §10.5.5 label strings and the R-ZOOM-3 sample-value text from the atlas of part a, with the SDF outline shader, auto-contrast and the goldens.
**Depends on:** WI-2.433 (part a).
**Produces:** `render/src/overlay/pass_labels.cpp`, `render/src/shaders/sdf_text.glsl`, goldens `labels_qp_zoom8.png`, `labels_zoom32.png`, `labels_zoom48_yuv.png`.
**Interface:** `LabelContent`, `label_zoom_threshold` (part a); §10.5.5, §10.5.6 pass 11, R-ZOOM-3.
**Steps:** 1. SDF fragment shader with outline (WI-2.433 step 3). 2. Auto-contrast for sample values (step 4). 3. Sample-value text at zoom ≥ 24 (step 5). 4. Goldens (step 6): `labels_qp_zoom8.png` (AT2), `labels_zoom32.png` (AT3) and `labels_zoom48_yuv.png` (R-ZOOM-3 three-line Y/U/V sample values at zoom ≥ 48 in plane mode 0, 10-bit planes).
**Acceptance tests:** the three acceptance tests of WI-2.433 (zero glyphs below the threshold; one QP string per leaf block and golden match at zoom 8; OCR-free golden match of `labels_zoom32.png` at zoom 32), plus 4. Given zoom 48 in plane mode 0 on a 10-bit 4:2:0 frame, When rendered, Then each cell shows three Y/U/V lines per R-ZOOM-3 and golden match of `labels_zoom48_yuv.png`.
**Size:** S.
**Notes / pitfalls:** part b of a split, not a narrowing: WI-2.433 is Done only when both parts are (coordinator and Reviewer C ruling on PR #978, 2026-12-04); SDF edge width scaled by `dpr` as in part a.

### WI-2.434 — MV arrow pass (vertex pulling) and intra direction strokes
**Goal:** Passes 8–9 of §10.5.6 per §10.5.4 at FR-BLK-018 scale (518 400 arrows at 4K).
**Depends on:** WI-2.431.
**Produces:** `render/src/overlay/pass_arrows.cpp`, `render/src/shaders/arrows.glsl`, fixture `synthetic_4k_mv.fb`, golden `synthetic_4k_mv.png`.
**Interface:** `OverlayLayer::MvL0/MvL1/MvBi/IntraDirs`, `mv_scale`, `mv_min_px`.
**Steps:** 1. Instance texture pair builder (threads). 2. Static `uint8` corner buffer (grown on demand). 3. Vertex shader (shaft+head, dots, culling collapse). 4. Colour rules incl. flags. 5. Intra strokes as the head-collapsed shaft variant (§10.5.1 Intra directions row, issue #644). 6. R-MV-1 and R-8K-1 culled builder.
**Acceptance tests:** 1. Given 518,400 MVs, When rendered at zoom 1 on a 3840×2160 viewport on the M1 runner (test tagged `[.gpu]`, run only on the GPU runners of chapter 14 §14.9.2 and chapter 16 §16.5.3), Then its central 1920×1080 golden-matches `synthetic_4k_mv.png` (the golden is the §10.9.2 item 4 viewport, 1920×1080 at dpr 1.0, centred on the 4K fixture at zoom 1, so the same view moved by whole pixels; the `[fast][vulkan]` test renders that viewport directly on lavapipe and MoltenVK; a full 4K PNG would be ≈ 25 MB in the tree) and the render is deterministic, and the arrow-pass time is reported as a benchmark counter `bench_overlay_4k_mv_arrows arrow_pass_ms=…` — until #304 lets `pl_timer` return values, the median over 21 runs of `render()` + readback wall time with arrows minus without; WI-2.438 owns the real benchmark (the frame budget is `bench_overlay_4k_mv_arrows`, chapter 14 §14.9.3; issue #645). 2. Given an MV of (16, 0) (1 luma sample) at zoom 1, When rendered, Then it is drawn as a dot (`mv_min_px = 2`).
**Size:** L.
**Notes / pitfalls:** vertex pulling needs `textureSize`-independent indexing (`gl_VertexID / 9` → instance, `% 9` → corner); degenerate triangles for culled instances must have all three vertices identical or some tilers still rasterise a sliver.

### WI-2.435 — Id buffer and `pick()`
**Goal:** GPU id buffer, async readback and `Pick` per §10.5.7 and §10.6.3.
**Depends on:** WI-2.434.
**Produces:** `render/src/overlay/idbuffer.cpp`, `render/src/color/cpu_convert.cpp`, `render/tests/test_pick.cpp`.
**Interface:** `Pick`.
**Steps:** 1. R32_UINT layer written by fill and arrow passes. 2. Double-buffered download + poll. 3. CPU cell lookup. 4. 64×64 sample window download for code values. 5. CPU colour math (PQ/HLG EOTF, XYZ, xy) shared with tests. 6. GLES 1×1 fallback.
**Acceptance tests:** 1. Given the synthetic fixture, When `pick()` at the device pixel of a known arrow tip, Then `mv_index` matches. 2. Given a PQ frame with code 723 (10-bit limited) grey, When picked, Then `nits_maxrgb` = 1000 ± 1 %.
**Size:** M.
**Notes / pitfalls:** the id buffer must be cleared to `0xFFFFFFFF` every frame; readback buffers are reused only after `pl_buf_poll` reports completion.

### WI-2.436 — Deblocking-edge, ref-index fill and selection/probe passes
**Goal:** Passes 7, 3 (ref fill variant) and 10/12 of §10.5.6.
**Depends on:** WI-2.432.
**Produces:** `render/src/overlay/pass_misc.cpp`, goldens `deblock_edges.png`, `refidx_fill.png`, `selection.png`.
**Interface:** `OverlayLayer::DeblockEdges/RefIdxFill/Selection/Probe/SelectionRect`, `selected_block`, `selected_mv`, `probe_x/y`, `selection_rect`.
**Steps:** 1. Per-cell `RG8UI` edge-class texture from `deblock_bs_v/h` (`detail::deblock_edge_class`, §10.5.2 rows 13/14) with the ≥ 8 px rule (#745). 2. Ref fill via attribute G/B channels. 3. Selection outline (2 px white + 1 px black) for `selected_block` and for `selected_mv` (`MotionVector.rect`), probe crosshair, rect; the row-16 hover outline is drawn from `OverlayConfig.hovered_block`, which the §11.3.2 hover wiring in chapter 11 sets (#746); remove the interim Qt Quick crosshair/rectangle items of WI-1.456 and pass `OverlayConfig.probe_x/y` / `selection_rect` instead (issue #650). 4. Goldens.
**Acceptance tests:** 1. Given a selected block, When rendered, Then its outline pixels are `#FFFFFF` with a `#000000` 1-px halo (golden). 2. Given zoom 1 (cell 4 px), When rendered, Then no deblock edges are drawn.
**Size:** S.
**Notes / pitfalls:** the selection outline is drawn in device pixels (2 px + 1 px halo) regardless of zoom; ref-index fills use the LUT indices 22–29 of §10.5.2, not the heatmap LUT.

### WI-2.437 — Overlay cache and `set_overlays` lifecycle
**Goal:** Per-surface LRU of 8 built `OverlaySet`s (CPU arrays shared by handles; 256 MB desktop, 64 MB Android) keyed by (`decode_index`, 64-bit frame fingerprint, hash of the `OverlayConfig` fields that change built data, hash of the host's `custom_cells` when the heatmap reads them) to make overlay toggling ≤ 1 frame. The fingerprint covers `FrameInfo` `display_index`, `poc`, `pts`, `dts`, `size_bytes`, `type`, `coded_size`, `plugin_id`/`plugin_version`, grid size and the block/MV/partition counts, so another file or a re-analysis never hits a stale entry; the masked config is also compared field by field (#706).
**Depends on:** WI-2.434.
**Produces:** `render/src/overlay/overlay_cache.cpp`, `render/tests/test_overlay_cache.cpp`.
**Interface:** `set_overlays`, `OverlaySet` opaque.
**Steps:** 1. Frame fingerprint and hash of the `OverlayConfig` fields that affect built data (not selection/probe). 2. LRU of built CPU arrays with byte budget (256 MB desktop, 64 MB Android); `set_overlays()` uploads the GPU textures (≤ 1.0 ms, §10.5.8) and keeps them when the new handle shares arrays already on the GPU. 3. Eviction tests.
**Acceptance tests:** 1. Given 10 frames built in sequence, When frame 1 is requested again, Then it is rebuilt (evicted) and frame 10 is a hit.
**Size:** S.
**Notes / pitfalls:** draw-time uniforms are *not* part of the cache key: the selection/probe/selection-rect bits, `selected_block`, `selected_mv`, `selection_rect`, `probe_x/y`, `heatmap_alpha`, `lut`, `label_zoom_threshold`, `mv_min_px`, `line_px` (#706), `highlight_class` (#1034); `mv_scale` is, because the instance arrays bake it in, and so is `cvd_palette`, because the palette and halo textures are built from it (#1034).

### WI-2.438 — Overlay performance benchmarks (`bench_overlay_*`) and budget enforcement
**Goal:** Extend WI-1.415 with overlay fixtures and the §10.5.8 step table.
**Overlap:** the benchmarks are named `bench_overlay_4k_mv_arrows`, `bench_overlay_build` and `bench_overlay_build_grid` (§14.9.3) and gated by `tests/perf/budgets.json` of WI-0.560. See chapter 16 §16.3.
**Depends on:** WI-2.434, WI-2.433, WI-2.432, WI-1.415.
**Produces:** `tests/perf/render/bench_overlay.cpp` (`bench_overlay_4k_mv_arrows`, `bench_overlay_build`, `bench_overlay_build_grid`), budget rows in `tests/perf/budgets.json`, fixture `synthetic_8k_mv.fb`.
**Interface:** FR-BLK-018 / NFR-003 budgets as rows of `tests/perf/budgets.json` (values and inputs only in chapter 14 §14.9.3, D19: `bench_overlay_4k_mv_arrows`, `bench_overlay_build`, `bench_overlay_build_grid`).
**Steps:** 1. Load `.fb` fixtures. 2. Per-pass timers. 3. 8K culling path check. 4. Budget rows in `tests/perf/budgets.json` (no separate threshold file).
**Acceptance tests:** 1. Given the chapter 14 §14.9.3 input (`fa_4k_dense.bin`), When `bench_overlay_4k_mv_arrows` runs on the `m1-air-8gb` runner, Then p95 meets its §14.9.3 budget. 2. Given `synthetic_8k_mv.fb` at a 4K viewport, When the culled builder runs, Then instance texture bytes ≤ 48 MB (R-8K-1).
**Size:** S.
**Notes / pitfalls:** warm the shader cache before timing (`pl_cache` load) or the first frames dominate p95; report per-pass GPU times as separate benchmark counters. Ruling #1143 (2026-12-20): `bench_overlay_build` times the cell, heatmap and MV instance arrays only (≤ 12 ms, raised from 8 ms by the owner on 2026-12-21); `build_grid_tree` and `build_selection_rects` are timed by `bench_overlay_build_grid`, whose `tests/perf/budgets.json` value is the idle `m1-air-8gb` (M4 substitute) figure plus 25 %, written when that run is recorded in `docs/acceptance/wi/WI-2.438.md`; if the idle figure exceeds 16 ms, open a follow-up work item for a lazy or viewport-limited grid tree and selection rects (WI-2.437 cache semantics) instead of raising the budget.

### WI-2.439 — Colour-blind-safe overlay palette and legend data export
**Goal:** `kOverlayColorsCvd[]` and a C function the GUI uses to build legends.
**Depends on:** WI-2.431.
**Produces:** `render/include/ovt/render/overlay_colors.h` (`kOverlayColors`, `kOverlayColorsCvd`, `ovt_render_legend(OverlayConfig, out entries[])`), test.
**Interface:** §10.5.2.
**Steps:** 1. Tables (colours and halos). 2. Legend entries (name, RGBA, `LegendShape`: Fill/Line/Arrow/Hatch, Gradient for the heatmap bar, Text for labels) per colour of each enabled layer. 3. Contrast test (`render/tests/test_overlay_contrast.cpp`, criterion below). 4. CVD simulation check (deuteranopia/protanopia via the Machado 2009 matrices) that the CVD palette's L0/L1/bi/intra colours stay pairwise distinguishable (ΔE2000 ≥ 15 after simulation).
**Acceptance tests:** 1. Given `layers = MvL0|MvL1|GridCU`, When legend requested, Then 3 entries in draw order with the table colours. 2. **Contrast:** Given the `render-ref` frames of §10.9.2 (WI-1.575) rendered to `SdrPng8` without overlays — until they exist, the interim backgrounds are full-range black/white (0/255) and video-range black/white (16/235), the extremes any `SdrPng8` frame can reach (issue #634) — When for each frame the 10 % darkest and 10 % lightest luma pixels are averaged (compositing straight-alpha over in linear light, as libplacebo blends `pl_overlay`), Then every line/arrow/label colour of `kOverlayColors[]` and `kOverlayColorsCvd[]` (indices 1, 2, 3, 8–21) composited at its table alpha has WCAG 2.x contrast ≥ 3:1 against **at least one** of the two averages, and every colour that fails against either average has a non-zero 1-px `#000000`/`#FFFFFF` halo in `kOverlayHalo[]` / `kOverlayHaloCvd[]` (indices 15 and 19 already do; derived from the stricter 16/235 pair; issue #633). When WI-1.575 lands, the test adds the real frame averages and re-checks the "at least one" side (row 11 reaches only 4.0:1 on dark backgrounds). 3. Given the CVD simulation of step 4, When applied to `kOverlayColorsCvd[]`, Then all pairwise ΔE2000 ≥ 15.
**Size:** S.
**Notes / pitfalls:** no single colour can hold 3:1 against both black and white video content — the halo rule is what guarantees legibility; the CVD palette is colour-blind-*safe* only for the four coded roles (L0, L1, bi, intra); heatmaps rely on `viridis`/`cividis`, and the frame-type palette on the shape coding of FR-GUI-020 (chapter 11 §11.4.5). `OverlayConfig` (§10.2.5) carries no palette switch in this WI: the fill passes use the standard palette, and a `bool cvd_palette` member is added by the overlay-pass WIs or the GUI WI that wires the `K` toggle (chapter 11 §11.4.5), so `ovt_render_legend` takes `cvd` explicitly (issue #633).

### Phase 4 — Linux Wayland HDR, HDR scopes, HDR10+/DV, exports

### WI-4.450 — Linux Vulkan native target over a child `QWindow(VulkanSurface)`
**Goal:** NATIVE mode on Wayland with `Pq10`/`ScRgbLinear16F` per §10.4.2.
**Depends on:** WI-1.406 (shared swapchain code), WI-1.450, WI-1.463 (NATIVE-mode host).
**Produces:** `render/src/platform/linux_vulkan_surface.cpp`, `app/src/platform/linux_child_window.cpp`.
**Interface:** `DisplayTarget::Kind::VulkanSurface`.
**Steps:** 1. App creates `QVulkanInstance` with the required extensions and the child window. 2. Surface enumerates formats, selects, falls back (`RND-0040`). 3. `retarget()`; resize via `pl_swapchain_resize`. 4. Manual test on Plasma ≥ 6.4 / GNOME ≥ 48 with Mesa ≥ 25.1.
**Acceptance tests:** 1. Given Plasma 6.4 + Mesa 25.1 (radv) with HDR enabled, When NATIVE requested, Then `active_encoding() == Pq10`. 2. Given an X11 session, When NATIVE is requested, Then `Srgb8` is used with `reason == "X11 session"`.
**Size:** L.
**Notes / pitfalls:** do not create a `wp_color_management_surface_v1` for the Vulkan window (Mesa owns it); NVIDIA proprietary lacks the WSI path — detect via `VkPhysicalDeviceProperties.driverID`.

### WI-4.451 — Wayland display-capability probe (`wp_color_manager_v1`)
**Goal:** `DisplayCaps` on Linux per §10.4.2/§10.4.5.
**Depends on:** WI-4.450, WI-1.407.
**Produces:** `render/src/platform/linux_wayland.cpp`, generated protocol code via `wayland-scanner` in CMake (`color-management-v1.xml` from wayland-protocols ≥ 1.41).
**Interface:** `display_probe`.
**Steps:** 1. Own registry on Qt's `wl_display`. 2. Bind manager + outputs; match by name. 3. Image description info events → fields. 4. Change events → re-probe callback.
**Acceptance tests:** 1. Given KWin with an HDR monitor, When probed, Then `max_nits > 203`, `source == "wp_color_manager_v1"`. 2. Given a compositor without the global, When probed, Then `reason == "compositor lacks wp_color_manager_v1"`.
**Size:** M.
**Notes / pitfalls:** bind the registry on a separate `wl_event_queue` so Qt's dispatch loop is not disturbed; `wl_output.name` events require version ≥ 4.

### WI-4.452 — Measurement texture, reductions and MaxCLL/FALL/histogram
**Goal:** §10.7.1–10.7.4 and 10.7.9.
**Depends on:** WI-1.403, WI-1.413.
**Produces:** `render/src/measure/{linear_pass,reduce,histogram}.cpp`, shaders `measure_prep.frag`, `reduce8.frag`, `accumulate.glsl`, `render/tests/test_measure.cpp`.
**Interface:** `measure()`, `Measurements`.
**Steps:** 1. Linear render into `M`. 2. `Q` pass. 3. Reduction chain. 4. Histogram accumulation with subsampling `s`. 5. Percentile. 6. Double-buffered readback, `valid`/`measured_frame` semantics. 7. Compute capability check: without compute shaders `measure().valid` stays `false` with one stderr line (#473).
**Acceptance tests:** 1. Given `syn_pat_pq_patches_1000` frame 0 (patches up to 10 000 nits), When `measure()` runs, Then `max_cll_nits` = 10 000 ± 1 %, `max_cll_p9999` within the top band, FALL per expected JSON ± 1 %. 2. Given `syn_pat_hlg_patches` 75 % white, When `measure()` runs with a 1000-nit display model, Then the patch luminance is 203 ± 3 % (BT.2408 nominal for HLG at 1000-nit display, 75 % ≈ 203 nits). 3. Given a PQ target whose overlay layer contains white (WI-2.431), When `measure()` runs, Then `M` reads 1.0 (= 203 nits) at that pixel (moved here from WI-2.431 AT2, #466).
**Size:** L.
**Notes / pitfalls:** MaxCLL is exact (`M` at full crop size) — only the histogram-derived quantities are subsampled; HLG linearisation must use `Lw` = MDCV peak, else 1000, as `M.hdr.max_luma`, or the 75 % test reads 1161 nits (#473); `Q.a` out-of-gamut flags are left 0 here and filled by WI-4.453 (#473).

### WI-4.453 — False colour and gamut-clip views
**Goal:** §10.7.5 and §10.7.8.
**Depends on:** WI-4.452.
**Produces:** `render/src/measure/false_color.cpp`, shaders, goldens `false_color_patches.png`, `gamut_clip_p3.png`.
**Interface:** `ViewState.false_color`, `gamut_clip_overlay`, band fractions, gamut counts.
**Steps:** 1. Band shader with log grey ramp. 2. Gamut flags in `Q`; count reduction. 3. Overlay tint pass. 4. Goldens.
**Acceptance tests:** 1. Given the PQ patches, When false colour, Then each patch is uniformly its band colour (golden). 2. Given `syn_pat_p3_saturation`, When `measure()` runs, Then `out_of_gamut_709 ≥ 0.99 × saturated_area_samples`.
**Size:** M.
**Notes / pitfalls:** band boundaries are evaluated on `maxrgb`, not on Y; the grey ramp of band 1 is log-interpolated.

### WI-4.454 — Waveform, vectorscope, CIE xy scope textures
**Goal:** §10.7.6–10.7.7 textures exposed via `ScopeTexture`.
**Depends on:** WI-4.452, WI-1.404.
**Produces:** `render/src/measure/scopes.cpp`, `render/src/measure/gamut_tables.cpp`, `render/src/measure/cie1931_locus.h`, tests `test_scopes.cpp`.
**Interface:** `Measurements.waveform/vectorscope/cie_xy`.
**Steps:** 1. Accumulation passes with the three coordinate mappings. 2. Axis modes. 3. Gamut point tables. 4. Export through `ExportKind::Scope*`. 5. Tests: a 203-nit flat frame → waveform energy only in the row for 203 nits (±1 row); a pure BT.2020 red frame → vectorscope energy at the red primary point (±2 px).
**Acceptance tests:** 1. Given a 203-nit flat frame, When the waveform is accumulated, Then all energy lies in the row for 203 nits (± 1 row). 2. Given a pure BT.2020 red frame, When the vectorscope is accumulated, Then the energy lies at the red primary point (± 2 px). 3. Given any fixture, When accumulated twice, Then the scope textures are byte-identical.
**Size:** M.
**Notes / pitfalls:** the scopes are compute-accumulated and resolved into `Rgba16F` log-count textures (§10.7.3, §10.7.6; no float blending, `RND-0070` never raised). Two texture sets, one per readback slot of §10.7.9, so `measure()` returns the scopes of `measured_frame`; `export_png(Scope*)` measures picture A synchronously instead of reusing the last `measure()`; the export PNG is written with stored deflate blocks until WI-1.412 vendors lodepng (#512).

### WI-4.455 — HDR10+ (ST 2094-40) parsing and dynamic tone mapping
**Goal:** §10.3.6 dynamic metadata path.
**Depends on:** WI-1.403, WI-1.114 (H.265 SEI incl. the ST 2094-40 payload), WI-1.116 (AV1 metadata OBU), WI-1.223 (`HdrMetadata` view).
**Produces:** `render/src/color/hdr10plus_map.cpp`, `render/tests/test_hdr10plus_map.cpp`, `render/tests/fuzz_hdr10plus.cpp`.
**Interface:** `Picture.hdr10plus_payload`.
**Steps:** 1. `BitReader` parser of the application-4 ST 2094-40 syntax (windows, maxscl, average_maxrgb, Bezier). 2. Map to `pl_hdr_metadata`. 3. Compare against FFmpeg's `AVDynamicHDRPlus` dump for 3 samples. 4. Fuzz target.
**Acceptance tests:** 1. Given sample payloads, When parsed, Then fields equal FFmpeg's. 2. Given `fuzz_hdr10plus` with random input, When it runs for 60 s, Then no crash, leak or timeout is reported.
**Size:** M.
**Notes / pitfalls:** ST 2094-40 Bezier anchors are 10-bit fixed point (÷ 1023); `targeted_system_display_maximum_luminance` is in units of 1/32 cd/m².

### WI-4.456 — Dolby Vision RPU reshaping (P5/P8) and UI labelling hook
**Goal:** §10.3.7 policy.
**Depends on:** WI-1.403, WI-2.172 (`ovt_ColorDescription` filled from `AVDOVIMetadata`).
**Produces:** `render/src/color/dovi_map.cpp`, parity reference for a DV P8.1 sample vs mpv.
**Interface:** `Picture.dovi_rpu`, `ovt_ColorDescription.has_dolby_vision/dv_profile`; `last_error()` info string `RND-0031 "DV reshaped"` for the GUI label.
**Steps:** 1. Map via `pl_map_dovi_metadata`. 2. `PL_COLOR_SYSTEM_DOLBYVISION`. 3. Profile 7 EL diagnostic. 4. Parity with mpv for the P8 sample per Chapter 14 §14.4.15 (p99 ΔE_ITP ≤ 1.0).
**Acceptance tests:** 1. Given the DV P8 corpus sample, When rendered to `SdrPng8` with BT2390, Then parity passes. 2. Given a DV profile 7 stream, When rendered, Then `RND-0030` is raised once.
**Size:** M.
**Notes / pitfalls:** the input is the `AVDOVIMetadata` side-data blob, not an RPU NAL (§10.3.7); check `av_dovi_get_header(...)->rpu_type == 2` before mapping.

### WI-4.457 — Scope and HDR exports in the CLI (`ovt render`; `ovt hdr --measure` is WI-3.532)
**Goal:** Headless use of the surface for sequence MaxCLL/MaxFALL and PNG dumps.
**Overlap:** this WI delivers only `ovt render`; the earlier HDR-scan subcommand is folded into `ovt hdr --measure --frames a-b` of WI-3.532 and `hdr_scan.schema.json` is not written. See chapter 16 §16.3.
**Depends on:** WI-4.452, WI-1.412, WI-1.500 (CLI skeleton), WI-3.532, WI-3.532b (`ovt hdr` owns sequence measurement; this WI delivers `ovt render` only).
**Produces:** `cli/src/cmd/render.cpp` (`ovt render`, Chapter 12 §12.2.18) and the headless `render/src/export/headless_surface.cpp` helper that WI-3.532's `cli/src/cmd/hdr.cpp` (`ovt hdr --measure`) also links; the JSON shape is `HdrReport` (Chapter 6 §6.3), no separate schema file.
**Interface:** `ovt hdr <file> --measure [--track N] [--frames a-b] -f json -o out.json` → `HdrReport.measures[]` per frame (`max_nits`, `fall_nits`, `p99_nits`, …) + `max_cll_measured`/`max_fall_measured` (the subcommand name `hdr-scan` is **not** accepted; Chapter 12 §12.2.11 is normative); `ovt render <file> --frame N --kind hdr16|sdr8|view --out f.png` (Chapter 12 §12.2.18).
**Steps:** 1. Offscreen surface at `s = 1`. 2. Frame iteration via the playback decoder. 3. JSON writer. 4. Tests on patterns.
**Acceptance tests:** 1. Given `pq_patches_1000.mp4`, When `ovt render --frame 0 --kind hdr16 --out f.png` runs, Then the PNG equals the `HdrPng16` export of WI-1.412 byte for byte. 2. Given the same file, When `ovt hdr --measure --format json` (WI-3.532, using this WI's headless surface) runs, Then `max_cll_measured == 10000 ± 1 %`. 3. Given a 10-bit PQ clip, When `ovt render f --frame 0 --out r.png` and `ovt dump --png --frames 0 -o f_{display_index}.png` (WI-1.507c) run, Then the two PNGs are byte-identical (#1199).
**Size:** M.
**Notes / pitfalls:** the headless surface must run with `s = 1` and peak detection off (R-TM-1); `ovt render` never shares a `pl_gpu` with a GUI.

### WI-4.458 — Android display-capability probe and headroom listener
**Goal:** `DisplayCaps` on Android per §10.4.3/§10.4.5 (native side; Kotlin side in WI-A.404).
**Overlap:** track-A phase-1 deliverable (milestone MA.1) because WI-A.404 depends on it. See chapter 16 §16.3.
**Depends on:** WI-A.401b, WI-1.407.
**Produces:** `render/src/platform/display_caps_android.cpp`, fed by the JNI entry `ovt_jni_set_display_caps` (`android/app/src/main/cpp/ovt_jni.cpp`, registered with the other `OvtNative` methods, no `Java_*` export) through libovt-render's internal `ovt::render::detail::set_android_display()` (`render/src/platform/display_caps_android_rules.h`), which Android's `display_probe()` reads; libovt-render stays free of JNI and the arrays are marshalled once (accepted `spec-question` #1770, PR #1772). The report store exists once per process because `ovt_render` is a shared library linked by both `libovt_jni` and `libovt_studio`; the header records that.
**Interface:** `DisplayCaps` (§10.4.5); JNI signature `nativeSetDisplayCaps(int[] hdrTypes, float maxNits, float minNits, float maxFall, float hdrSdrRatio, int apiLevel)`.
**Steps:** 1. JNI struct marshalling. 2. Re-probe hook → `retarget()`.
**Acceptance tests:** 1. Given the Pixel Tablet (SDR panel, D12), When probed, Then `hdr_capable == false`, `supports_pq == supports_hlg == false`, `reason == "display has no HDR mode"` and `source == "Display.Mode.supportedHdrTypes"`. 2. Given the HDR-capable Android device `android-hdr` of chapter 14 §14.9.2, When probed, Then `supports_pq == true` and `max_nits > 203`.
**Size:** S.
**Notes / pitfalls:** `getSupportedHdrTypes()` on the *mode* (API 34) may list types the current mode cannot show — re-probe on `onDisplayChanged`.

### WI-4.459 — Manual HDR release checklist and documentation
**Goal:** `docs/dev/hdr-checklist.md` and `docs/dev/display-capabilities.md` describing §10.4 behaviour per platform for support staff.
**Depends on:** WI-4.450, WI-1.406, WI-0.055 (ChromeOS HDR spike result).
**Produces:** the two documents; release-notes template section.
**Interface:** §10.9.4 checklist rows; chapter 14 §14.10.5.
**Steps:** 1. Write the per-platform procedure (macOS XDR, Plasma/GNOME, HDR Android device, Chromebook, Pixel Tablet SDR). 2. Result template. 3. Link from the release-notes template.
**Acceptance tests:** 1. Given a release candidate, When the checklist is executed, Then every row has a recorded result.
**Size:** S.
**Notes / pitfalls:** the checklist is the only place where absolute-luminance claims are verified with a colorimeter; CI cannot replace it.

### WI-4.460 — GPU-resident playback frames (`pl_map_avframe`)
**Goal:** Keep hardware-decoded playback frames on the GPU from decoder to `pl_frame`: `CVPixelBufferRef`/IOSurface on macOS, DRM-PRIME on Linux VA-API, through libplacebo `pl_map_avframe`, instead of the semi-planar read-back of chapter 7 §7.6.3.
**Depends on:** WI-2.171 (all parts), WI-1.401.
**Produces:** a GPU-handle extension of `ovt_Picture`/`Picture` (§10.2.1; its own chapter 6/§0.5 change, owner approval), `render/src/pipeline/frame_map_hw.cpp`, `render/tests/test_frame_map_hw.cpp`, Mini record `docs/acceptance/wi/WI-4.460.md`.
**Interface:** §10.2.1 `Picture`, §10.3.1 `pl_frame`; chapter 7 §7.6.3 platform table (macOS and Linux rows).
**Steps:** 1. Handle type and ownership rules in `Picture` (release on `generation` change). 2. `pl_map_avframe` path per platform with read-back fallback. 3. A/B, scopes and plane views still read pixels: map-then-download on demand. 4. Tests: mapped vs read-back frame renders identically (golden).
**Acceptance tests:** 1. Given an H.264 stream decoded by VideoToolbox on the Mini, When rendered 1:1, Then the output equals the read-back path's output and no `av_hwframe_transfer_data` call occurs (counter). 2. Given a mapped frame, When a scope is opened, Then the pixel read-out equals the read-back path's values.
**Size:** M.
**Notes / pitfalls:** deferred out of WI-2.171 v1 (step 3's "where supported" clause; Fable ruling on #1040, 2026-12-12) because `ovt_Picture` has no GPU handle; a deferral, not a narrowing of an acceptance test. Hardware-bound (`needs-hardware:m1-air-8gb`).

### Phase A — Android

### WI-A.400 — HDR `SurfaceView` sibling in the Android shell
**Goal:** `HdrSurfaceView.kt`: a `SurfaceView` positioned over the Picture panel, lifecycle-safe.
**Overlap:** this WI extends `HdrSurfaceView.kt` and `hdr_surface.cpp` of WI-0.052 with the geometry callbacks, visibility rule and lifecycle tests; no `HdrSurface.kt`/`hdr_surface_jni.cpp`. See chapter 16 §16.3.
**Depends on:** WI-0.050 (Android Gradle project with `QtQuickView`), WI-0.052 (`HdrSurfaceView.kt` skeleton), WI-A.450.
**Produces:** extensions to `android/app/src/main/kotlin/org/openvideotools/studio/HdrSurfaceView.kt` and `android/app/src/main/cpp/hdr_surface.cpp` (geometry callbacks, visibility rule), `android/app/src/androidTest/java/org/openvideotools/studio/HdrSurfaceGeometryTest.kt`.
**Interface:** QML → Kotlin geometry callback: the `AndroidShell.qml` root emits `pictureSurfaceChanged(string)` carrying `"x,y,w,h,visible"` in window px (one string, because a `QtQuickView` signal listener takes a single Integer/Double/Float/Boolean/String argument), checked once per frame (`afterAnimating`) and emitted only on change; `MainActivity` parses it and calls `HdrSurfaceView.onPictureRectChanged(x, y, w, h)` and `setPictureVisible(visible)`, coalesced to one UI-thread update per frame (`postOnAnimation`). Kotlin `external fun`s on `OvtNative`, each with `session` first as every §13.4.4 entry: `nativeSurfaceCreated(session, Surface)` = `ovt_jni_surface_attach`, `nativeSurfaceChanged(session, w, h)` = `ovt_jni_surface_resize`, `nativeSurfaceDestroyed(session)` = `ovt_jni_surface_detach`, `nativeSetVisible(session, bool)` = `ovt_jni_set_visible`; the test-only `ovt_jni_surface_stats` on `OvtNativeTest` (debug source set) backs AT2 (chapter 13 §13.4.4 JNI block, #849).
**Steps:** 1. `FrameLayout` with `QtQuickView` + `SurfaceView` (default z-order below the Qt UI, no `setZOrderMediaOverlay` call, #436). 2. Geometry updates on the UI thread. 3. `window.colorMode = COLOR_MODE_HDR`. 4. Visibility toggling (popup rule R-ARCH-3).
**Acceptance tests:** 1. Given the Picture panel is resized by dragging a splitter, When measured, Then the `SurfaceView` bounds equal the panel bounds within 1 px on every frame. 2. Given the Activity is rotated (the manifest handles `orientation|screenSize` itself, chapter 13 §13.4.4 item 1, so the platform may keep the `Surface` and send only `surfaceChanged`), When the configuration change completes, Then `ovt_jni_surface_stats` reports exactly one live window reference (acquired − released == 1, `held == 1`), `failures == 0` and `ready` set, i.e. the last attach or resize succeeded; and Given `Activity.recreate()` (the path that "Don't keep activities" and process restore take), When the new Activity is up, Then a new window is attached, the previous one was released (acquired − released == 1) and LeakCanary's `DetectLeaksAfterTestSuccess` retains no `MainActivity`/`HdrSurfaceView` (LeakCanary is an `androidTestImplementation` dependency only, Apache-2.0, never in a user APK) (#849).
**Size:** M.
**Notes / pitfalls:** visibility rule (chapter 11 §11.5.5 rule 3): the sibling is shown when the Picture panel is on screen, its rectangle is non-empty and no popup is open (a visible child of `Overlay.overlay`); window focus is ignored, as #702 decided for the desktop (#849). Making the PictureHost a transparent hole in NATIVE mode and the `NativeSurfaceHost` Android backend stay with WI-A.454. `ANativeWindow_fromSurface` adds a reference — release it in `nativeSurfaceDestroyed`; if a device does not composite Qt's surface above the default-z-order `SurfaceView` (WI-0.055 checks), revisit the order with `setCompositionOrder` (API 36) and the popup rule R-ARCH-3 (#436).

### WI-A.401 — EGL + dataspace native target (`AndroidWindow`): EGL side (part a, §16.2.6, #1630)
**Goal:** `render/src/platform/android_egl.cpp` per §10.4.3: the dataspace, the EGL config, the HDR metadata attributes, the encoding rule and the SDR fallback decision, tested on the host behind a fake EGL / `ANativeWindow` seam. The libplacebo swapchain, the NATIVE path in `VideoSurface` and the device tests are WI-A.401b (split accepted in `spec-question` #1630).
**Depends on:** WI-1.403, WI-A.400.
**Produces:** `render/src/platform/android_egl.cpp`, `render/tests/test_android_dataspace.cpp`.
**Interface:** `DisplayTarget::Kind::AndroidWindow`; encoding selection rule (§10.4.3: `Pq10` / `Hlg10` / `Srgb8`). Internal seam (#1630): `NativeOutput` (`render/src/platform/native_target.h`) stays Vulkan-only; GL targets get a separate `detail::GlNativeOutput` in `android_egl.cpp` that owns `EGLDisplay`/`EGLContext`/`EGLSurface`, exposes `make_current`/`release_current`/`swap_buffers` for libplacebo and `configure(encoding, w, h)` / `set_content_metadata(hdr)` mirroring `NativeOutput`. How `VideoSurface` picks the seam (a second `create` in the native provider, or a kind switch) is the implementer's call; nothing leaves libovt-render, no public header changes.
**Steps:** 1. Dataspace before the EGL surface exists and again after `eglCreateWindowSurface`. 2. RGB10A2 config with the `EGL_RED_SIZE 8` retry; `EGL_EXT_gl_colorspace_bt2020_pq`/`_hlg` when present. 3. SMPTE2086/CTA861.3 surface attributes (value × `EGL_METADATA_SCALING_EXT`). 4. The §10.4.3 encoding rule and the `RND-0050` SDR fallback decision (the decision part of the original step 5).
**Acceptance tests:** 1. Given the fake EGL / `ANativeWindow` seam of `render/tests/test_android_dataspace.cpp` on the host, When the NDK dataspace constants, the encoding rule (HDR10 → `Pq10`, HLG-only panel → `Hlg10`, SDR → `Srgb8`), the SMPTE2086/CTA861.3 attribute scaling and a non-zero `ANativeWindow_setBuffersDataSpace` return are exercised, Then the constants equal those of `<android/native_window.h>`, each panel yields its encoding, every attribute equals the metadata value × `EGL_METADATA_SCALING_EXT`, and the fault case selects `Srgb8` and logs `RND-0050` exactly once (the logic behind WI-A.401b AT3).
**Size:** M.
**Notes / pitfalls:** `eglCreateWindowSurface` or the config with 10-bit channels can fail on some Mali drivers. Then build one SDR surface (`EGL_RED_SIZE 8`, BT709 dataspace, no metadata; FR-HDR-008 forbids 8-bit PQ/HLG), keep HDR off for the process, and report "10-bit EGL window surface unavailable on this GPU; SDR output" as the Display panel reason (#1630). Log `GL_VERSION` and `glsl.compute`; compute is not required (#1534); libplacebo reports `max_buf_size = 0` on GLES (#1501).

### WI-A.401b — EGL + dataspace native target (`AndroidWindow`): GL swapchain, NATIVE path and device tests (part b of WI-A.401, §16.2.6, #1630)
**Goal:** The libplacebo OpenGL swapchain on the WI-A.401 EGL context, the `Kind::AndroidWindow` NATIVE path of `VideoSurface`, and the three device acceptance tests.
**Depends on:** WI-A.401.
**Produces:** delivered in two parts under this one id (Fable reviewer, early review of part 1; no letter suffix because both parts share the block). Part 1: `render/src/surface/video_surface_impl.cpp` (NATIVE path for `Kind::AndroidWindow`, the `retarget()` rebuild across the `pl_gpu` change), the `retarget()` comment of `render/include/ovt/render/video_surface.h` (§10.2.7, #1630) and the host GLES tests. Part 2: `android/app/src/androidTest/java/org/openvideotools/studio/HdrSurfaceTest.kt` and the device runs of acceptance tests 1 to 3 (`[needs-android-hdr]`). The WI is Done only when the device records exist (`docs/acceptance/wi/WI-A.401b.md`).
**Interface:** `VideoSurface::retarget()` across a `pl_gpu` change (§10.2.7); `VideoSurface::caps()` on the NATIVE GL path. The NATIVE path owns its own context (§10.4.3) and does not depend on WI-A.403.
**Steps:** 1. `pl_opengl_create` with make/release-current callbacks on the `detail::GlNativeOutput` context; `pl_opengl_create_swapchain` (§10.4.3). 2. The `Kind::AndroidWindow` NATIVE path in `VideoSurface`. 3. `retarget()` across the `pl_gpu` change (Android EMBEDDED ↔ NATIVE only): tear down and rebuild every GPU object on the new `pl_gpu` — renderer, overlay GPU state (rebuilt from the `OverlaySet` the surface already owns, so overlays are not re-sent), compare state, measurer; leave picture slots A/B empty until the next `set_frame`/`set_compare`. The host re-sends the current picture(s) right after a mode-changing `retarget()`; on Android that host is WI-A.454's `PictureHost`, which holds the current decoded frame anyway. A retarget within the same mode, and every retarget on macOS and Linux (same `pl_gpu`), keeps today's behaviour. (Steps 1 to 3 and the host GLES tests are part 1.) 4. `HdrSurfaceTest.kt` and the device runs (part 2).
**Acceptance tests:** 1. Given the Lenovo Googlebook 15 as the `chromebook-hdr` device of chapter 14 §14.9.2, standing in for `android-hdr` (HDR10 and/or HLG in `supportedHdrTypes`), When NATIVE is requested for a PQ stream, Then `active_encoding() == Pq10` (or `Hlg10` on an HLG-only panel), `ANativeWindow_setBuffersDataSpace` returned 0 and `adb logcat -d -s OVT_HDR` shows `dataspace=BT2020_PQ` (line format of chapter 13 WI-0.052). 2. Given the Dell XPS Googlebook (SDR panel) or an SDR-only emulator, When a PQ stream is opened, Then NATIVE is never requested (`hdr_capable == false`), EMBEDDED `Srgb8` is used and no `RND-0050` is logged. 3. Given the Lenovo Googlebook 15 with `ANativeWindow_setBuffersDataSpace` returning non-zero (fault injection in the test), When NATIVE is requested, Then `Srgb8` is used, `RND-0050` is logged once and `OVT_HDR dataspace=SRGB` is logged.
**Size:** L.
**Notes / pitfalls:** The NATIVE GL path reports the same `RendererCaps` gaps as EMBEDDED on GLES — the `unavailable_overlay_passes` bits of WI-A.408, `measurements_available = false`, no `pl_buf` id readback — without `RND-0002`; the display path (tone mapping, dither into RGB10A2) needs neither buffers nor compute (#1630). Sharing the EMBEDDED context's share group so that one `pl_gpu` serves both modes is rejected: an EGL context can be current on only one surface per thread, and libplacebo's GL swapchain needs the window surface's context. An EMBEDDED → NATIVE switch costs one re-upload and one blank frame unless the host re-sends before the next render. The `[needs-android-hdr]` weekly tag stays on AT1 and AT3 so that a real HDR tablet runs them later; the `pixel-tablet` budgets of §14.9.3 apply unchanged on the Googlebook (§14.9.2). If the device's NATIVE GL log line says `r16 no`, the part-2 device records of acceptance tests 1 and 3 wait for WI-A.411's `R16F` fallback (#1736): the 16-bit pattern frame would otherwise be refused with `RND-0001`.

### WI-A.402 — ChromeOS HDR hardware spike
**Goal:** Execute §10.4.4 and record the verdict.
**Overlap:** superseded by WI-0.055 (ChromeOS/Android HDR hardware spike, phase 0 week one); the §10.4.4 pass/fail criteria become the Interface of WI-0.055 and the verdict is recorded in `docs/platforms/chromeos-hdr.md`. See chapter 16 §16.3.
**Depends on:** none (standalone app).
**Produces:** `android/spike-hdr/` (Kotlin + NDK), `docs/dev/chromeos-hdr-spike.md`.
**Interface:** the pass/fail criteria of §10.4.4.
**Steps:** 1. Spike app. 2. Run on an HDR Chromebook, on the `android-hdr` device (positive control) and on the Pixel Tablet (SDR negative control). 3. Record logs/measurements. 4. Decision recorded; owner informed (risk register, Chapter 17).
**Acceptance tests:** 1. Given the document, When reviewed, Then it contains device, OS versions, dataspace rc, `supportedHdrTypes`, measurements and a PASS/FAIL line.
**Size:** M.
**Notes / pitfalls:** on ChromeOS `dumpsys SurfaceFlinger` runs inside ARCVM — use `adb` over the Crostini bridge; the Exo pass-through verdict can differ between ChromeOS channels, record the exact build.

### WI-A.403 — Shared-context GL interop for EMBEDDED mode on Android
**Goal:** `Interop::GlTexture` with a context shared with Qt's.
**Depends on:** WI-1.404, WI-A.450.
**Produces:** `android/app/src/main/cpp/gl_share.cpp`, `app/src/picture_host_android.cpp`.
**Interface:** `Interop::GlTexture` (§10.2.2 Android row), fence rule of that row.
**Steps:** 1. Obtain Qt's `EGLContext` via `QOpenGLContext::nativeInterface<QNativeInterface::QEGLContext>()`. 2. Create a shared context on the render thread. 3. `pl_opengl_create` on the shared context, which the host makes current around every `VideoSurface` call (`init`, `set_frame`, `render`, `resize`, destruction) and restores Qt's after; no make/release-current callbacks (they would need a `DisplayTarget` field; the NATIVE path of WI-A.401b owns its own context, §10.4.3) (#725). 4. `glFenceSync`/`glWaitSync` in the share group (GLES 3.0 core); if the shared context cannot be created the host falls back to `Interop::None` (CPU copy) as the Vulkan row does; `glFinish` only behind `OVT_RENDER_GL_FINISH=1`.
**Acceptance tests:** 1. Given the emulator, When a frame is shown in EMBEDDED mode, Then the Qt item screenshot equals `SdrPng8` ≤ 0.1 % differing. 2. Given 300 frames with the fence path, When presented, Then no frame shows a partially rendered texture (checksum of each presented frame equals an offscreen render).
**Size:** M.
**Notes / pitfalls:** Qt's GLES context on Android is created on the render thread — create the shared context from that thread's `eglGetCurrentContext()` or `EGL_BAD_MATCH` follows. A GLES context without `GL_EXT_texture_norm16` has no sampleable `r16`, so 10-bit pictures are refused until WI-A.411's `R16F` fallback (#1736). Gap (#1089, PR #727): `host_readable` is requested only where the plane format allows it (requesting it for every plane made every allocation fail on GLES), and the probe skips planes it cannot read, so `Pick.code[]` is empty and the FR-PLN-002 status-bar value is missing on Android until WI-A.407 adds the GLES code-value path of §10.5.7.

### WI-A.404 — Kotlin display-capability and headroom plumbing
**Goal:** display HDR capability query (`Display.getMode().getSupportedHdrTypes()` on API ≥ 34, `Display.getHdrCapabilities()` fallback below), `hdrSdrRatio` listener, `setDesiredHdrHeadroom` per §10.4.3.
**Overlap:** this WI extends `DisplayCaps.kt` created as a stub by WI-0.052. See chapter 16 §16.3.
**Depends on:** WI-A.400, WI-4.458.
**Produces:** `android/app/src/main/kotlin/org/openvideotools/studio/DisplayCaps.kt`.
**Interface:** `nativeSetDisplayCaps(...)` of WI-4.458; `Display.Mode.getSupportedHdrTypes()` (API 34+), `Display.getHdrCapabilities()` (API < 34 types; luminance on all levels), `Display.getHdrSdrRatio()` (API 34), `SurfaceView.setDesiredHdrHeadroom()` and `Window.setDesiredHdrHeadroom()` (API 35, #2022).
**Steps:** 1. Query and marshal to JNI. 2. API-level guards (28/34/35). 3. Headroom 2.0 in the panel layout / 8.0 in the player layout (#1998), on SDR displays too.
**Acceptance tests:** 1. Given API 35, When the picture enters the player layout (§11.5.8), Then `setDesiredHdrHeadroom(8.0f)` is called on the SurfaceView and on the window, and `2.0f` on both again in the panel layout (verified by instrumentation test, which runs on the SDR emulator too, #1998, #2022). 2. Given the Pixel Tablet, When the app queries the display, Then `hdrTypes` is empty and the HDR toggle stays disabled.
**Size:** S.
**Notes / pitfalls:** `registerHdrSdrRatioChangedListener` throws when `isHdrSdrRatioAvailable()` is false — guard it; unregister in `onStop`. This WI delivers the cap half of §10.4.3 (8.0 player / 2.0 panels); the content-derived value `min(content_peak / 203, cap)` is WI-A.404b (#2000).

### WI-A.404b — Content-derived HDR headroom on Android (part b of WI-A.404)
**Goal:** FR-AND-003's value: while HDR content is shown, request `min(content_peak / 203, cap)`, rounded to 0.01 and never below 1.0 (#2039), with the layout cap of §10.4.3 (8.0 in the player layout, 2.0 in the panel layout); request the cap itself when the content's peak is unknown, not finite or ≤ 0, or no HDR content is shown (#2000).
**Depends on:** WI-A.404, WI-A.454.
**Produces:** `android/app/src/main/kotlin/org/openvideotools/studio/DisplayCaps.kt`, `HdrSurfaceView.kt` and `SiblingWindow.kt` (extended), `app/src/native_surface_host.{h,cpp}`, `app/src/picture_host.{h,cpp}` and `app/src/platform/android_native_host.cpp` (extended: the content-light forwarding of Step 1, #2057), `android/app/src/androidTest/java/org/openvideotools/studio/HeadroomTest.kt`.
**Interface:** §10.4.3; FR-AND-003; the static HDR metadata the host passes to the surface (FR-HDR-011: CTA-861.3 MaxCLL, else the ST 2086 mastering maximum luminance, else unknown); `systemBarsMode` (`panels` / `player` / `immersive`) of WI-A.460.
**Steps:** 1. Pass the content peak in cd/m² (MaxCLL, else mastering maximum luminance, else unknown) from the native host to Kotlin when the shown content changes; only the host presenting NATIVE forwards the peak, since an EMBEDDED picture is tone-mapped in Qt and counts as "no HDR content shown", so a host leaving NATIVE sends "no HDR content" once (#2057). 2. On every change of the peak or the layout, request `max(round(min(peak / 203, cap) × 100) / 100, 1.0)` (#2039), or the cap when the peak is unknown, not finite or ≤ 0, or no HDR content is shown, on both the SurfaceView and the Activity's window (§10.4.3, #2022). 3. Log the same value, with two decimals, as `desiredHeadroom=<v>` in the `hdr:` logcat line of FR-AND-003.
**Acceptance tests:** 1. Given `syn_h265_main10_pq_hdr` (MaxCLL 1000) shown in the player layout on an API ≥ 35 device, When it is displayed, Then `setDesiredHdrHeadroom(4.93f)` is called and `adb logcat -s OVT` shows `desiredHeadroom=4.93` (FR-AND-003 acceptance). 2. Given the same content in the panel layout, When it is displayed, Then `setDesiredHdrHeadroom(2.0f)` is called. 3. Given HDR content with no MaxCLL and no mastering metadata, When it is displayed in either layout, Then the layout cap (8.0 or 2.0) is requested. 4. Given no HDR content shown, When the layout changes, Then the cap is requested, as WI-A.404 does.
**Size:** S.
**Notes / pitfalls:** Android app only (Kotlin and the app's native host, `app/src/`; #2057); no public header, schema, ABI or CLI change. The instrumentation tests inject the peak through the same JNI setter the host uses, so they run on the SDR emulator; the photographed `hw-test:AndroidPqHeadroom` check stays on the `android-hdr` device.

### WI-A.405 — Android performance tuning for overlays (GLES)
**Goal:** Meet the D5 Android overlay budget (chapter 14 §14.9.3 `pixel-tablet` row) on the Pixel Tablet with all overlays.
**Depends on:** WI-2.438, WI-A.403 (GLES interop; HDR output is not needed for performance), WI-A.408 (the overlay passes run on GLES at all, #1530).
**Produces:** Android budget rows in `tests/perf/budgets.json` (`bench_overlay_4k_mv_arrows` on the `pixel-tablet` runner at 1080p), culling threshold tuning (R-8K-1 at 262,144 cells), `android/app/src/androidTest/java/org/openvideotools/studio/RenderBenchTest.kt` (drives the benchmark binary).
**Interface:** chapter 14 §14.9.3 budget table; `tools/perf_run.py --runner pixel-tablet`.
**Steps:** 1. Run the render benchmarks via the instrumentation harness. 2. Profile with AGI/Perfetto. 3. Tune texture formats (RGBA16F vs RGBA32F instance data where precision allows).
**Acceptance tests:** 1. Given the chapter 14 §14.9.3 Android input (`fa_1080p_dense.bin`) and, as a second run, `real_1080p_hevc_frame.fb`, When `bench_overlay_4k_mv_arrows` runs on `pixel-tablet`, Then p95 meets the §14.9.3 `pixel-tablet` budget for both inputs.
**Size:** M.
**Notes / pitfalls:** Mali/Adreno tilers penalise mid-frame readbacks — move the id-buffer download (a synchronous `glReadPixels` on GLES, WI-A.408b) after `eglSwapBuffers`; `RGBA16F` instance data loses precision above 2048-sample MVs, keep RGBA32F for those.

### WI-A.406 — `AHardwareBuffer` + Vulkan path (optional, gated)
**Goal:** Alternative presentation per §10.4.3 if WI-A.405 fails by > 2×.
**Depends on:** WI-A.405 result.
**Produces:** `render/src/platform/android_ahb.cpp`.
**Interface:** `DisplayTarget::Kind::AndroidWindow` with `native2 = ASurfaceControl*`; §10.4.3 "`AHardwareBuffer` alternative".
**Steps:** 1. `ASurfaceControl` from the `SurfaceView`. 2. Vulkan images bound to `AHardwareBuffer`. 3. Transactions with dataspace + metadata. 4. libplacebo renders to wrapped images (`pl_vulkan_wrap`).
**Acceptance tests:** 1. Given the `android-hdr` device, When enabled, Then the PQ pattern displays identically to the EGL path (§10.4.4 criteria) and p95 improves ≥ 1.5×.
**Size:** L.
**Notes / pitfalls:** `ASurfaceTransaction_setHdrMetadata_*` expects CTA-861.3 values in nits and ST 2086 primaries as floats (no ×50000 scaling, unlike EGL).

### WI-A.407 — GLES code-value probe path (Android)
**Goal:** `Pick.code[]` on GLES per §10.5.7 (#1089): where the plane format is not `PL_FMT_CAP_HOST_READABLE`, the surface reads the sample(s) under the cursor through a renderable copy (a blit of the plane window into an `R8`/`R16` renderable texture read with `glReadPixels` on an FBO, or a tiny pass writing the raw code into an `RGBA8`/`R32UI` renderable target), mirroring the id-buffer 1×1 rule, so that the FR-PLN-002 status-bar value appears on Android.
**Depends on:** WI-A.403, WI-2.435.
**Produces:** the GLES branch of the probe window download in `render/src/surface/video_surface_impl.cpp` (or a new `render/src/gl/probe_readback.cpp` it calls), tests `render/tests/test_pick_gles.cpp` (Mesa GLES 3.0/3.2 and lavapipe) and the emulator check `android/app/src/androidTest/java/org/openvideotools/studio/ProbeCodesTest.kt` (debug-only JNI hook, the WI-A.411 pattern; listed in `tools/android/instrumented_classes.txt` so `android-emulator-smoke` runs it; the render Catch2 tests are not built for Android, accepted `spec-question` #2003).
**Interface:** §10.5.7 picking algorithm; `Pick` (§10.2.6) unchanged; no public header, schema or ABI change.
**Steps:** 1. Format probe at `init`: per plane, host-readable or not. 2. Renderable-copy path (1×1 at the cursor, or the 64×64 window when the format is renderable) with the same `> 32 samples` re-download rule. 3. Native bit depth preserved (the code's bytes in an `RGBA8` target, two bytes per sample and two samples per texel, or `R16`/`R32UI` where renderable and readable; on the R16F fallback of #1736 only planes up to 11 bits exist (12–16-bit planes are refused with `RND-0001`), so the copy reads those codes exactly; #2003). 4. Tests.
**Acceptance tests:** 1. Given the Android emulator showing a 10-bit plane view, When the cursor rests on a sample, Then the status bar shows `Y=<v> U=<v> V=<v>` equal to the decoded sample values at that position (compared with the CPU copy of the frame). 2. Given 300 cursor moves, When picked, Then no `pick()` exceeds the §10.5.7 budget (≤ 3 × 8 KB per download; one download per > 32-sample move).
**Size:** S.
**Notes / pitfalls:** a follow-up to WI-A.403 (PR #727) raised by its review; the Vulkan/Metal/D3D paths keep `pl_tex_download`. `glReadPixels` on an `R16` FBO needs `GL_EXT_texture_norm16` or an `R32UI` detour on GLES 3.0 devices.

### WI-A.408 — Overlay passes on GLES (Android), render side: dialect layer, fill, lines and misc passes, `caps()`, `RND-0080`, GLES CI test
**Goal:** The overlay passes of §10.5 run on libplacebo's OpenGL ES backend (GLES ≥ 3.0 / GLSL ES 3.00) per the §10.5 backend and dialect rule (#1530): today every pass refuses a GPU without `glsl.vulkan`, uses push constants (unavailable on GL) and `#version 450` with `gl_VertexIndex`, and the label vertex buffer is a `pl_buf`, which libplacebo cannot create on GLES; block overlays therefore fail on the Pixel Fold and the emulator (#1501). Part a (this block, render side): the dialect prelude, the fill, lines and misc passes, the `caps()` query, `RND-0080`, the forced-failure test hook and the GLES CI test. Part c (WI-A.408c, app side): "n/a (renderer)" in the mode menu, the Legend and the HDR panel, the Diagnostics rows and the emulator smoke check. Part b (WI-A.408b): arrows, labels and sample values, and the id buffer. Merge order a, c, b, dependencies a → c → b (coordinator split at the size cap, §16.2.6; confirmed by Reviewer D).
**Depends on:** WI-A.403 (builds on the merged overlay passes of WI-2.434, WI-2.435 and WI-2.436, which the §16.2.5 milestone-order rule keeps out of this line because they are M2.2 rows; Reviewer D listed them in #1530).
**Produces:** `RendererCaps`, `OverlayPass`, `caps()`, `overlay_pass_error()` and `measurements_error()` in `render/include/ovt/render/video_surface.h` (§10.2.7; implemented by `VideoSurfaceImpl`, the stub and the test fakes); `render/src/overlay/dialect.h` (prelude: version line, `VID`, constants block, binding of vertices and constants) and the GL branches of `render/src/overlay/pass_fill.cpp`, `pass_lines.cpp`, `pass_misc.cpp`; `RND-0080` in `render/src/overlay/`; `render/tests/test_overlay_gles.cpp` in the `ovt_tests_placebo_gles` setup of `render/tests/CMakeLists.txt`.
**Interface:** §10.5 backend and dialect rule; §10.10 `RND-0080`; chapter 11 §11.3.2 "n/a (renderer)". `OverlayConfig`, `ViewState`, the public headers, the schemas and the CLI are unchanged; per-mode availability is app-side.
**Steps:** 1. Dialect prelude; constants as `pl_var` uniforms on GL, push constants on Vulkan; vertices through `vertex_data`, never a `pl_buf`; samplers by name; one shader body per pass. 2. Port fill, lines and misc. 3. Pass-creation failure → its `OverlayPass` bit and reason in `caps()`, `RND-0080` once per surface and pass, `last_error()` stays empty, `init()` still succeeds, the "RND-0002 … overlays: …" report goes away; the measurer's init check sets `measurements_available`; test hook that forces a failure. 4. Tests (the app side is WI-A.408c).
**Acceptance tests:** 1. Given the §10.9.2 item 4 overlay fixtures that use only this part's passes, When rendered on Mesa surfaceless GLES 3.0 (`ovt_tests_placebo_gles`, GLSL ES pinned to 3.00), Then each matches the lavapipe golden under the §10.9.2 comparison rule (if the SDF label pass exceeds the tolerance, raise a `spec-question`: never widen the tolerance or keep a second golden set without a ruling); the GLES golden set includes three cases for the §10.5 pass formats: MVs at quarter- and eighth-sample positions including the codec maximum and an off-picture endpoint, an 8K-wide picture with an arrow near the right edge, and a heatmap at its minimum, its maximum and one level above the minimum, each compared with the lavapipe golden under the same rule. 2. Given a pass whose creation is forced to fail (test hook), When the picture renders, Then the frame is drawn, only that pass's bit is set in `caps()` with its reason in `overlay_pass_error()`, `last_error()` is "" and exactly one `RND-0080` line is logged over several renders; and Given Mesa GLES before WI-A.409, Then `caps().measurements_available` is false, while lavapipe reports every pass available and `measurements_available == true`. (The app-side assertions and the emulator check are WI-A.408c AT1 and AT2.)
**Size:** L.
**Notes / pitfalls:** the finding of #1530 that `glsl.compute` is false on GLES 3.2 (libplacebo tests only `GL_ARB_compute_shader`) bears on §10.7 and is its own `spec-question`, not part of this WI. #1501 part 1 (never draw `lastError` over the picture) is a separate small fix under the chapter 11 Errors rule and needs no spec change. Until the spec pass that records this ruling merges, the code carries `SPEC-ASSUMPTION(#1530)`.

### WI-A.408b — Overlay passes on GLES (Android): arrows, labels and sample values, id buffer (part b of WI-A.408, §16.2.6)
**Goal:** The remaining overlay passes (MV arrows, labels and sample values) and the id buffer run on GLES per the §10.5 dialect rule and pass formats; the id-buffer read is a `pl_tex_download` into host memory without a `pl_buf` (§10.5.7); the emulator smoke step's staged `RND-0080` allowance of WI-A.408c is removed for the three pass entries (arrows, labels, id buffer) only; the `measurements unavailable` entry stays until WI-A.409 (Reviewer C on PR #1611).
**Depends on:** WI-A.408, WI-A.408c (dependencies a → c → b; each part has its own green run and review).
**Produces:** the GL branches of `render/src/overlay/pass_arrows.cpp`, `pass_labels.cpp` and `render/src/overlay/idbuffer.cpp` (label corners through `vertex_data`, no `pl_buf`); `render/tests/test_overlay_gles.cpp` extended; `docs/acceptance/wi/WI-A.408.md` (Pixel Fold record).
**Interface:** §10.5.7 picking algorithm; `Pick` (§10.2.6) unchanged.
**Steps:** 1. Port arrows and labels/sample values on the dialect prelude. 2. Id buffer: `pl_tex_download` 1×1 at the cursor on GLES (synchronous `glReadPixels`; the tiler cost is WI-A.405's concern). 3. Tests and the device record.
**Acceptance tests:** 1. Given the §10.9.2 item 4 overlay fixtures that use this part's passes, When rendered on Mesa surfaceless GLES 3.0 as in WI-A.408 AT1, Then each matches the lavapipe golden under the §10.9.2 comparison rule. 2. Given the GLES surface, When `pick()` is called under a known block, Then it returns that block's id. 3. A manual record on the Pixel Fold in `docs/acceptance/wi/WI-A.408.md` (overlays on, no `RND-0002`/`RND-0080`); the WI is not Done without it.
**Size:** M.
**Notes / pitfalls:** `RGBA32F`/integer instance textures are read with `texelFetch` only; keep RGBA32F where WI-A.405 says precision needs it.

### WI-A.408c — Overlay passes on GLES (Android), app side: "n/a (renderer)", Diagnostics rows, emulator smoke check (part c of WI-A.408, §16.2.6)
**Goal:** The app consumes `caps()` (§10.2.7): the overlay modes whose pass is unavailable read "n/a (renderer)" in the mode menu and the Legend, the HDR panel's Measurements and Scopes read it when `measurements_available` is false (chapter 11 §11.3.2, §11.3.14), one Warning `RND-0080` Diagnostics row per newly set bit and no red badge; the emulator smoke job checks a frame with overlays on.
**Depends on:** WI-A.408.
**Produces:** the mode → pass table and availability in `app/src/models/OverlayModes.cpp` ("n/a (renderer)", accessible name "unavailable"), `LegendPanel.qml`, the HDR panel state, the `PictureHostStats` read of `caps()` and the Diagnostics rows; the overlays-on step of `tools/android/smoke.sh`; app tests.
**Interface:** §10.2.7 capability rules; chapter 11 §11.3.2 and §11.3.14; no public header, schema or CLI change.
**Steps:** 1. Read `caps()` at each stats sync. 2. One table from modes to passes. 3. "n/a (renderer)" states and one Warning row per new bit (reason from `overlay_pass_error()` / `measurements_error()`); the monitor view adds no rows. 4. Smoke step and tests.
**Acceptance tests:** 1. Given the WI-A.408 forced-failure hook, When the app runs several stats syncs, Then the dependent modes read "n/a (renderer)" in the mode menu and the Legend (accessible name "unavailable"), exactly one `RND-0080` row is in `DiagnosticsModel`, and no badge is shown; and Given `measurements_available == false`, Then the Measurements and Scopes tabs read "n/a (renderer)" while a surface with `measurements_available == true` and `valid == false` keeps its waiting state. 2. Given the `android-emulator-smoke` job with overlays on, When a frame is shown, Then the logcat holds no `RND-0002` and no `RND-0080` for the Fill, Lines or Misc passes; until WI-A.408b lands the step allows `RND-0080` for Arrows, Labels and IdBuffer only, as a fixed list named in the step itself (not a pattern), stated under Deviations in the WI-A.408c PR body, plus, as a separate fixed string, `RND-0080 measurements unavailable` (Mesa GLES before WI-A.409 reports `measurements_available == false` because it has no compute shaders, #1534; the line is printed, never counted as evidence, and the in-process check judges only Fill, Lines and Misc; Reviewer C on PR #1611); WI-A.408b removes the three pass entries so that any pass `RND-0080` fails, and its reviewer checks exactly those three; WI-A.409 removes the measurements entry (#1530 second addendum; not a narrowing). WI-A.408 is not Done before WI-A.408b lands.
**Size:** S.
**Notes / pitfalls:** `RND-0080` is a Warning: it must never set the red badge of the chapter 11 Errors rule (#1533). Merge order a, c, b.

### WI-A.409 — Scopes on GLES 3.1+ (libplacebo compute on GLES)
**Goal:** The §10.7 scopes (histogram, waveform, vectorscope, CIE xy, MaxCLL/MaxFALL) work on Android: libplacebo's GLES backend gets compute shaders on GLES ≥ 3.1 (#1534), so `measure().valid` becomes `true` there and the "n/a (renderer)" state of chapter 11 §11.3.14 goes away. Required before the chapter 16 §16.6.6 phase-4 track-A gate ("Scopes render on HDR Chromebook", a Chromebook runs the Android app on GLES).
**Depends on:** WI-A.408b (its GLES goldens are the before/after evidence; WI-A.408b itself follows WI-A.408c).
**Produces:** `third_party/patches/libplacebo/0004-gles-compute.patch` (accept `GL_ARB_compute_shader` on GLES ≥ 3.1: `gl_test_ext(gpu, "GL_ARB_compute_shader", 43, 31)` and `glsl.version >= (gles ? 310 : 420)`; query `GL_MAX_SHADER_STORAGE_BLOCK_SIZE` on GLES 3.1+ outside the PBO block; PBOs stay off, #1530), offered upstream and noted in `third_party/VERSIONS.md`; the GLES case in `render/src/measure/measurer.cpp`; `render/tests/test_scopes_gles.cpp`; `docs/acceptance/wi/WI-A.409.md`; the `RND-0080 measurements unavailable` entry removed from the `tools/android/smoke.sh` allow-list of WI-A.408c AT2, so that the emulator smoke job fails on it from then on (Reviewer C on PR #1611).
**Interface:** §10.7; chapter 13 §13.3.7 patch rules; no public header, schema or CLI change.
**Steps:** 1. Patch 0004 as above. 2. Before/after evidence: byte-identical output on the WI-A.408 Mesa GLES goldens and the GLES picture/HDR render tests, including the one case where libplacebo's peak detection is on (`ToneMap::Auto` on a live display, R-TM-1, §10.4; otherwise `peak_detect_params = nullptr`): the test shows what that case changes; if anything else differs, stop and raise a `spec-question`. 3. Scopes on GLES; `measure().valid` true. 4. Device record.
**Acceptance tests:** 1. Given the WI-A.408 GLES goldens and the GLES render tests, When run with patch 0004, Then every output is byte-identical to the run without it (the `Auto` tone-mapping case excepted and documented); neither the goldens nor the §10.9.2 comparison rule is loosened. 2. Given Mesa surfaceless GLES 3.1 (`ovt_tests_placebo_gles`), When `syn_pat_pq_patches_1000` is measured, Then `measure().valid` is true and MaxCLL/FALL/band fractions meet §10.9.2 item 2. 3. A manual record of the scopes on the Pixel Fold (GLES 3.2) and a GLES 3.1 device or the HDR Chromebook, in `docs/acceptance/wi/WI-A.409.md`.
**Size:** M.
**Notes / pitfalls:** fallback only if the patch cannot keep the picture unchanged: fragment-pass accumulation into `R32F` (needs `EXT_color_buffer_float`, cf. `RND-0070`); its counts are not exact and need their own ruling on accuracy before use.

---

### WI-A.411 — 10-bit planes on GLES without `GL_EXT_texture_norm16`: `R16F` upload fallback (#1736)
**Goal:** HDR10 and HLG video plays on GLES devices whose `pl_gpu` has no sampleable unorm `r16` (libplacebo offers it on GLES 3.0 only with `GL_EXT_texture_norm16`): `frame_upload` converts 9- to 11-bit planes to half float on the CPU at `code / 65535` (the value `R16` UNORM samples; `sample_depth` 16, `color_depth = bit_depth`) and uploads `R16F`, lossless for codes up to 11 bits; 12- to 16-bit pictures are refused on such a GPU with the `RND-0001` reason `{bd}-bit planes need a sampleable r16 format`; `ovt doctor` reports `gpu.r16_unorm` (§10.3.1, accepted `spec-question` #1736, Reviewer D). Both Android GL paths (EMBEDDED, WI-A.403; NATIVE, WI-A.401b) gain it; it lands before WI-A.454 feeds decoded HDR frames.
**Depends on:** WI-A.403.
**Produces:** the fallback in `render/src/pipeline/frame_upload.cpp` (format probe once per `pl_gpu`, CPU conversion, float plane description), the `RND-0001` reason, `gpu.r16_unorm` in `render/src/render_probe.cpp`; tests in `render/tests/` (a 10-bit code round-trip, the 12-bit refusal, the GLES host case of WI-A.401b on the `MESA_GLES_VERSION_OVERRIDE=3.0` context now succeeding, the un-overridden ES 3.2 context required to have the extension); `docs/acceptance/wi/WI-A.411.md` for the device timing.
**Interface:** §10.3.1; §10.5 `RND-0001`; chapter 12 §12.2.14 `ovt doctor` `gpu` object (one additive key). No public C header, render header or schema change: `Picture` is unchanged and the conversion is internal to the renderer.
**Steps:** 1. Probe `pl_find_fmt` for a sampleable unorm `r16` once per `pl_gpu`; expose it to the render probe. 2. CPU conversion to half and the float `pl_plane_data` description; 12- to 16-bit refusal. 3. Tests, incl. the WI-A.401b host case on both GLES contexts. 4. Test-only switch (`OVT_RENDER_FORCE_NO_R16` on hosts; the debug-only JNI hook on Android, kept out of release builds by `tools/tests/test_android_test_hooks_guard.py`; #1748), the device record (timing, `r16`, `subnormals` from a codes 0..3 readback).
**Acceptance tests:** 1. Given the host GLES context under `MESA_GLES_VERSION_OVERRIDE=3.0` (`render/tests/gles_context.h`, no `GL_EXT_texture_norm16`), When a 10-bit 4:2:0 limited-range BT.2020 PQ `Picture` whose luma plane is a ramp of every code 0..1023 is set, Then `set_frame()` succeeds, the planes are `R16F`, and a readback of the rendered ramp recovers every code exactly. 2. Given the same context and a 12-bit `Picture`, When it is set, Then `set_frame()` returns without uploading and `last_error()` is `RND-0001` with the reason `12-bit planes need a sampleable r16 format`. 3. Given the un-overridden host ES 3.2 context, When the same 10-bit picture is set, Then the planes are `R16` UNORM as before; the test fails if that context lacks `GL_EXT_texture_norm16`, so the success path stays proven in CI. 4. Given `ovt doctor --format json`, When run on both contexts, Then `gpu.r16_unorm` is `true` on ES 3.2 and `false` under the 3.0 override. 5. Given any available Android device of chapter 14 §14.9.2 (the fallback forced by the test-only switch, `OVT_RENDER_FORCE_NO_R16=1` on hosts and on Android the debug-only JNI hook that forces the same condition (#1748), since the devices at hand have `GL_EXT_texture_norm16`) and a 4K 10-bit stream, When the fallback path uploads it, Then the per-frame upload time, the device and `subnormals yes|no` (codes 0 to 3 of the forced-fallback ramp read back exactly) are recorded in `docs/acceptance/wi/WI-A.411.md`; a device that flushes the subnormal codes 1 to 3 is a `spec-question`; a result over the `pixel-tablet` first-frame budget of §14.9.3 is a `spec-question`, not a silent exception (`[needs-android]`).
**Size:** S.
**Notes / pitfalls:** half floats keep 11 significant bits relative to the value, and a constant scale does not change that: at `/65535` every code below 2048 has its own exact half float (`round(h × 65535) == c` for every c < 2048, checked for every code), which is why 9- to 11-bit works and 12-bit is refused (downshifting to 10 bits with a warning was the alternative, rejected for changing sample values). `R16F` is core and filterable in GLES 3.0; `R32F` would need `OES_texture_float_linear`. Subnormals: codes 1 to 3 at `/65535` are below 2^-14; the CPU conversion and Mesa keep them, older Mali and Adreno drivers may flush them to zero when sampling (invisible in a picture, limited-range black is 64, but wrong in a pixel-value or label readout), hence the `subnormals` line in the device record. Filtering: fp16 interpolation can be off by about a quarter of a 10-bit code, `R16` UNORM by about 1/64; both are sub-LSB and hidden by the display dither. The WI-A.401b host case asserts the exact `RND-0001` reason on the 3.0 override until this lands (`SPEC-ASSUMPTION(#1736)` there), and flips to success in this WI's PR. Render code: Opus implementer.

### Glossary additions (chapter 10)

Every term this chapter uses is defined in chapter 2 (Glossary). The entries below add chapter-specific detail that chapter 2 does not carry; entries that merely repeated chapter 2 were removed.

- **`color-management-v1`** — Wayland protocol (wayland-protocols ≥ 1.41) by which clients describe their surfaces' colour and query output capabilities.
- **Waveform / vectorscope / CIE xy plot** — scopes showing luminance vs horizontal position, chroma distribution (Cb/Cr), and chromaticity distribution respectively.
