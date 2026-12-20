// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The normalisation pipeline without zimg (chapter 9 §9.2.4 steps 1, 4, 8; WI-3.301): configuration, geometry
// checks, per-pair crop + bit-depth, and the `applied` description of what was done to each stream.

#include "metrics/normalize/pipeline.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

namespace ovt::metrics {

namespace {

using Json = nlohmann::json;

// The luma window a successful crop_picture() selected, in coded coordinates (for `applied.crop`).
Rect window_of(const PictureView& coded, bool honour, const std::optional<Rect>& user) {
  Rect r;
  r.x = honour ? static_cast<int>(coded.crop_left) : 0;
  r.y = honour ? static_cast<int>(coded.crop_top) : 0;
  r.w = static_cast<int>(coded.width) - (honour ? static_cast<int>(coded.crop_left + coded.crop_right) : 0);
  r.h = static_cast<int>(coded.height) - (honour ? static_cast<int>(coded.crop_top + coded.crop_bottom) : 0);
  if (user.has_value()) {
    r.x += user->x;
    r.y += user->y;
    r.w = user->w;
    r.h = user->h;
  }
  return r;
}

uint32_t bytes_for(uint8_t depth) noexcept {
  return depth > 8 ? 2U : 1U;
}

std::optional<Rect> rect_from(const Json& j) {
  if (!j.is_object()) {
    return std::nullopt;
  }
  return Rect{j.value("x", 0), j.value("y", 0), j.value("w", 0), j.value("h", 0)};
}

Json stream_json(const PictureView& cropped, const Rect& window, uint8_t in_depth, uint8_t out_depth, double fps) {
  Json j;
  j["bit_depth"] = out_depth;
  j["bit_depth_source"] = in_depth;
  j["chroma_format"] = cropped.chroma_format;
  j["crop"] = Json{{"h", window.h}, {"w", window.w}, {"x", window.x}, {"y", window.y}};
  j["height"] = cropped.height;
  j["width"] = cropped.width;
  j["range"] = cropped.color.full_range != 0 ? "full" : "limited";
  j["matrix"] = cropped.color.matrix;
  j["primaries"] = cropped.color.primaries;
  j["transfer"] = cropped.color.transfer;
  if (fps > 0.0) {
    j["fps"] = fps;
  }
  return j;
}

}  // namespace

Result<NormalizeConfig> normalize_config_from_json(const Json& resolved) {
  if (!resolved.is_object()) {
    return Result<NormalizeConfig>::error(OVT_E_INVALID_ARG, "normalization config: not an object");
  }
  try {
    NormalizeConfig c;
    const Json crop = resolved.value("crop", Json::object());
    c.honour_container_crop = crop.value("honour_container_crop", true);
    if (crop.contains("ref")) {
      c.ref_crop = rect_from(crop["ref"]);
    }
    if (crop.contains("dist")) {
      c.dist_crop = rect_from(crop["dist"]);
    }
    const Json bd = resolved.value("bit_depth", Json::object());
    const std::string rule = bd.value("rule", std::string("promote_lower"));
    c.bit_depth_rule = rule == "fixed" ? BitDepthRule::Fixed : BitDepthRule::PromoteLower;
    c.fixed_depth = static_cast<uint8_t>(bd.value("fixed_depth", 10));
    c.chroma_upsample = resolved.value("chroma_upsample", Json::object()).value("enabled", std::string("auto"));
    const Json fr = resolved.value("frame_rate", Json::object());
    const std::string policy = fr.value("policy", std::string("match_timestamps"));
    c.pairing.policy = policy == "refuse"                  ? FrameRatePolicy::Refuse
                       : policy == "resample_to_reference" ? FrameRatePolicy::ResampleToReference
                                                           : FrameRatePolicy::MatchTimestamps;
    c.pairing.epsilon_seconds = fr.value("epsilon_seconds", 0.0005);
    c.pairing.offset_frames = resolved.value("temporal", Json::object()).value("offset_frames", 0);
    return Result<NormalizeConfig>::ok(std::move(c));
  } catch (const Json::exception& e) {
    return Result<NormalizeConfig>::error(OVT_E_INVALID_ARG, std::string("normalization config: ") + e.what());
  }
}

Result<NormalizationPipeline> NormalizationPipeline::create(const NormalizeConfig& cfg, const PictureView& ref_first,
                                                            const PictureView& dist_first) {
  using R = Result<NormalizationPipeline>;
  auto ref_c = crop_picture(ref_first, cfg.honour_container_crop, cfg.ref_crop);
  if (!ref_c) {
    return R::error(ref_c.status(), "reference: " + ref_c.message());
  }
  auto dist_c = crop_picture(dist_first, cfg.honour_container_crop, cfg.dist_crop);
  if (!dist_c) {
    return R::error(dist_c.status(), "distorted: " + dist_c.message());
  }
  const PictureView& r = ref_c.value();
  const PictureView& d = dist_c.value();
  if (r.chroma_format != d.chroma_format) {
    return R::error(OVT_E_UNSUPPORTED, "VQ-NORM-0003: chroma formats differ (" + std::to_string(r.chroma_format) +
                                           " vs " + std::to_string(d.chroma_format) +
                                           "); set chroma_upsample.enabled = always to compare in 4:4:4");
  }
  if (cfg.chroma_upsample == "always") {
    return R::error(OVT_E_UNSUPPORTED, "chroma_upsample.enabled = always needs the zimg stage (WI-3.302)");
  }
  if (r.width != d.width || r.height != d.height) {
    return R::error(OVT_E_UNSUPPORTED, "cropped sizes differ (" + std::to_string(r.width) + "x" +
                                           std::to_string(r.height) + " vs " + std::to_string(d.width) + "x" +
                                           std::to_string(d.height) + "); scaling needs the zimg stage (WI-3.302)");
  }
  auto depths = resolve_bit_depth(cfg.bit_depth_rule, cfg.fixed_depth, r.bit_depth, d.bit_depth);
  if (!depths) {
    return R::error(depths.status(), depths.message());
  }
  NormalizationPipeline p;
  p.cfg_ = cfg;
  p.depths_ = depths.value();
  p.ref_first_ = r;
  p.dist_first_ = d;
  p.ref_window_ = window_of(ref_first, cfg.honour_container_crop, cfg.ref_crop);
  p.dist_window_ = window_of(dist_first, cfg.honour_container_crop, cfg.dist_crop);
  p.ref_in_depth_ = r.bit_depth;
  p.dist_in_depth_ = d.bit_depth;
  return R::ok(std::move(p));
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index): the C
// ABI struct has plain arrays; p < 3.
Result<void> NormalizationPipeline::normalize_one(const PictureView& in, const std::optional<Rect>& user_crop,
                                                  uint8_t target, const PictureView& first,
                                                  NormalizedFrame& out) const {
  auto cropped = crop_picture(in, cfg_.honour_container_crop, user_crop);
  if (!cropped) {
    return Result<void>::error(cropped.status(), cropped.message());
  }
  const PictureView& v = cropped.value();
  if (v.width != first.width || v.height != first.height || v.chroma_format != first.chroma_format ||
      v.bit_depth != first.bit_depth) {
    return Result<void>::error(OVT_E_INVALID_ARG, "normalize: picture geometry changed mid-stream");
  }
  const uint32_t dst_bytes = bytes_for(target);
  ovt_MetricPlanes mp{};
  mp.struct_size = sizeof(ovt_MetricPlanes);
  mp.planes = v.planes();
  mp.bit_depth = target;
  mp.sample_bytes = static_cast<uint8_t>(dst_bytes);
  mp.sample_format = OVT_METRIC_SAMPLE_UINT;
  mp.domain = OVT_METRIC_DOMAIN_CODE_VALUE;
  mp.color = v.color;
  mp.color.bit_depth = target;
  mp.display_peak_nits = 0.0;
  const bool same = v.bit_depth == target && v.sample_bytes == dst_bytes;
  for (uint8_t p = 0; p < v.planes(); ++p) {
    mp.width[p] = v.plane_w.at(p);
    mp.height[p] = v.plane_h.at(p);
    if (same) {
      out.storage_.at(p).clear();
      mp.data[p] = v.data.at(p);
      mp.stride_bytes[p] = static_cast<int32_t>(v.stride.at(p));
      continue;
    }
    const size_t row = static_cast<size_t>(v.plane_w.at(p)) * dst_bytes;
    out.storage_.at(p).assign(row * v.plane_h.at(p), 0);
    PlaneConvert c;
    c.src = v.data.at(p);
    c.src_stride = v.stride.at(p);
    c.src_bytes = v.sample_bytes;
    c.src_depth = v.bit_depth;
    c.dst = out.storage_.at(p).data();
    c.dst_stride = static_cast<ptrdiff_t>(row);
    c.dst_bytes = dst_bytes;
    c.dst_depth = target;
    c.width = v.plane_w.at(p);
    c.height = v.plane_h.at(p);
    convert_bit_depth(c);
    mp.data[p] = out.storage_.at(p).data();
    mp.stride_bytes[p] = static_cast<int32_t>(row);
  }
  out.planes_ = mp;
  return Result<void>::ok();
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index)

Result<void> NormalizationPipeline::normalize_pair(const PictureView& ref, const PictureView& dist,
                                                   NormalizedFrame& ref_out, NormalizedFrame& dist_out) const {
  auto st = normalize_one(ref, cfg_.ref_crop, depths_.ref, ref_first_, ref_out);
  if (!st) {
    return st;
  }
  return normalize_one(dist, cfg_.dist_crop, depths_.dist, dist_first_, dist_out);
}

Json NormalizationPipeline::applied() const {
  Json j;
  j["ref"] = stream_json(ref_first_, ref_window_, ref_in_depth_, depths_.ref, ref_fps_);
  j["dist"] = stream_json(dist_first_, dist_window_, dist_in_depth_, depths_.dist, dist_fps_);
  return j;
}

void NormalizationPipeline::record_frame_rates(const PairingPlan& plan) {
  ref_fps_ = plan.ref_fps;
  dist_fps_ = plan.dist_fps;
}

}  // namespace ovt::metrics
