// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The normalisation pipeline (chapter 9 §9.2.4 steps 1-6 and 8; WI-3.301, WI-3.302): crop, scale (zimg or the own
// `area` filter), chroma up-sampling, bit-depth promotion, range and colour conversion (zimg) and frame pairing,
// producing ovt_MetricPlanes pairs in the CodeValue domain, and the working-domain step 7 (WI-3.303, domain.h):
// LinearLight, PU21 and ICtCp float planes from a separate 4:4:4 plan.
// Internal header of the metrics module (not installed).
//
// Crop origins, the frame-rate comparison and the match_timestamps tolerance follow §9.3.4 and WI-3.301 (#1125).

#ifndef OVT_SRC_METRICS_NORMALIZE_PIPELINE_H
#define OVT_SRC_METRICS_NORMALIZE_PIPELINE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "metrics/host/metric_job.h"
#include "metrics/normalize/domain.h"
#include "metrics/normalize/zimg_convert.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics {

// ---- A decoded picture as the pipeline reads it -------------------------------------------------------------

// Planar view of one decoded picture. `plane_w/plane_h` are the sample sizes of each plane of the *current*
// window: the coded picture for a view made by picture_view(), the cropped window after crop_picture().
struct PictureView {
  std::array<const uint8_t*, 3> data{};
  std::array<ptrdiff_t, 3> stride{};
  std::array<uint32_t, 3> plane_w{};
  std::array<uint32_t, 3> plane_h{};
  uint32_t width = 0, height = 0;                                         // luma size of the current window
  uint32_t crop_left = 0, crop_top = 0, crop_right = 0, crop_bottom = 0;  // container window; zero once cropped
  uint8_t chroma_format = 1;                                              // 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4
  uint8_t bit_depth = 8;
  uint8_t sample_bytes = 1;
  ovt_ColorDescription color{};

  [[nodiscard]] uint8_t planes() const noexcept { return chroma_format == 0 ? 1 : 3; }
};

// The view of a decoder frame. OVT_E_INVALID_ARG for a bad frame; OVT_E_UNSUPPORTED for semi-planar frames (the
// decode module de-interleaves them before metrics see them).
[[nodiscard]] Result<PictureView> picture_view(const ovt_PlaybackFrame& frame);

// ---- Step 1: crop -------------------------------------------------------------------------------------------

// Applies the container crop (when `honour_container`, from the view's crop_* fields) and then `user` (luma
// samples, relative to the container-cropped picture). Pointer arithmetic only, no copy. The luma window is exact;
// chroma starts at floor(x0 / sub) and is ceil(w / sub) x ceil(h / sub) samples (Spec rc123 (#1375)), so equal
// luma windows give equal chroma planes. OVT_E_INVALID_ARG when the window is empty or leaves the picture.
[[nodiscard]] Result<PictureView> crop_picture(const PictureView& in, bool honour_container,
                                               const std::optional<Rect>& user);

// ---- Step 4: bit depth --------------------------------------------------------------------------------------

enum class BitDepthRule : uint8_t { PromoteLower, Fixed };

struct BitDepthTargets {
  uint8_t ref = 8, dist = 8;
};

// promote_lower: both streams to max(ref, dist); fixed: both to `fixed_depth`.
[[nodiscard]] Result<BitDepthTargets> resolve_bit_depth(BitDepthRule rule, uint8_t fixed_depth, uint8_t ref_depth,
                                                        uint8_t dist_depth);

// Converts the samples of one plane: dst = clamp(shift(src)), where a depth increase is a left shift by the
// difference and a decrease a right shift with rounding (v + half) >> k clamped to the destination peak. Strides
// are row pitches in bytes; sample sizes are 1 or 2 bytes (little-endian uint16). The scalar reference and the
// Highway kernel are bit-identical; `use_simd` selects between them (tests run both).
struct PlaneConvert {
  const uint8_t* src = nullptr;
  ptrdiff_t src_stride = 0;
  uint32_t src_bytes = 1;
  uint8_t src_depth = 8;
  uint8_t* dst = nullptr;
  ptrdiff_t dst_stride = 0;
  uint32_t dst_bytes = 1;
  uint8_t dst_depth = 8;
  uint32_t width = 0, height = 0;
};
void convert_bit_depth(const PlaneConvert& c, bool use_simd = true) noexcept;
void convert_bit_depth_scalar(const PlaneConvert& c) noexcept;
void convert_bit_depth_hwy(const PlaneConvert& c) noexcept;

// ---- Normalised output --------------------------------------------------------------------------------------

// One picture in the CodeValue domain. `planes` points either into the source picture (no conversion needed) or
// into `storage`; it is valid while the source picture and this object are alive. Move-only: the plane pointers
// of a moved object follow the storage vectors, which move with it.
class NormalizedFrame {
 public:
  NormalizedFrame() = default;
  NormalizedFrame(const NormalizedFrame&) = delete;
  NormalizedFrame& operator=(const NormalizedFrame&) = delete;
  NormalizedFrame(NormalizedFrame&&) noexcept = default;
  NormalizedFrame& operator=(NormalizedFrame&&) noexcept = default;
  ~NormalizedFrame() = default;
  [[nodiscard]] const ovt_MetricPlanes& planes() const noexcept { return planes_; }

 private:
  friend class NormalizationPipeline;
  ovt_MetricPlanes planes_{};
  std::array<std::vector<uint8_t>, 3> storage_;
  // Intermediate pictures of the promotion, scale (area) and zimg stages, and zimg's temporary buffer; reused across
  // frames.
  std::array<std::vector<uint8_t>, 3> promoted_;  // step 4 output when the stream is promoted
  std::array<std::vector<uint8_t>, 3> area_;
  std::array<std::vector<uint8_t>, 3> zimg_;     // zimg output, 64-byte aligned inside the vector
  std::array<std::vector<uint8_t>, 3> zimg_in_;  // aligned copy of a zimg input that is not 64-byte aligned
  std::array<std::vector<float>, 3> domain_;     // step 7 output (LinearLight, PU21, ICtCp)
  ZimgScratch tmp_;
};

// ---- Step 8: frame pairing ----------------------------------------------------------------------------------

enum class FrameRatePolicy : uint8_t { Refuse, ResampleToReference, MatchTimestamps };

struct PairingConfig {
  FrameRatePolicy policy = FrameRatePolicy::MatchTimestamps;
  double epsilon_seconds = 0.0005;
  int offset_frames = 0;  // dist frame i <-> ref frame i + offset_frames (D9)
};

// Display-order presentation times of one stream, in seconds.
struct StreamTiming {
  std::vector<double> pts_seconds;
};

struct PairingPlan {
  std::vector<std::pair<uint32_t, uint32_t>> pairs;  // (ref display index, dist display index), ascending in ref
  double ref_fps = 0.0, dist_fps = 0.0;
  bool rates_differ = false;
  uint32_t duplicated_dist_frames = 0;  // resample_to_reference: dist frames used more than once
  bool frame_count_mismatch = false;    // ref_frames != dist_frames + offset (VQ-ALIGN-0003)
  uint32_t ref_frames = 0, dist_frames = 0, skipped_ref_frames = 0, skipped_dist_frames = 0;
};

// Frame rate from the median of the pts deltas (not the container's nominal rate); 0 when fewer than two frames.
[[nodiscard]] double median_frame_rate(const StreamTiming& t);

// Pairs frames by display index, or by time when the rates differ (§9.3.3, §9.3.4). OVT_E_UNSUPPORTED with a
// message starting "VQ-FPS-0001" when the rates differ and the policy is `refuse`.
[[nodiscard]] Result<PairingPlan> plan_frame_pairs(const StreamTiming& ref, const StreamTiming& dist,
                                                   const PairingConfig& cfg);

// Copies the counts of `plan` into the report fields ref_frames, dist_frames, paired_frames, skipped_*.
void fill_alignment_counts(const PairingPlan& plan, AlignmentReport& report) noexcept;

// ---- The pipeline -------------------------------------------------------------------------------------------

enum class ScaleKernel : uint8_t { Bicubic, Lanczos, Area };
enum class RangeTarget : uint8_t { Reference, Limited, Full };

// Defaults of §9.2.4 `colour.assume_unknown_as`: used for a stream that signals 2 (unspecified).
struct AssumedColour {
  uint8_t primaries = 1, transfer = 1, matrix = 1;
  bool full_range = false;
};

struct NormalizeConfig {
  bool honour_container_crop = true;
  std::optional<Rect> ref_crop, dist_crop;
  // spatial alignment result (§9.3.2, WI-3.305): the distorted picture is offset by (shift_x, shift_y) and both streams
  // shrink to the common area, composed with the crop rectangles above when the pipeline is created.
  int shift_x = 0, shift_y = 0;
  // scale (§9.2.4 step 2)
  ScaleKernel scale_kernel = ScaleKernel::Bicubic;
  double bicubic_b = 0.3333333333, bicubic_c = 0.3333333333;
  int lanczos_taps = 3;
  bool chroma_scale_bilinear = false;  // scale.chroma_kernel == "bilinear"; "same" otherwise
  // chroma_upsample (step 3). `chroma_upsample` is "auto" | "always" | "never". "auto" up-samples the CodeValue output
  // nothing (a subsampling mismatch is refused with VQ-NORM-0003 unless it is "always" or no CodeValue output is
  // requested) and brings the RGB-like domains to 4:4:4; "never" refuses an RGB-like domain on subsampled input.
  std::string chroma_upsample = "auto";
  ResizeFilter chroma_upsample_kernel = ResizeFilter::Bicubic;
  uint8_t chroma_upsample_siting = 0;  // 0 from_stream, 1 left, 2 center, 3 top_left
  BitDepthRule bit_depth_rule = BitDepthRule::PromoteLower;
  uint8_t fixed_depth = 10;
  // range (step 5) and colour (step 6)
  RangeTarget range = RangeTarget::Reference;
  bool colour_explicit = false;  // colour.target == "explicit": both streams go to the codes below
  uint8_t colour_primaries = 1, colour_transfer = 1, colour_matrix = 1;
  DitherKind dither = DitherKind::ErrorDiffusion;
  AssumedColour assume_unknown;
  PairingConfig pairing;
  // Working domains requested by the job's metrics: bit (1 << OVT_METRIC_DOMAIN_*) per domain.
  uint32_t domains = 1U << OVT_METRIC_DOMAIN_CODE_VALUE;
  DisplayModelConfig display_model;
  // The user's config text sets colour.assume_unknown_as.transfer (config_sets_assumed_transfer(); VQ-HDR-0001).
  bool assumed_transfer_explicit = false;
};

// Reads a *resolved* NormalizationConfig (resolve_normalization_config()). OVT_E_INVALID_ARG for a malformed one.
[[nodiscard]] Result<NormalizeConfig> normalize_config_from_json(const nlohmann::json& resolved);

// What one stream goes through after the crop.
struct StreamPlan {
  bool area = false;    // own box filter first
  uint32_t area_w = 0;  // its output size
  uint32_t area_h = 0;
  std::shared_ptr<const ZimgGraph> graph;  // resize / chroma / range / colour, null when none is needed
  PictureView out;                         // geometry and colour after the plan (data pointers unused)
};

class NormalizationPipeline {
 public:
  // Fixes the geometry from the first picture of each stream and plans the conversions: the distorted picture is
  // scaled to the cropped reference size, and both streams are brought to the reference's chroma format, range and
  // colour description (the reference only when `chroma_upsample.enabled = always`, `range` is forced or
  // `colour.target = explicit`). OVT_E_UNSUPPORTED with "VQ-NORM-0003" when the chroma formats differ and
  // `chroma_upsample.enabled != always`; OVT_E_UNSUPPORTED when zimg cannot build a conversion.
  [[nodiscard]] static Result<NormalizationPipeline> create(const NormalizeConfig& cfg, const PictureView& ref_first,
                                                            const PictureView& dist_first);

  // Steps 1-7 for one pair in `domain` (one of the requested domains). Every picture of a stream must have the
  // geometry of its first picture. CodeValue output is integer at the stream's subsampling; LinearLight, PU21 and
  // ICtCp output is three float32 4:4:4 planes with display_peak_nits set; ModelRGB output is BT.709 R'G'B' codes
  // 0..255 as float32 (§9.2.5 g).
  [[nodiscard]] Result<void> normalize_pair(const PictureView& ref, const PictureView& dist, NormalizedFrame& ref_out,
                                            NormalizedFrame& dist_out,
                                            uint8_t domain = OVT_METRIC_DOMAIN_CODE_VALUE) const;

  [[nodiscard]] const NormalizeConfig& config() const noexcept { return cfg_; }
  [[nodiscard]] const BitDepthTargets& depths() const noexcept { return depths_; }
  // The display model resolved for the RGB-like domains (bt1886_100 defaults when none is requested).
  [[nodiscard]] const DisplayModel& display_model() const noexcept { return model_; }
  // Each input's first picture after the container crop, as the pipeline saw it (geometry and colour).
  [[nodiscard]] const PictureView& ref_input() const noexcept { return ref_first_; }
  [[nodiscard]] const PictureView& dist_input() const noexcept { return dist_first_; }

  // The `applied.{ref,dist}` descriptions of §9.2.4 (what was actually done to each stream); `fps` entries are
  // added by record_frame_rates() once pairing is planned. Keys are in sorted order (nlohmann::json default).
  // With an RGB-like domain it also has `chroma_upsample` ({applied, ref_from, dist_from, to}: chroma formats before
  // and after step 3 of the RGB plan).
  [[nodiscard]] nlohmann::json applied() const;
  // Writes the resolved display model (preset, peak_nits, black_nits, hlg_system_gamma, clip_to_peak) into the
  // `display_model` object of a resolved NormalizationConfig, the form MetricsResult.normalization echoes (§9.2.5,
  // #1314). Leaves it untouched when no RGB-like domain is requested.
  void echo_display_model(nlohmann::json& normalization) const;
  void record_frame_rates(const PairingPlan& plan);
  // The transfer (H.273) the reference is decoded with: what its first picture signalled, or the
  // colour.assume_unknown_as value when it signalled none (VQ-HDR-0005, WI-4.311).
  [[nodiscard]] uint8_t reference_transfer() const noexcept { return ref_transfer_; }

  // Diagnostics of the set-up (VQ-NORM-0001 for a stream whose colour description was unspecified, VQ-NORM-0002 for
  // an area upscale, VQ-HDR-0003 for a preset whose EOTF family differs from the stream's).
  [[nodiscard]] const std::vector<NormalizationNote>& notes() const noexcept { return notes_; }
  // Number of zimg graphs built so far (one per distinct conversion, reused for every frame).
  [[nodiscard]] size_t zimg_graphs_built() const noexcept { return cache_->builds(); }

 private:
  NormalizationPipeline() = default;
  [[nodiscard]] Result<void> normalize_one(const PictureView& in, const std::optional<Rect>& user_crop, uint8_t target,
                                           const PictureView& first, const StreamPlan& plan,
                                           NormalizedFrame& out) const;
  [[nodiscard]] Result<void> to_domain(uint8_t domain, NormalizedFrame& out) const;

  NormalizeConfig cfg_;
  BitDepthTargets depths_;
  PictureView ref_first_, dist_first_;  // the cropped geometry; data pointers unused
  StreamPlan ref_plan_, dist_plan_;
  StreamPlan ref_rgb_plan_, dist_rgb_plan_;  // the 4:4:4 plan of the RGB-like domains (step 7)
  DisplayModel model_;
  std::shared_ptr<ZimgGraphCache> cache_ = std::make_shared<ZimgGraphCache>();
  std::vector<NormalizationNote> notes_;
  std::string scale_kernel_ = "bicubic";  // the kernel actually used for the distorted scale
  std::string scale_note_;                // "area requested, upscale → bicubic" when it fell back
  Rect ref_window_, dist_window_;         // the final luma windows in coded coordinates, for `applied`
  bool chroma_siting_mismatch_ = false;   // a spatial shift the chroma planes could not follow (§9.3.2)
  uint8_t ref_in_depth_ = 8, dist_in_depth_ = 8;
  uint8_t ref_transfer_ = 2;
  double ref_fps_ = 0.0, dist_fps_ = 0.0;
};

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_NORMALIZE_PIPELINE_H
