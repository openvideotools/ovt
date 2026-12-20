// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The normalisation pipeline without zimg (chapter 9 §9.2.4 steps 1, 4 and 8; WI-3.301): crop, bit-depth
// promotion and frame pairing, producing ovt_MetricPlanes pairs in the CodeValue domain for inputs of equal
// geometry. Scaling, chroma upsampling, range and colour conversion are WI-3.302 (zimg); a pair that needs one of
// them is refused here with OVT_E_UNSUPPORTED. Internal header of the metrics module (not installed).
//
// SPEC-ASSUMPTION(#1125): frame-rate "differs" at exactly 0.1 %, the match_timestamps tolerance and odd chroma
// crop origins; the answers are in the comments of frame_pairing.cpp and crop.cpp.

#ifndef OVT_SRC_METRICS_NORMALIZE_PIPELINE_H
#define OVT_SRC_METRICS_NORMALIZE_PIPELINE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "metrics/host/metric_job.h"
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
// chroma starts at floor(x0 / sub) and ends at ceil((x0 + w) / sub). OVT_E_INVALID_ARG when the window is empty or
// leaves the picture.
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

struct NormalizeConfig {
  bool honour_container_crop = true;
  std::optional<Rect> ref_crop, dist_crop;
  BitDepthRule bit_depth_rule = BitDepthRule::PromoteLower;
  uint8_t fixed_depth = 10;
  std::string chroma_upsample = "auto";  // "auto" | "always" | "never"
  PairingConfig pairing;
};

// Reads a *resolved* NormalizationConfig (resolve_normalization_config()). OVT_E_INVALID_ARG for a malformed one.
[[nodiscard]] Result<NormalizeConfig> normalize_config_from_json(const nlohmann::json& resolved);

class NormalizationPipeline {
 public:
  // Fixes the geometry from the first picture of each stream and checks that the pair can be compared without
  // zimg: equal cropped luma size (else OVT_E_UNSUPPORTED, scale is WI-3.302) and equal chroma format (else
  // OVT_E_UNSUPPORTED with "VQ-NORM-0003"; `chroma_upsample.enabled = always` needs zimg too).
  [[nodiscard]] static Result<NormalizationPipeline> create(const NormalizeConfig& cfg, const PictureView& ref_first,
                                                            const PictureView& dist_first);

  // Steps 1 and 4 for one pair. Every picture of a stream must have the geometry of its first picture.
  [[nodiscard]] Result<void> normalize_pair(const PictureView& ref, const PictureView& dist, NormalizedFrame& ref_out,
                                            NormalizedFrame& dist_out) const;

  [[nodiscard]] const NormalizeConfig& config() const noexcept { return cfg_; }
  [[nodiscard]] const BitDepthTargets& depths() const noexcept { return depths_; }

  // The `applied.{ref,dist}` descriptions of §9.2.4 (what was actually done to each stream); `fps` entries are
  // added by record_frame_rates() once pairing is planned. Keys are in sorted order (nlohmann::json default).
  [[nodiscard]] nlohmann::json applied() const;
  void record_frame_rates(const PairingPlan& plan);

 private:
  NormalizationPipeline() = default;
  [[nodiscard]] Result<void> normalize_one(const PictureView& in, const std::optional<Rect>& user_crop, uint8_t target,
                                           const PictureView& first, NormalizedFrame& out) const;

  NormalizeConfig cfg_;
  BitDepthTargets depths_;
  PictureView ref_first_, dist_first_;  // the cropped geometry; data pointers unused
  Rect ref_window_, dist_window_;       // the final luma windows in coded coordinates, for `applied`
  uint8_t ref_in_depth_ = 8, dist_in_depth_ = 8;
  double ref_fps_ = 0.0, dist_fps_ = 0.0;
};

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_NORMALIZE_PIPELINE_H
