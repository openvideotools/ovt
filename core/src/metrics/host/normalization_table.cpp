// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The structured NormalizationConfig of a MetricsResult (see normalization_table.h).

#include "metrics/host/normalization_table.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "metrics/normalize/zimg_convert.h"
#include "ovt/color.h"

namespace ovt::metrics {

namespace {

using nlohmann::json;
using ovt::fb::AlignmentMode;
using ovt::fb::BitDepthPolicy;
using ovt::fb::ScaleFilter;
using ovt::fb::WorkingDomain;

// The 44-byte little-endian ovt_ColorDescription image (§0.5.6, D4) the schema stores.
std::vector<uint8_t> color_image(ovt_ColorDescription c) {
  static_assert(sizeof(ovt_ColorDescription) == 44, "the §0.5.6 layout");
  static_assert(std::endian::native == std::endian::little, "the image is the little-endian struct");
  c.struct_size = sizeof(ovt_ColorDescription);
  std::vector<uint8_t> out(sizeof c);
  std::memcpy(out.data(), &c, sizeof c);
  return out;
}

const json& at(const json& j, const char* key) {
  static const json kNull;
  const auto it = j.find(key);
  return it == j.end() ? kNull : *it;
}

template <typename T>
T num(const json& j, const char* key, T fallback) {
  const json& v = at(j, key);
  return v.is_number() ? v.get<T>() : fallback;
}

std::string str(const json& j, const char* key, const char* fallback) {
  const json& v = at(j, key);
  return v.is_string() ? v.get<std::string>() : fallback;
}

std::unique_ptr<ovt::fb::Rect> rect_of(const json& r) {
  if (!r.is_object()) {
    return nullptr;
  }
  return std::make_unique<ovt::fb::Rect>(num(r, "x", 0), num(r, "y", 0), num(r, "w", 0), num(r, "h", 0));
}

// The kernel the pipeline applied (#1435 point 1): `area` on an upscale falls back to bicubic (§9.2.4).
std::string applied_kernel(const json& resolved) {
  const json& applied = at(at(resolved, "applied"), "scale");
  return applied.is_object() ? str(applied, "kernel", "bicubic") : str(at(resolved, "scale"), "kernel", "bicubic");
}

// SPEC-ASSUMPTION(#1435) interim: an applied area kernel and bit_depth.rule "fixed" at 8, 10 or 12 bits have no
// ScaleFilter / BitDepthPolicy value yet. Any value would tell a reader something false, so such a job leaves the
// whole table unset and MetricsResult.normalization is the only description.
bool representable(const json& resolved) {
  if (applied_kernel(resolved) == "area") {
    return false;
  }
  const json& bit_depth = at(resolved, "bit_depth");
  return str(bit_depth, "rule", "promote_lower") != "fixed" || num(bit_depth, "fixed_depth", 10) == 16;
}

ScaleFilter scale_filter(const std::string& kernel) {
  return kernel == "lanczos" ? ScaleFilter::Lanczos : ScaleFilter::Bicubic;
}

BitDepthPolicy bit_depth_policy(const json& bit_depth, const json& applied) {
  // promote_lower raises the shallower stream to the deeper one's depth; fixed reaches here only at 16 bits.
  if (str(bit_depth, "rule", "promote_lower") == "fixed") {
    return BitDepthPolicy::PromoteTo16;
  }
  const int ref = num(at(applied, "ref"), "bit_depth_source", 0);
  const int dist = num(at(applied, "dist"), "bit_depth_source", 0);
  return dist > ref ? BitDepthPolicy::PromoteToDistorted : BitDepthPolicy::PromoteToReference;
}

uint8_t chroma_siting(const std::string& siting, const NormalizationPipeline* pipeline) {
  if (siting == "left") {
    return 1;
  }
  if (siting == "center") {
    return 2;
  }
  if (siting == "top_left") {
    return 3;
  }
  return pipeline != nullptr ? pipeline->ref_input().color.chroma_siting : 0;  // from_stream
}

bool rgb_like(WorkingDomain d) {
  return d != WorkingDomain::CodeValue;
}

void fill_output(ovt::fb::NormalizationConfigT& t, const json& applied, WorkingDomain domain) {
  const json& ref = at(applied, "ref");
  t.crop_reference = rect_of(at(ref, "crop"));
  t.crop_distorted = rect_of(at(at(applied, "dist"), "crop"));
  const json& upsample = at(applied, "chroma_upsample");
  t.chroma_format_out = rgb_like(domain) && upsample.is_object() ? num<uint8_t>(upsample, "to", 3)
                                                                 : num<uint8_t>(ref, "chroma_format", 1);
  t.bit_depth_out = num<uint8_t>(ref, "bit_depth", 8);
  t.primaries_out = num<uint8_t>(ref, "primaries", 2);
  t.transfer_out = num<uint8_t>(ref, "transfer", 2);
  t.matrix_out = num<uint8_t>(ref, "matrix", 2);
  t.full_range_out = str(ref, "range", "limited") == "full" ? 1 : 0;
}

void fill_display(ovt::fb::NormalizationConfigT& t, const json& resolved, WorkingDomain domain) {
  const json& dm = at(resolved, "display_model");
  if (!rgb_like(domain) || !dm.is_object()) {
    return;  // the schema defaults: no absolute-light conversion
  }
  const auto peak = num(dm, "peak_nits", 100.0);
  const std::string preset = str(dm, "preset", "bt1886_100");
  t.peak_luminance_nits = static_cast<float>(peak);
  t.hlg_system_gamma = static_cast<float>(num(dm, "hlg_system_gamma", 1.2));
  if (preset.starts_with("hlg")) {
    t.hlg_display_peak_nits = static_cast<float>(peak);
  }
  if (preset.starts_with("bt1886")) {
    t.sdr_white_nits = static_cast<float>(peak);
  }
}

void fill_alignment(ovt::fb::NormalizationConfigT& t, const json& temporal, bool has_reference) {
  // SPEC-ASSUMPTION(#1435) point 3: the §9.3.3 signature search is the content search, AutoPsnrSearch.
  if (!has_reference) {
    return;  // NoAlignment
  }
  const bool fixed = str(temporal, "mode", "auto") == "fixed";
  t.alignment = fixed ? AlignmentMode::FixedOffset : AlignmentMode::AutoPsnrSearch;
  t.alignment_offset_frames = num(temporal, "offset_frames", 0);
  t.alignment_search_range = fixed ? 0 : num<uint16_t>(temporal, "search_frames", 30);
}

}  // namespace

std::unique_ptr<ovt::fb::NormalizationConfigT> normalization_table(const NormalizationTableInput& in) {
  static const json kEmpty = json::object();
  const json& resolved = in.resolved != nullptr ? *in.resolved : kEmpty;
  if (!representable(resolved)) {
    return nullptr;
  }
  auto t = std::make_unique<ovt::fb::NormalizationConfigT>();
  const json& applied = at(resolved, "applied");
  t->domain = in.domain;
  t->scale_filter = scale_filter(applied_kernel(resolved));
  t->scale_which = 0;  // scale.target is always "reference" (target 0,0 = reference size)
  fill_output(*t, applied, in.domain);
  t->chroma_siting = chroma_siting(str(at(resolved, "chroma_upsample"), "siting", "from_stream"), in.pipeline);
  t->bit_depth_policy = bit_depth_policy(at(resolved, "bit_depth"), applied);
  if (in.pipeline != nullptr) {
    t->reference_color = color_image(in.pipeline->ref_input().color);
    t->distorted_color = color_image(in.pipeline->dist_input().color);
  }
  fill_display(*t, resolved, in.domain);
  fill_alignment(*t, at(resolved, "temporal"), in.has_reference);
  // SPEC-ASSUMPTION(#1435) point 4: frame_range_end is inclusive, like SceneSegment.last_display_index.
  t->frame_range_start = in.frame_begin;
  t->frame_range_end = in.frame_end < 0 ? -1 : in.frame_end - 1;
  t->frame_step = static_cast<uint16_t>(std::min(in.subsample, int{std::numeric_limits<uint16_t>::max()}));
  t->dither = false;  // the schema: never for metrics
  t->zimg_version = zimg_version_string();
  const json options = json::parse(in.options_json, nullptr, false);
  t->engine_options_json = options.is_discarded() ? in.options_json : options.dump();  // sorted keys, no whitespace
  return t;
}

}  // namespace ovt::metrics
