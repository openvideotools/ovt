// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The normalisation pipeline (chapter 9 §9.2.4 steps 1-6, 8; WI-3.301, WI-3.302): configuration, geometry and
// colour planning, per-pair crop, scale, chroma, bit depth, range and colour, and the `applied` description of what
// was done to each stream.

#include "metrics/normalize/pipeline.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "metrics/normalize/resample_area.h"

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

// §9.3.2 step 2: composes the spatial shift into the crop rectangles. The user rectangle (or the container-cropped
// picture) of each stream is shrunk to the common area, the distorted one offset by (shift_x, shift_y). The chroma
// windows are whatever crop_picture() derives from the luma windows: each starts at floor(luma origin / sub) and is
// ceil(w / sub) x ceil(h / sub), so both streams get equal chroma planes and the chroma follows to the nearest whole
// chroma sample (a shift of 1 with an even origin leaves it in place, a shift of 3 moves it by one). Nothing is
// resampled (#1341): when a shift is not divisible by the subsampling, `applied.spatial.chroma_siting_mismatch` is set
// and the chroma metric values are approximate, up to half a chroma sample off. The common area is also trimmed at its
// right and bottom edge to a multiple of the chroma subsampling (at most one sample), because zimg refuses a
// subsampled picture whose size is not (an odd 4:2:0 width, error 1027).
// §9.3.2 step 3 (#1375, rc123): the trim to the chroma grid and the chroma window size.
void apply_spatial_shift(NormalizeConfig& cfg, const PictureView& ref_first, const PictureView& dist_first) {
  if (cfg.shift_x == 0 && cfg.shift_y == 0) {
    return;
  }
  auto sub_of = [](const PictureView& v) {
    return std::pair<int, int>{v.chroma_format == 3 || v.chroma_format == 0 ? 1 : 2, v.chroma_format == 1 ? 2 : 1};
  };
  const int sub_w = std::max(sub_of(ref_first).first, sub_of(dist_first).first);
  const int sub_h = std::max(sub_of(ref_first).second, sub_of(dist_first).second);
  auto compose = [&](const PictureView& first, const std::optional<Rect>& user, bool dist_side) {
    Rect base = user.value_or(Rect{0, 0, 0, 0});
    if (!user.has_value()) {
      const Rect w = window_of(first, cfg.honour_container_crop, std::nullopt);
      base = Rect{0, 0, w.w, w.h};
    }
    const int ax = std::abs(cfg.shift_x);
    const int ay = std::abs(cfg.shift_y);
    if (base.w - ax < sub_w || base.h - ay < sub_h) {  // leaves nothing: crop_picture reports it with the usual message
      return std::optional<Rect>(Rect{base.x, base.y, 0, 0});
    }
    const int ox = dist_side ? std::max(0, cfg.shift_x) : std::max(0, -cfg.shift_x);
    const int oy = dist_side ? std::max(0, cfg.shift_y) : std::max(0, -cfg.shift_y);
    const int w = (base.w - ax) / sub_w * sub_w;
    const int h = (base.h - ay) / sub_h * sub_h;
    return std::optional<Rect>(Rect{base.x + ox, base.y + oy, w, h});
  };
  cfg.ref_crop = compose(ref_first, cfg.ref_crop, false);
  cfg.dist_crop = compose(dist_first, cfg.dist_crop, true);
}

// True when the shift has a component the chroma planes cannot follow (not divisible by the subsampling).
bool shift_misses_chroma(const NormalizeConfig& cfg, uint8_t chroma_format) noexcept {
  if (chroma_format == 0 || (cfg.shift_x == 0 && cfg.shift_y == 0)) {
    return false;
  }
  const int sub_w = chroma_format == 3 ? 1 : 2;
  const int sub_h = chroma_format == 1 ? 2 : 1;
  return cfg.shift_x % sub_w != 0 || cfg.shift_y % sub_h != 0;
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
  // `cropped` is the geometry and colour after the plan; `window` is the crop in coded coordinates.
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

uint32_t sub_shift(uint8_t chroma_format, bool horizontal) noexcept {
  if (chroma_format == 1) {
    return 1U;
  }
  return (chroma_format == 2 && horizontal) ? 1U : 0U;
}

uint32_t plane_dim(uint32_t luma, uint8_t chroma_format, uint8_t plane, bool horizontal) noexcept {
  if (plane == 0) {
    return luma;
  }
  const uint32_t sh = sub_shift(chroma_format, horizontal);
  return (luma + (1U << sh) - 1U) >> sh;
}

// A stream that signals 2 (unspecified) is described by `colour.assume_unknown_as` (§9.2.4); H.273 matrix 0 is only
// valid for 4:4:4 (GBR), so it is unspecified for anything else. Returns true when a field was assumed.
bool resolve_unspecified(ovt_ColorDescription& c, uint8_t chroma_format, const AssumedColour& a) noexcept {
  bool assumed = false;
  if (c.primaries == 2) {
    c.primaries = a.primaries;
    assumed = true;
  }
  if (c.transfer == 2) {
    c.transfer = a.transfer;
    assumed = true;
  }
  if (c.matrix == 2 || (c.matrix == 0 && chroma_format != 3 && chroma_format != 0)) {
    c.matrix = a.matrix;
    assumed = true;
  }
  return assumed;
}

// Copies a plane into an aligned buffer with an aligned stride (zimg_stride of the row length).
const uint8_t* stage_aligned(const uint8_t* src, ptrdiff_t stride, size_t row_bytes, uint32_t rows,
                             std::vector<uint8_t>& buf) {
  const size_t row = zimg_stride(row_bytes);
  uint8_t* copy = zimg_alloc(buf, row * rows);
  for (uint32_t y = 0; y < rows; ++y) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): y < rows, inside both planes
    std::memcpy(copy + (y * row), src + (static_cast<ptrdiff_t>(y) * stride), row_bytes);
  }
  return copy;
}

// Fills zimg's source planes in zimg's order, staging any plane that is not 64-byte aligned.
void gather_sources(const PictureView& v, const std::array<uint8_t, 3>& order, uint32_t in_bytes,
                    std::array<std::vector<uint8_t>, 3>& staging, ConstPlanes& sp) {
  for (uint8_t i = 0; i < v.planes(); ++i) {
    const uint8_t p = order.at(i);
    const uint8_t* src = v.data.at(p);
    ptrdiff_t stride = v.stride.at(p);
    if (!zimg_aligned(src, stride)) {  // a cropped view or a decoder stride
      const size_t row_bytes = static_cast<size_t>(v.plane_w.at(p)) * in_bytes;
      src = stage_aligned(src, stride, row_bytes, v.plane_h.at(p), staging.at(p));
      stride = static_cast<ptrdiff_t>(zimg_stride(row_bytes));
    }
    sp.data.at(i) = src;
    sp.stride.at(i) = stride;
  }
}

// True when zimg sees this format as RGB and the picture stores it as G,B,R (H.273 matrix 0).
bool gbr_order(const ZimgFormat& f) noexcept {
  return f.matrix == 0 && f.chroma_format == 3;
}

ZimgFormat zimg_format_of(const PictureView& v) {
  ZimgFormat f;
  f.width = v.width;
  f.height = v.height;
  f.chroma_format = v.chroma_format;
  f.bit_depth = v.bit_depth;
  f.matrix = v.color.matrix;
  f.primaries = v.color.primaries;
  f.transfer = v.color.transfer;
  f.full_range = v.color.full_range != 0;
  f.chroma_siting = v.color.chroma_siting;
  return f;
}

// Sets the plane geometry of `v` from its luma size and chroma format.
void set_geometry(PictureView& v, uint32_t w, uint32_t h, uint8_t chroma_format) {
  v.width = w;
  v.height = h;
  v.chroma_format = chroma_format;
  for (uint8_t p = 0; p < 3; ++p) {
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index): p < 3
    v.plane_w.at(p) = p < v.planes() ? plane_dim(w, chroma_format, p, true) : 0;
    v.plane_h.at(p) = p < v.planes() ? plane_dim(h, chroma_format, p, false) : 0;
    // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)
  }
}

ZimgParams zimg_params(const NormalizeConfig& cfg, bool chroma_changes, bool fallback_bicubic) {
  ZimgParams p;
  const ScaleKernel kernel = fallback_bicubic ? ScaleKernel::Bicubic : cfg.scale_kernel;
  if (kernel == ScaleKernel::Lanczos) {
    p.filter = ResizeFilter::Lanczos;
    p.filter_a = cfg.lanczos_taps;
    p.has_filter_params = true;
  } else {
    p.filter = ResizeFilter::Bicubic;
    p.filter_a = cfg.bicubic_b;
    p.filter_b = cfg.bicubic_c;
    p.has_filter_params = true;
  }
  // One graph resamples luma, and chroma by its own filter: the chroma_upsample kernel when the subsampling changes,
  // else scale.chroma_kernel (one graph per stream, §9.2.4 "zimg usage").
  if (chroma_changes) {
    p.filter_uv = cfg.chroma_upsample_kernel;
    if (p.filter_uv == ResizeFilter::Bicubic) {
      p.filter_a_uv = cfg.bicubic_b;
      p.filter_b_uv = cfg.bicubic_c;
      p.has_filter_params_uv = true;
    } else if (p.filter_uv == ResizeFilter::Lanczos) {
      p.filter_a_uv = cfg.lanczos_taps;
      p.has_filter_params_uv = true;
    }
  } else if (cfg.chroma_scale_bilinear) {
    p.filter_uv = ResizeFilter::Bilinear;
  } else {
    p.filter_uv = p.filter;
    p.filter_a_uv = p.filter_a;
    p.filter_b_uv = p.filter_b;
    p.has_filter_params_uv = p.has_filter_params;
  }
  p.dither = cfg.dither;
  return p;
}

// A promoted stream is shifted (step 4) before the graph, which runs at the output depth; when `fixed`
// lowers the depth the graph runs at the source depth and step 4 follows. `auto` chroma_upsample up-samples nothing
// here; `applied.scale` and `applied.colour` carry the kernel and the dither.
// The target every stream is brought to (§9.2.4): the reference's cropped size, chroma format, range and colour
// description, unless a config key forces one.
struct PlanTarget {
  ovt_ColorDescription color{};
  uint8_t chroma = 1;
  uint32_t width = 0;
  uint32_t height = 0;
  bool area_fallback = false;  // area was requested for an upscale
  bool float_rgb = false;      // the RGB plan of a matrix outside 0/1/9: zimg straight to float R'G'B' (#1314)
};

// Step 2 with the own box filter: `v` scaled to w x h into `buf`.
PictureView area_scale(const PictureView& v, uint32_t w, uint32_t h, std::array<std::vector<uint8_t>, 3>& buf) {
  PictureView next = v;
  set_geometry(next, w, h, v.chroma_format);
  for (uint8_t p = 0; p < v.planes(); ++p) {
    const size_t row = static_cast<size_t>(next.plane_w.at(p)) * v.sample_bytes;
    buf.at(p).assign(row * next.plane_h.at(p), 0);
    AreaPlane ap;
    ap.src = v.data.at(p);
    ap.src_stride = v.stride.at(p);
    ap.src_w = v.plane_w.at(p);
    ap.src_h = v.plane_h.at(p);
    ap.dst = buf.at(p).data();
    ap.dst_stride = static_cast<ptrdiff_t>(row);
    ap.dst_w = next.plane_w.at(p);
    ap.dst_h = next.plane_h.at(p);
    ap.sample_bytes = v.sample_bytes;
    resample_area(ap);
    next.data.at(p) = buf.at(p).data();
    next.stride.at(p) = static_cast<ptrdiff_t>(row);
  }
  return next;
}

// Step 4 ahead of the graph: `v` promoted to `target` bits into `buf`.
PictureView promote(const PictureView& v, uint8_t target, std::array<std::vector<uint8_t>, 3>& buf) {
  PictureView next = v;
  next.bit_depth = target;
  next.sample_bytes = static_cast<uint8_t>(bytes_for(target));
  for (uint8_t p = 0; p < v.planes(); ++p) {
    const size_t row = static_cast<size_t>(v.plane_w.at(p)) * next.sample_bytes;
    buf.at(p).assign(row * v.plane_h.at(p), 0);
    PlaneConvert c;
    c.src = v.data.at(p);
    c.src_stride = v.stride.at(p);
    c.src_bytes = v.sample_bytes;
    c.src_depth = v.bit_depth;
    c.dst = buf.at(p).data();
    c.dst_stride = static_cast<ptrdiff_t>(row);
    c.dst_bytes = next.sample_bytes;
    c.dst_depth = target;
    c.width = v.plane_w.at(p);
    c.height = v.plane_h.at(p);
    convert_bit_depth(c);
    next.data.at(p) = buf.at(p).data();
    next.stride.at(p) = static_cast<ptrdiff_t>(row);
  }
  return next;
}

Result<void> plan_stream(const NormalizeConfig& cfg, const PlanTarget& tgt, ZimgGraphCache& cache, const PictureView& v,
                         const ovt_ColorDescription& col, uint8_t work_depth, StreamPlan& sp) {
  const ovt_ColorDescription& target = tgt.color;
  sp.out = v;
  sp.out.color = col;
  sp.out.color.full_range = target.full_range;
  sp.out.color.primaries = target.primaries;
  sp.out.color.transfer = target.transfer;
  sp.out.color.matrix = target.matrix;
  uint32_t cur_w = v.width;
  uint32_t cur_h = v.height;
  if ((cur_w != tgt.width || cur_h != tgt.height) && cfg.scale_kernel == ScaleKernel::Area && !tgt.area_fallback) {
    sp.area = true;
    sp.area_w = tgt.width;
    sp.area_h = tgt.height;
    cur_w = tgt.width;
    cur_h = tgt.height;
  }
  const bool resize = cur_w != tgt.width || cur_h != tgt.height;
  const bool chroma_change = v.chroma_format != tgt.chroma;
  const bool range_change = (col.full_range != 0) != (target.full_range != 0);
  const bool colour_change =
      col.matrix != target.matrix || col.primaries != target.primaries || col.transfer != target.transfer;
  uint8_t src_siting = col.chroma_siting;
  if (chroma_change && cfg.chroma_upsample_siting != 0) {
    src_siting = cfg.chroma_upsample_siting;
  }
  const bool subsampled = tgt.chroma == 1 || tgt.chroma == 2;
  const uint8_t dst_siting = subsampled ? target.chroma_siting : uint8_t{0};
  const bool siting_change = subsampled && !chroma_change && src_siting != 0 && target.chroma_siting != 0 &&
                             src_siting != target.chroma_siting;
  set_geometry(sp.out, tgt.width, tgt.height, tgt.chroma);
  sp.out.color.chroma_siting = dst_siting;
  sp.out.color.chroma_format = tgt.chroma;
  if (!resize && !chroma_change && !range_change && !colour_change && !siting_change && !tgt.float_rgb) {
    return Result<void>::ok();
  }
  ZimgFormat src_f = zimg_format_of(v);
  src_f.bit_depth = work_depth;  // the graph runs at the stream's working depth, source = destination
  src_f.width = cur_w;
  src_f.height = cur_h;
  src_f.matrix = col.matrix;
  src_f.primaries = col.primaries;
  src_f.transfer = col.transfer;
  src_f.chroma_siting = src_siting;
  ZimgFormat dst_f = src_f;
  dst_f.width = tgt.width;
  dst_f.height = tgt.height;
  dst_f.chroma_format = tgt.chroma;
  dst_f.matrix = target.matrix;
  dst_f.primaries = target.primaries;
  dst_f.transfer = target.transfer;
  dst_f.full_range = target.full_range != 0 || tgt.float_rgb;
  dst_f.chroma_siting = dst_siting;
  dst_f.float32 = tgt.float_rgb;
  auto g = cache.get(src_f, dst_f, zimg_params(cfg, chroma_change, tgt.area_fallback));
  if (!g) {
    return Result<void>::error(g.status(), g.message());
  }
  sp.graph = g.value();
  return Result<void>::ok();
}

std::string assumed_message(const char* who, const ovt_ColorDescription& c) {
  return std::string(who) + ": colour description unspecified; assuming primaries " + std::to_string(c.primaries) +
         " transfer " + std::to_string(c.transfer) + " matrix " + std::to_string(c.matrix);
}

PlanTarget plan_target(const NormalizeConfig& cfg, const PictureView& r, const ovt_ColorDescription& ref_col) {
  PlanTarget t;
  t.color = ref_col;
  if (cfg.colour_explicit) {
    t.color.primaries = cfg.colour_primaries;
    t.color.transfer = cfg.colour_transfer;
    t.color.matrix = cfg.colour_matrix;
  }
  if (cfg.range != RangeTarget::Reference) {
    t.color.full_range = cfg.range == RangeTarget::Full ? 1 : 0;
  }
  t.chroma = cfg.chroma_upsample == "always" ? uint8_t{3} : r.chroma_format;
  t.width = r.width;
  t.height = r.height;
  return t;
}

constexpr uint32_t bit_of(uint8_t domain) noexcept {
  return 1U << domain;
}

constexpr uint32_t kRgbDomains = bit_of(OVT_METRIC_DOMAIN_LINEAR_LIGHT) | bit_of(OVT_METRIC_DOMAIN_PU21) |
                                 bit_of(OVT_METRIC_DOMAIN_ICTCP) | bit_of(OVT_METRIC_DOMAIN_MODEL_RGB);

// The target of the 4:4:4 plan of the RGB-like domains (§9.2.4 step 3 `auto`, #1314 point 3): 4:4:4 (4:0:0 stays
// grey); a matrix outside 0/1/9 goes straight to float R'G'B' with zimg; a transfer the own kernels do not cover goes
// to 1; PU21, ICtCp and ModelRGB get primaries 9 when the reference's are neither 1 nor 9.
PlanTarget rgb_target(const NormalizeConfig& cfg, PlanTarget t) {
  t.chroma = t.chroma == 0 ? uint8_t{0} : uint8_t{3};
  if (t.chroma == 3 && !own_ycbcr_matrix(t.color.matrix)) {
    t.float_rgb = true;
    t.color.matrix = 0;
    t.color.full_range = 1;
  }
  if (!eotf_for_transfer(t.color.transfer).has_value()) {
    t.color.transfer = 1;
  }
  const bool wants_2020 = (cfg.domains & (bit_of(OVT_METRIC_DOMAIN_PU21) | bit_of(OVT_METRIC_DOMAIN_ICTCP) |
                                          bit_of(OVT_METRIC_DOMAIN_MODEL_RGB))) != 0;
  if (wants_2020 && t.color.primaries != 1 && t.color.primaries != 9) {
    t.color.primaries = 9;
  }
  return t;
}

// The chroma_upsample rules of §9.2.4 step 3 for the requested domains: a subsampling mismatch is refused only when
// CodeValue output is requested (or one side is grey), and `never` refuses an RGB-like domain on subsampled input.
Result<void> check_chroma_rules(const NormalizeConfig& cfg, const PictureView& r, const PictureView& d) {
  const bool always = cfg.chroma_upsample == "always";
  const bool wants_code = (cfg.domains & bit_of(OVT_METRIC_DOMAIN_CODE_VALUE)) != 0;
  const bool wants_rgb = (cfg.domains & kRgbDomains) != 0;
  const bool grey_mismatch = (r.chroma_format == 0) != (d.chroma_format == 0);
  if (r.chroma_format != d.chroma_format && !always && (wants_code || grey_mismatch)) {
    return Result<void>::error(OVT_E_UNSUPPORTED, "VQ-NORM-0003: chroma formats differ (" +
                                                      std::to_string(r.chroma_format) + " vs " +
                                                      std::to_string(d.chroma_format) +
                                                      "); set chroma_upsample.enabled = always to compare in 4:4:4");
  }
  if (always && (r.chroma_format == 0 || d.chroma_format == 0)) {
    return Result<void>::error(OVT_E_UNSUPPORTED,
                               "chroma_upsample.enabled = always needs both streams to have chroma planes");
  }
  const auto subsampled = [](uint8_t c) { return c == 1 || c == 2; };
  if (wants_rgb && cfg.chroma_upsample == "never" && (subsampled(r.chroma_format) || subsampled(d.chroma_format))) {
    return Result<void>::error(OVT_E_UNSUPPORTED,
                               "chroma_upsample.enabled = never, but an RGB-like working domain needs 4:4:4");
  }
  return Result<void>::ok();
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
    const Json sc = resolved.value("scale", Json::object());
    const std::string kernel = sc.value("kernel", std::string("bicubic"));
    c.scale_kernel = kernel == "lanczos" ? ScaleKernel::Lanczos
                     : kernel == "area"  ? ScaleKernel::Area
                                         : ScaleKernel::Bicubic;
    c.bicubic_b = sc.value("bicubic_b", 0.3333333333);
    c.bicubic_c = sc.value("bicubic_c", 0.3333333333);
    c.lanczos_taps = sc.value("lanczos_taps", 3);
    c.chroma_scale_bilinear = sc.value("chroma_kernel", std::string("same")) == "bilinear";
    const Json bd = resolved.value("bit_depth", Json::object());
    const std::string rule = bd.value("rule", std::string("promote_lower"));
    c.bit_depth_rule = rule == "fixed" ? BitDepthRule::Fixed : BitDepthRule::PromoteLower;
    c.fixed_depth = static_cast<uint8_t>(bd.value("fixed_depth", 10));
    const Json cu = resolved.value("chroma_upsample", Json::object());
    c.chroma_upsample = cu.value("enabled", std::string("auto"));
    c.chroma_upsample_kernel = resize_filter_from_string(cu.value("kernel", std::string("bicubic")));
    const std::string siting = cu.value("siting", std::string("from_stream"));
    c.chroma_upsample_siting = siting == "left" ? 1 : siting == "center" ? 2 : siting == "top_left" ? 3 : 0;
    const std::string range = resolved.value("range", std::string("reference"));
    c.range = range == "limited" ? RangeTarget::Limited : range == "full" ? RangeTarget::Full : RangeTarget::Reference;
    const Json col = resolved.value("colour", Json::object());
    c.colour_explicit = col.value("target", std::string("reference")) == "explicit";
    c.colour_primaries = static_cast<uint8_t>(col.value("primaries", 1));
    c.colour_transfer = static_cast<uint8_t>(col.value("transfer", 1));
    c.colour_matrix = static_cast<uint8_t>(col.value("matrix", 1));
    c.dither = dither_from_string(col.value("dither", std::string("error_diffusion")));
    const Json as = col.value("assume_unknown_as", Json::object());
    c.assume_unknown.primaries = static_cast<uint8_t>(as.value("primaries", 1));
    c.assume_unknown.transfer = static_cast<uint8_t>(as.value("transfer", 1));
    c.assume_unknown.matrix = static_cast<uint8_t>(as.value("matrix", 1));
    c.assume_unknown.full_range = as.value("full_range", 0) != 0;
    const Json fr = resolved.value("frame_rate", Json::object());
    const std::string policy = fr.value("policy", std::string("match_timestamps"));
    c.pairing.policy = policy == "refuse"                  ? FrameRatePolicy::Refuse
                       : policy == "resample_to_reference" ? FrameRatePolicy::ResampleToReference
                                                           : FrameRatePolicy::MatchTimestamps;
    c.pairing.epsilon_seconds = fr.value("epsilon_seconds", 0.0005);
    c.pairing.offset_frames = resolved.value("temporal", Json::object()).value("offset_frames", 0);
    const Json sp = resolved.value("spatial", Json::object());
    c.shift_x = sp.value("shift_x", 0);
    c.shift_y = sp.value("shift_y", 0);
    auto dm = display_model_config_from_json(resolved);
    if (!dm) {
      return Result<NormalizeConfig>::error(dm.status(), dm.message());
    }
    c.display_model = dm.value();
    return Result<NormalizeConfig>::ok(std::move(c));
  } catch (const Json::exception& e) {
    return Result<NormalizeConfig>::error(OVT_E_INVALID_ARG, std::string("normalization config: ") + e.what());
  }
}

Result<NormalizationPipeline> NormalizationPipeline::create(const NormalizeConfig& cfg_in, const PictureView& ref_first,
                                                            const PictureView& dist_first) {
  using R = Result<NormalizationPipeline>;
  NormalizeConfig cfg = cfg_in;
  apply_spatial_shift(cfg, ref_first, dist_first);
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
  const bool wants_rgb = (cfg.domains & kRgbDomains) != 0;
  if (auto ok = check_chroma_rules(cfg, r, d); !ok) {
    return R::error(ok.status(), ok.message());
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
  p.chroma_siting_mismatch_ = shift_misses_chroma(cfg, r.chroma_format) || shift_misses_chroma(cfg, d.chroma_format);
  p.ref_in_depth_ = r.bit_depth;
  p.dist_in_depth_ = d.bit_depth;

  ovt_ColorDescription ref_col = r.color;
  ovt_ColorDescription dist_col = d.color;
  if (resolve_unspecified(ref_col, r.chroma_format, cfg.assume_unknown)) {
    p.notes_.push_back({"VQ-NORM-0001", assumed_message("reference", ref_col)});
  }
  if (resolve_unspecified(dist_col, d.chroma_format, cfg.assume_unknown)) {
    p.notes_.push_back({"VQ-NORM-0001", assumed_message("distorted", dist_col)});
  }
  p.ref_transfer_ = ref_col.transfer;
  PlanTarget tgt = plan_target(cfg, r, ref_col);

  // Dist is scaled with `area` only for a downscale; any upscale uses bicubic and the report says so (§9.2.4).
  if ((d.width != r.width || d.height != r.height) && cfg.scale_kernel == ScaleKernel::Area &&
      !area_supported(d.width, d.height, r.width, r.height)) {
    tgt.area_fallback = true;
    p.scale_note_ = "area requested, upscale \xe2\x86\x92 bicubic";
    p.notes_.push_back({"VQ-NORM-0002", "scale kernel area requested for upscale; using bicubic"});
  }
  if (cfg.scale_kernel == ScaleKernel::Lanczos) {
    p.scale_kernel_ = "lanczos";
  } else if (cfg.scale_kernel == ScaleKernel::Area && !tgt.area_fallback) {
    p.scale_kernel_ = "area";
  } else {
    p.scale_kernel_ = "bicubic";
  }

  auto st = plan_stream(cfg, tgt, *p.cache_, r, ref_col, std::max(r.bit_depth, p.depths_.ref), p.ref_plan_);
  if (!st) {
    return R::error(st.status(), "reference: " + st.message());
  }
  st = plan_stream(cfg, tgt, *p.cache_, d, dist_col, std::max(d.bit_depth, p.depths_.dist), p.dist_plan_);
  if (!st) {
    return R::error(st.status(), "distorted: " + st.message());
  }
  if (!wants_rgb) {
    return R::ok(std::move(p));
  }
  const PlanTarget rgb = rgb_target(cfg, tgt);
  DisplayModelInput dmi;
  dmi.config = cfg.display_model;
  dmi.signalled_transfer = r.color.transfer;
  dmi.transfer = rgb.color.transfer;
  dmi.mdcv_max_luminance = r.color.mdcv_max_luminance;
  dmi.assumed_transfer_explicit = cfg.assumed_transfer_explicit;
  auto model = resolve_display_model(dmi, &p.notes_);
  if (!model) {
    return R::error(model.status(), model.message());
  }
  p.model_ = model.value();
  st = plan_stream(cfg, rgb, *p.cache_, r, ref_col, std::max(r.bit_depth, p.depths_.ref), p.ref_rgb_plan_);
  if (!st) {
    return R::error(st.status(), "reference: " + st.message());
  }
  st = plan_stream(cfg, rgb, *p.cache_, d, dist_col, std::max(d.bit_depth, p.depths_.dist), p.dist_rgb_plan_);
  if (!st) {
    return R::error(st.status(), "distorted: " + st.message());
  }
  return R::ok(std::move(p));
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-bounds-constant-array-index): the C
// ABI struct has plain arrays; p < 3.
Result<void> NormalizationPipeline::normalize_one(const PictureView& in, const std::optional<Rect>& user_crop,
                                                  uint8_t target, const PictureView& first, const StreamPlan& plan,
                                                  NormalizedFrame& out) const {
  auto cropped = crop_picture(in, cfg_.honour_container_crop, user_crop);
  if (!cropped) {
    return Result<void>::error(cropped.status(), cropped.message());
  }
  const PictureView& v0 = cropped.value();
  if (v0.width != first.width || v0.height != first.height || v0.chroma_format != first.chroma_format ||
      v0.bit_depth != first.bit_depth) {
    return Result<void>::error(OVT_E_INVALID_ARG, "normalize: picture geometry changed mid-stream");
  }
  PictureView v = v0;
  if (target > v.bit_depth) {  // step 4 before the graph when the stream is promoted
    v = promote(v, target, out.promoted_);
  }
  const uint32_t in_bytes = v.sample_bytes;
  if (plan.area) {  // step 2, own box filter
    v = area_scale(v, plan.area_w, plan.area_h, out.area_);
  }
  bool float_out = false;
  if (plan.graph) {  // steps 2, 3, 5, 6 through zimg
    const ZimgFormat& df = plan.graph->dst_format();
    float_out = df.float32;
    PictureView next = v;
    set_geometry(next, df.width, df.height, df.chroma_format);
    if (float_out) {
      next.bit_depth = 32;
      next.sample_bytes = 4;
    }
    ConstPlanes sp;
    MutPlanes dp;
    // zimg's RGB planes are R,G,B; matrix 0 (H.273 GBR) stores G,B,R. zimg plane i is picture plane order[i].
    constexpr std::array<uint8_t, 3> kIdentity{0, 1, 2};
    constexpr std::array<uint8_t, 3> kGbr{2, 0, 1};
    const auto& dst_order = gbr_order(df) ? kGbr : kIdentity;
    const auto& src_order = gbr_order(plan.graph->src_format()) ? kGbr : kIdentity;
    std::array<uint8_t*, 3> dbuf{};
    for (uint8_t p = 0; p < next.planes(); ++p) {
      const size_t row = zimg_stride(static_cast<size_t>(next.plane_w.at(p)) * next.sample_bytes);
      dbuf.at(p) = zimg_alloc(out.zimg_.at(p), row * next.plane_h.at(p));
      next.data.at(p) = dbuf.at(p);
      next.stride.at(p) = static_cast<ptrdiff_t>(row);
    }
    for (uint8_t i = 0; i < next.planes(); ++i) {
      dp.data.at(i) = dbuf.at(dst_order.at(i));
      dp.stride.at(i) = next.stride.at(dst_order.at(i));
    }
    gather_sources(v, src_order, in_bytes, out.zimg_in_, sp);
    auto st = plan.graph->process(sp, dp, out.tmp_);
    if (!st) {
      return st;
    }
    v = next;
  }
  v.color = plan.out.color;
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
  if (float_out) {  // zimg's float R'G'B' for the working-domain step, no depth conversion
    mp.bit_depth = 32;
    mp.sample_bytes = 4;
    mp.sample_format = OVT_METRIC_SAMPLE_FLOAT32;
  }
  const bool same = float_out || (v.bit_depth == target && v.sample_bytes == dst_bytes);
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

Result<void> NormalizationPipeline::to_domain(uint8_t domain, NormalizedFrame& out) const {
  const ovt_MetricPlanes& cv = out.planes_;
  CodePlanes in;
  for (uint8_t p = 0; p < 3; ++p) {
    in.data.at(p) = cv.data[p];
    in.stride.at(p) = cv.stride_bytes[p];
  }
  in.width = cv.width[0];
  in.height = cv.height[0];
  in.planes = cv.planes;
  in.bit_depth = cv.bit_depth;
  in.sample_bytes = cv.sample_bytes;
  in.matrix = cv.color.matrix;
  in.full_range = cv.color.full_range != 0;
  in.float_rgb = cv.sample_format == OVT_METRIC_SAMPLE_FLOAT32;
  auto st = convert_to_domain(in, cv.color, domain, model_, out.domain_);
  if (!st) {
    return st;
  }
  ovt_MetricPlanes mp = cv;
  mp.planes = 3;
  mp.bit_depth = 32;
  mp.sample_bytes = 4;
  mp.sample_format = OVT_METRIC_SAMPLE_FLOAT32;
  mp.domain = domain;
  mp.display_peak_nits = model_.peak_nits;
  if (domain == OVT_METRIC_DOMAIN_ICTCP) {
    mp.color.primaries = 9;  // ICtCp is defined on BT.2020 (§9.2.5 f)
    mp.color.transfer = 16;
    mp.color.matrix = 14;
  } else if (domain == OVT_METRIC_DOMAIN_MODEL_RGB) {
    mp.color.primaries = 1;  // BT.709 R'G'B' codes 0..255, BT.1886-coded for 100 cd/m² (§9.2.5 g)
    mp.color.transfer = 1;   // planes R, G, B like every RGB-like domain, so the matrix tag stays as it was
    mp.color.full_range = 1;
    mp.display_peak_nits = 100.0;
  }
  for (uint8_t p = 0; p < 3; ++p) {
    mp.data[p] = reinterpret_cast<const uint8_t*>(out.domain_.at(p).data());
    mp.stride_bytes[p] = static_cast<int32_t>(in.width * sizeof(float));
    mp.width[p] = in.width;
    mp.height[p] = in.height;
  }
  out.planes_ = mp;
  return Result<void>::ok();
}

Result<void> NormalizationPipeline::normalize_pair(const PictureView& ref, const PictureView& dist,
                                                   NormalizedFrame& ref_out, NormalizedFrame& dist_out,
                                                   uint8_t domain) const {
  const bool rgb = domain_needs_rgb(domain);
  if (domain > OVT_METRIC_DOMAIN_MODEL_RGB || (cfg_.domains & (1U << domain)) == 0) {
    return Result<void>::error(OVT_E_INVALID_ARG, "normalize: working domain " + std::to_string(domain) +
                                                      " was not requested when the pipeline was created");
  }
  auto st = normalize_one(ref, cfg_.ref_crop, depths_.ref, ref_first_, rgb ? ref_rgb_plan_ : ref_plan_, ref_out);
  if (st && rgb) {
    st = to_domain(domain, ref_out);
  }
  if (!st) {
    return st;
  }
  st = normalize_one(dist, cfg_.dist_crop, depths_.dist, dist_first_, rgb ? dist_rgb_plan_ : dist_plan_, dist_out);
  if (st && rgb) {
    st = to_domain(domain, dist_out);
  }
  return st;
}

Json NormalizationPipeline::applied() const {
  Json j;
  j["ref"] = stream_json(ref_plan_.out, ref_window_, ref_in_depth_, depths_.ref, ref_fps_);
  j["dist"] = stream_json(dist_plan_.out, dist_window_, dist_in_depth_, depths_.dist, dist_fps_);
  Json scale = Json{{"kernel", scale_kernel_}};
  if (!scale_note_.empty()) {
    scale["note"] = scale_note_;
  }
  j["scale"] = std::move(scale);
  j["colour"] = Json{{"dither", to_string(cfg_.dither)}};
  if (cfg_.shift_x != 0 || cfg_.shift_y != 0) {
    j["spatial"] =
        Json{{"chroma_siting_mismatch", chroma_siting_mismatch_}, {"shift_x", cfg_.shift_x}, {"shift_y", cfg_.shift_y}};
  }
  // Spec rc123 (#1389): AT1's record lives under `applied`, not in the resolved chroma_upsample object.
  if ((cfg_.domains & kRgbDomains) != 0) {  // step 3 for the RGB-like domains (§9.2.4, WI-3.303b AT1)
    const uint8_t to = ref_rgb_plan_.out.chroma_format;
    j["chroma_upsample"] = Json{{"applied", ref_first_.chroma_format != to || dist_first_.chroma_format != to},
                                {"dist_from", dist_first_.chroma_format},
                                {"ref_from", ref_first_.chroma_format},
                                {"to", to}};
  }
  return j;
}

void NormalizationPipeline::echo_display_model(Json& normalization) const {
  if ((cfg_.domains & kRgbDomains) != 0) {
    write_resolved_display_model(normalization, model_);
  }
}

void NormalizationPipeline::record_frame_rates(const PairingPlan& plan) {
  ref_fps_ = plan.ref_fps;
  dist_fps_ = plan.dist_fps;
}

}  // namespace ovt::metrics
