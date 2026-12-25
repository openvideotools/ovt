// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `pu21_psnr` and `pu21_ssim` metrics (chapter 9 §9.4.10, §9.2.5 (e); WI-4.301) behind ovt_metric_v1: PSNR and
// SSIM on PU21 `banding_glare` encoded values (Mantiuk & Azimi, PCS 2021), as gfxdisp/pu21 `pu21_metric.m` computes
// them with peak P_pu = 256 (#1313).
//
//   options  {"channels": ["y","r","g","b"] subset (default ["y"]), "map_block": 8|16|32|64|null,
//             pu21_psnr only: "psnr_max_db": number (default 100)}
//   values (per frame) = [y, r, g, b]   NaN for channels not selected
//   values (finish)    = none           (sequence pooling is WI-3.311)
//
// y is the PU21 encoding of the linear luminance Y = 0.2627R + 0.6780G + 0.0593B (BT.2020 primaries) or
// 0.2126R + 0.7152G + 0.0722B (BT.709), r/g/b the PU21 encoding of each linear channel. PSNR = 10·log10(256² / MSE)
// with MSE summed in double in raster order. SSIM is MATLAB's ssim() that pu21_metric.m calls ('DynamicRange', 256):
// the 11 x 11 Gaussian window with sigma 1.5, replicate padding, an output of the input size and its mean, with
// C1 = (0.01·256)², C2 = (0.03·256)². The descriptor's version string records the peak ("peak=256").
//
// SPEC-ASSUMPTION(#1542): the descriptor domain is LinearLight, not PU21, because Y must be formed in linear light
// before PU21 (§9.4.10) and the PU21 domain delivers PU21(R), PU21(G), PU21(B) only; the metric applies the PU21
// encoding of normalize/pu21.cpp itself, so r/g/b equal the PU21 domain's planes. Linear light keeps the reference
// primaries, so only primaries 1 and 9 (the two luminance weightings of §9.4.10) are accepted; others fail with
// OVT_E_UNSUPPORTED.
// SPEC-ASSUMPTION(#1542): the peak is recorded in the descriptor's version string, because FrameScore has no metadata
// field; psnr_max_db (default 100 dB) caps PSNR at MSE 0 like psnr's psnr_max; SSIM's border is MATLAB's
// (replicate, same size) because the oracle is pu21_metric.m; maps cover the y channel only (component 0), because an
// .ovtmap component names Y/U/V/combined only.

#include "metrics/kernels/pu21_metrics.h"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "metrics/kernels/diag_sink.h"
#include "metrics/kernels/map_sink.h"
#include "metrics/kernels/ssim_kernels.h"
#include "metrics/normalize/domain.h"
#include "ovt_metrics_generated.h"

namespace {

enum class Kind : uint8_t { kPsnr, kSsim };

constexpr std::array<std::string_view, 4> kChannelNames = {"y", "r", "g", "b"};
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kDefaultPsnrMaxDb = 100.0;

struct Options {
  std::array<bool, 4> channels = {true, false, false, false};
  double psnr_max_db = kDefaultPsnrMaxDb;
  uint32_t map_block = 0;  // 0 = no maps
};

bool parse_channels(const nlohmann::json& value, std::array<bool, 4>& channels) {
  if (!value.is_array() || value.empty()) {
    return false;
  }
  channels = {false, false, false, false};
  for (const auto& c : value) {
    if (!c.is_string()) {
      return false;
    }
    const auto* const it = std::ranges::find(kChannelNames, c.get<std::string>());
    if (it == kChannelNames.end()) {
      return false;
    }
    channels[static_cast<size_t>(it - kChannelNames.begin())] = true;
  }
  return true;
}

bool parse_options(Kind kind, const char* text, Options& out) {
  const auto j = nlohmann::json::parse(text, nullptr, false);
  if (!j.is_object()) {
    return false;
  }
  for (const auto& [key, value] : j.items()) {
    if (key == "channels") {
      if (!parse_channels(value, out.channels)) {
        return false;
      }
    } else if (key == "map_block") {
      // "ctu" is resolved by the host to a number before the options reach the kernel (§9.4.7).
      if (value.is_null()) {
        out.map_block = 0;
        continue;
      }
      const int64_t b = value.is_number_integer() ? value.get<int64_t>() : 0;
      if (b != 8 && b != 16 && b != 32 && b != 64) {
        return false;
      }
      out.map_block = static_cast<uint32_t>(b);
    } else if (key == "psnr_max_db" && kind == Kind::kPsnr) {
      if (!value.is_number() || !(value.get<double>() > 0.0) || !std::isfinite(value.get<double>())) {
        return false;
      }
      out.psnr_max_db = value.get<double>();
    } else {
      return false;  // rule 6: unknown keys are rejected
    }
  }
  return true;
}

std::vector<uint8_t> make_descriptor(Kind kind) {
  const bool psnr = kind == Kind::kPsnr;
  flatbuffers::FlatBufferBuilder fbb(1024);
  const auto id = fbb.CreateString(psnr ? "pu21_psnr" : "pu21_ssim");
  const auto name = fbb.CreateString(psnr ? "PU21-PSNR" : "PU21-SSIM");
  const auto outputs = fbb.CreateVectorOfStrings(std::vector<std::string>{"y", "r", "g", "b", "map"});
  const auto license = fbb.CreateString("LGPL-2.1-or-later");
  const auto version = fbb.CreateString(psnr ? "pu21_psnr 1.0 peak=256" : "pu21_ssim 1.0 peak=256");
  ovt::fb::MetricDescriptorBuilder d(fbb);
  d.add_id(id);
  d.add_display_name(name);
  d.add_kind(ovt::fb::MetricKind::FullReference);
  d.add_domain(ovt::fb::WorkingDomain::LinearLight);
  d.add_per_plane(true);
  d.add_higher_is_better(true);
  d.add_range_min(psnr ? 0.0 : -1.0);
  d.add_range_max(psnr ? kDefaultPsnrMaxDb : 1.0);
  d.add_temporal_unit_frames(1);
  d.add_outputs(outputs);
  d.add_license(license);
  d.add_version(version);
  fbb.Finish(d.Finish());
  return {fbb.GetBufferPointer(),
          fbb.GetBufferPointer() + fbb.GetSize()};  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

// The instance behind the opaque ovt_Metric* of the ABI (psnr_metric.cpp owns the name ovt_Metric).
struct Pu21State {
  Kind kind = Kind::kPsnr;
  Options options;
  std::array<std::vector<float>, 2> pu;                  // PU21 plane of ref and dist for the current channel
  std::array<std::vector<float>, 2> padded;              // replicate-padded copies (SSIM)
  std::array<std::vector<float>, 3> prod;                // x^2, y^2, x*y of one input row (SSIM)
  std::array<std::vector<float>, 5> band;                // horizontally filtered moments of one band (SSIM)
  std::vector<float> row;                                // one row of window values (SSIM)
  std::unique_ptr<flatbuffers::FlatBufferBuilder> last;  // the FrameScore of the last score() (rule 4)
  bool reported_primaries = false;                       // VQ-HDR-0004 is reported once per instance
};

// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): ovt_Metric is opaque to the ABI's callers.
ovt_Metric* handle(Pu21State* s) noexcept {
  return reinterpret_cast<ovt_Metric*>(s);
}
Pu21State* state(ovt_Metric* m) noexcept {
  return reinterpret_cast<Pu21State*>(m);
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

}  // namespace

namespace ovt::metrics {

namespace {

// MATLAB's Gaussian window: g(k) = exp(-k^2 / (2 * 1.5^2)) normalised to sum 1, k in [-5, 5].
const std::array<float, kSsimTaps>& gaussian_taps() {
  static const std::array<float, kSsimTaps> taps = [] {
    std::array<double, kSsimTaps> g{};
    double sum = 0.0;
    for (size_t i = 0; i < kSsimTaps; ++i) {
      const double k = static_cast<double>(i) - 5.0;
      g[i] = std::exp(-(k * k) / (2.0 * 1.5 * 1.5));
      sum += g[i];
    }
    std::array<float, kSsimTaps> t{};
    for (size_t i = 0; i < kSsimTaps; ++i) {
      t[i] = static_cast<float>(g[i] / sum);
    }
    return t;
  }();
  return taps;
}

bool plane_ok(const ovt_MetricPlanes& p) {
  return p.struct_size >= sizeof(ovt_MetricPlanes) && p.planes == 3 && p.domain == OVT_METRIC_DOMAIN_LINEAR_LIGHT &&
         p.sample_format == OVT_METRIC_SAMPLE_FLOAT32 && p.sample_bytes == 4;
}

bool pair_ok(const ovt_MetricPlanes& r, const ovt_MetricPlanes& d) {
  if (!plane_ok(r) || !plane_ok(d)) {
    return false;
  }
  for (uint8_t p = 0; p < 3; ++p) {
    if (r.data[p] == nullptr || d.data[p] == nullptr || r.width[p] != r.width[0] || r.height[p] != r.height[0] ||
        d.width[p] != r.width[0] || d.height[p] != r.height[0] || r.width[p] == 0 || r.height[p] == 0) {
      return false;
    }
  }
  return true;
}

// The luminance weights of the delivered primaries (§9.4.10); nullopt for primaries other than 1 and 9.
std::optional<std::array<double, 3>> luminance_weights(uint8_t primaries) {
  if (primaries == 9) {
    return std::array<double, 3>{0.2627, 0.6780, 0.0593};
  }
  if (primaries == 1) {
    return std::array<double, 3>{0.2126, 0.7152, 0.0722};
  }
  return std::nullopt;
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): the functions below address rows of float images and
// of the strided pictures that pair_ok() validated (non-null, equal non-zero geometry).

float load_float(const ovt_MetricPlanes& m, uint8_t p, uint32_t x, uint32_t y) {
  float v = 0.0F;
  std::memcpy(&v, m.data[p] + (static_cast<ptrdiff_t>(y) * m.stride_bytes[p]) + (static_cast<ptrdiff_t>(x) * 4),
              sizeof v);
  return v;
}

// Channel c (0 = luminance, 1..3 = R, G, B) of picture m encoded with PU21 into `out` (w·h, pitch w).
void pu21_channel(const ovt_MetricPlanes& m, size_t c, const std::array<double, 3>& wts, std::vector<float>& out) {
  const uint32_t w = m.width[0];
  const uint32_t h = m.height[0];
  out.resize(static_cast<size_t>(w) * h);
  for (uint32_t y = 0; y < h; ++y) {
    float* const dst = out.data() + (static_cast<size_t>(y) * w);
    for (uint32_t x = 0; x < w; ++x) {
      if (c == 0) {
        const double lum = (wts[0] * static_cast<double>(load_float(m, 0, x, y))) +
                           (wts[1] * static_cast<double>(load_float(m, 1, x, y))) +
                           (wts[2] * static_cast<double>(load_float(m, 2, x, y)));
        dst[x] = static_cast<float>(lum);
      } else {
        dst[x] = load_float(m, static_cast<uint8_t>(c - 1), x, y);
      }
    }
  }
  pu21_plane(out.data(), out.data(), out.size());
}

double psnr_from_mse(double mse, double psnr_max) {
  if (!(mse > 0.0)) {
    return psnr_max;
  }
  return std::min(10.0 * std::log10(kPu21PsnrPeak * kPu21PsnrPeak / mse), psnr_max);
}

// Sum of squared differences of a w0 x h0 rectangle at (x0, y0) of two w-pitch images, in double, raster order.
double sse_rect(const float* a, const float* b, uint32_t w, uint32_t x0, uint32_t y0, uint32_t w0, uint32_t h0) {
  double sse = 0.0;
  for (uint32_t y = y0; y < y0 + h0; ++y) {
    const float* const ra = a + (static_cast<size_t>(y) * w);
    const float* const rb = b + (static_cast<size_t>(y) * w);
    for (uint32_t x = x0; x < x0 + w0; ++x) {
      const double dv = static_cast<double>(ra[x]) - static_cast<double>(rb[x]);
      sse += dv * dv;
    }
  }
  return sse;
}

// Block means (or block PSNRs) over a B-sample grid of a w x h picture (§9.4.7): `sum` and `count` per block.
struct BlockGrid {
  uint32_t block = 16;
  uint32_t blocks_w = 0;
  uint32_t blocks_h = 0;
  std::vector<double> sum;
  std::vector<uint32_t> count;

  BlockGrid(uint32_t w, uint32_t h, uint32_t b) : block(b), blocks_w((w + b - 1) / b), blocks_h((h + b - 1) / b) {
    sum.assign(static_cast<size_t>(blocks_w) * blocks_h, 0.0);
    count.assign(sum.size(), 0);
  }
};

// Replicate-pads a w x h image by kSsimMargin / 2 on every side into `out` ((w + 10) x (h + 10)).
void pad_replicate(const std::vector<float>& in, uint32_t w, uint32_t h, std::vector<float>& out) {
  constexpr uint32_t m = kSsimMargin / 2;
  const uint32_t pw = w + kSsimMargin;
  out.resize(static_cast<size_t>(pw) * (h + kSsimMargin));
  for (uint32_t y = 0; y < h + kSsimMargin; ++y) {
    const uint32_t sy = std::min(h - 1, y < m ? 0U : y - m);
    const float* const src = in.data() + (static_cast<size_t>(sy) * w);
    float* const dst = out.data() + (static_cast<size_t>(y) * pw);
    std::fill(dst, dst + m, src[0]);
    std::copy(src, src + w, dst + m);
    std::fill(dst + m + w, dst + pw, src[w - 1]);
  }
}

// MATLAB-style SSIM of st.pu[0] and st.pu[1] (w x h): mean of the w x h window values of the padded images, in bands
// of kSsimBandRows output rows; `grid`, when non-null, collects the window values per block (centre = sample).
double ssim_same(Pu21State& st, uint32_t w, uint32_t h, BlockGrid* grid) {
  pad_replicate(st.pu[0], w, h, st.padded[0]);
  pad_replicate(st.pu[1], w, h, st.padded[1]);
  const uint32_t pw = w + kSsimMargin;
  const auto& taps = gaussian_taps();
  const auto k1 = static_cast<float>(0.01 * kPu21PsnrPeak);
  const auto k2 = static_cast<float>(0.03 * kPu21PsnrPeak);
  const SsimConstants k{k1 * k1, k2 * k2};
  for (auto& p : st.prod) {
    p.resize(pw);
  }
  for (auto& b : st.band) {
    b.resize(static_cast<size_t>(kSsimBandRows + kSsimMargin) * w);
  }
  st.row.resize(w);
  double total = 0.0;
  for (uint32_t y0 = 0; y0 < h; y0 += kSsimBandRows) {
    const uint32_t rows = std::min(kSsimBandRows, h - y0);
    for (uint32_t r = 0; r < rows + kSsimMargin; ++r) {
      const float* const ra = st.padded[0].data() + (static_cast<size_t>(y0 + r) * pw);
      const float* const rb = st.padded[1].data() + (static_cast<size_t>(y0 + r) * pw);
      ssim_products_hwy(ra, rb, st.prod[0].data(), st.prod[1].data(), st.prod[2].data(), pw);
      const size_t at = static_cast<size_t>(r) * w;
      ssim_hfilter_hwy(ra, st.band[0].data() + at, w, taps.data());
      ssim_hfilter_hwy(rb, st.band[1].data() + at, w, taps.data());
      ssim_hfilter_hwy(st.prod[0].data(), st.band[2].data() + at, w, taps.data());
      ssim_hfilter_hwy(st.prod[1].data(), st.band[3].data() + at, w, taps.data());
      ssim_hfilter_hwy(st.prod[2].data(), st.band[4].data() + at, w, taps.data());
    }
    for (uint32_t r = 0; r < rows; ++r) {
      const size_t at = static_cast<size_t>(r) * w;
      const std::array<const float*, 5> mom = {st.band[0].data() + at, st.band[1].data() + at, st.band[2].data() + at,
                                               st.band[3].data() + at, st.band[4].data() + at};
      ssim_vwindow_hwy(mom.data(), w, w, taps.data(), k, st.row.data());
      const uint32_t y = y0 + r;
      for (uint32_t x = 0; x < w; ++x) {  // the double reduction, in raster order (deterministic)
        total += static_cast<double>(st.row[x]);
        if (grid != nullptr) {
          const size_t i = (static_cast<size_t>(y / grid->block) * grid->blocks_w) + (x / grid->block);
          grid->sum[i] += static_cast<double>(st.row[x]);
          ++grid->count[i];
        }
      }
    }
  }
  return total / (static_cast<double>(w) * static_cast<double>(h));
}

// "<metric_id>/y/<decode_index:06>/<B>" (§9.4.7).
std::string blob_id(Kind kind, int32_t decode_index, uint32_t block) {
  std::string num = std::to_string(decode_index);
  if (num.size() < 6) {
    num.insert(0, 6 - num.size(), '0');
  }
  return std::string(kind == Kind::kPsnr ? "pu21_psnr" : "pu21_ssim") + "/y/" + num + "/" + std::to_string(block);
}

// The PSNR block map of the current channel (edge blocks use the samples that exist).
std::vector<float> psnr_map(const Pu21State& st, uint32_t w, uint32_t h, const BlockGrid& g) {
  std::vector<float> values;
  values.reserve(g.sum.size());
  for (uint32_t by = 0; by < g.blocks_h; ++by) {
    for (uint32_t bx = 0; bx < g.blocks_w; ++bx) {
      const uint32_t x0 = bx * g.block;
      const uint32_t y0 = by * g.block;
      const uint32_t cols = std::min(g.block, w - x0);
      const uint32_t rows = std::min(g.block, h - y0);
      const double mse =
          sse_rect(st.pu[0].data(), st.pu[1].data(), w, x0, y0, cols, rows) / (static_cast<double>(cols) * rows);
      values.push_back(static_cast<float>(psnr_from_mse(mse, st.options.psnr_max_db)));
    }
  }
  return values;
}

// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

std::vector<float> grid_means(const BlockGrid& g) {
  std::vector<float> out(g.sum.size(), std::numeric_limits<float>::quiet_NaN());
  for (size_t i = 0; i < g.sum.size(); ++i) {
    if (g.count[i] != 0) {
      out[i] = static_cast<float>(g.sum[i] / static_cast<double>(g.count[i]));
    }
  }
  return out;
}

const std::vector<uint8_t>& descriptor_bytes(Kind kind) {
  static const std::vector<uint8_t> psnr = make_descriptor(Kind::kPsnr);
  static const std::vector<uint8_t> ssim = make_descriptor(Kind::kSsim);
  return kind == Kind::kPsnr ? psnr : ssim;
}

ovt_Buffer descriptor_of(Kind kind) noexcept {
  try {
    const auto& b = descriptor_bytes(kind);
    return ovt_Buffer{b.data(), b.size()};
  } catch (...) {
    return ovt_Buffer{nullptr, 0};
  }
}

ovt_status create_of(Kind kind, const char* options_json, ovt_Metric** out) noexcept {
  if (options_json == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;
  try {
    auto m = std::make_unique<Pu21State>();
    m->kind = kind;
    if (!parse_options(kind, options_json, m->options)) {
      return OVT_E_INVALID_ARG;
    }
    *out = handle(m.release());
    return OVT_OK;
  } catch (const std::bad_alloc&) {
    return OVT_E_NOMEM;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

void pu21_destroy(ovt_Metric* m) noexcept {
  delete state(m);  // NOLINT(cppcoreguidelines-owning-memory): the ABI hands the instance over as a raw pointer
}

// PSNR or SSIM of channel c of the pair; writes the y map into `sink` when it is non-null.
double score_channel(Pu21State& st, const ovt_MetricPlanes& ref, const ovt_MetricPlanes& dist, size_t c,
                     const std::array<double, 3>& wts, MapSink* sink, int32_t decode_index) {
  const uint32_t w = ref.width[0];
  const uint32_t h = ref.height[0];
  pu21_channel(ref, c, wts, st.pu[0]);
  pu21_channel(dist, c, wts, st.pu[1]);
  const bool psnr = st.kind == Kind::kPsnr;
  std::optional<BlockGrid> grid;
  if (sink != nullptr) {
    grid.emplace(w, h, st.options.map_block);
  }
  double value = 0.0;
  std::vector<float> map_values;
  if (psnr) {
    const double mse =
        sse_rect(st.pu[0].data(), st.pu[1].data(), w, 0, 0, w, h) / (static_cast<double>(w) * static_cast<double>(h));
    value = psnr_from_mse(mse, st.options.psnr_max_db);
    if (grid) {
      map_values = psnr_map(st, w, h, *grid);
    }
  } else {
    value = ssim_same(st, w, h, grid ? &*grid : nullptr);
    if (grid) {
      map_values = grid_means(*grid);
    }
  }
  if (grid) {
    sink->put(blob_id(st.kind, decode_index, grid->block),
              encode_ovtmap(grid->blocks_w, grid->blocks_h, static_cast<uint16_t>(grid->block), 0, 0,
                            psnr ? 0.0F : -1.0F, psnr ? static_cast<float>(st.options.psnr_max_db) : 1.0F, map_values));
  }
  return value;
}

// VQ-HDR-0004 (Error) through the DiagSink, once per instance: PU21's luminance weighting exists only for primaries
// 1 and 9, and ref and dist must share them. SPEC-ASSUMPTION(#1542): code and wording are added by the spec pass.
void report_unsupported_primaries(Pu21State& st, uint8_t ref_primaries, uint8_t dist_primaries) noexcept {
  if (st.reported_primaries) {
    return;
  }
  st.reported_primaries = true;
  DiagSink* const sink = diag_sink();
  if (sink == nullptr) {
    return;
  }
  try {
    const std::string_view id = st.kind == Kind::kPsnr ? "pu21_psnr" : "pu21_ssim";
    sink->report(KernelDiagnostic{id, 2, "VQ-HDR-0004",
                                  "metric " + std::string(id) + ": reference primaries " +
                                      std::to_string(ref_primaries) + ", distorted primaries " +
                                      std::to_string(dist_primaries) +
                                      "; PU21 needs both to be 1 (BT.709) or both 9 (BT.2020)"});
  } catch (...) {
    return;  // a diagnostic that cannot be built is dropped; the caller still returns OVT_E_UNSUPPORTED
  }
}

ovt_status pu21_score(ovt_Metric* handle_in, const ovt_MetricPlanes* ref, const ovt_MetricPlanes* dist, ovt_FrameId id,
                      ovt_Buffer* out) noexcept {
  Pu21State* const st = state(handle_in);
  if (st == nullptr || ref == nullptr || dist == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!pair_ok(*ref, *dist)) {
    return OVT_E_INVALID_ARG;
  }
  const std::optional<std::array<double, 3>> wts = luminance_weights(ref->color.primaries);
  if (!wts.has_value() || dist->color.primaries != ref->color.primaries) {
    report_unsupported_primaries(*st, ref->color.primaries, dist->color.primaries);
    return OVT_E_UNSUPPORTED;
  }
  try {
    MapSink* const sink = map_sink();
    const bool mapped = sink != nullptr && st->options.map_block != 0 && st->options.channels[0];
    std::array<double, 4> values = {kNaN, kNaN, kNaN, kNaN};
    for (size_t c = 0; c < 4; ++c) {
      if (st->options.channels[c]) {
        values.at(c) = score_channel(*st, *ref, *dist, c, *wts, mapped && c == 0 ? sink : nullptr, id.decode_index);
      }
    }
    auto fbb = std::make_unique<flatbuffers::FlatBufferBuilder>(512);
    const ovt::fb::FrameId fid(id.decode_index, id.display_index);
    const auto vec = fbb->CreateVector(std::vector<double>(values.begin(), values.end()));
    const auto blob = mapped ? fbb->CreateString(blob_id(st->kind, id.decode_index, st->options.map_block))
                             : flatbuffers::Offset<flatbuffers::String>();
    fbb->Finish(
        ovt::fb::CreateFrameScore(*fbb, &fid, vec, blob, static_cast<uint16_t>(mapped ? st->options.map_block : 0U)));
    st->last = std::move(fbb);
    *out = ovt_Buffer{st->last->GetBufferPointer(), st->last->GetSize()};
    return OVT_OK;
  } catch (const std::bad_alloc&) {
    return OVT_E_NOMEM;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

ovt_status pu21_finish(ovt_Metric* m, ovt_Buffer* out) noexcept {
  if (m == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};  // no sequence score: pooling of the per-frame series is WI-3.311
  return OVT_OK;
}

ovt_Buffer psnr_descriptor() noexcept {
  return descriptor_of(Kind::kPsnr);
}
ovt_Buffer ssim_descriptor() noexcept {
  return descriptor_of(Kind::kSsim);
}
ovt_status psnr_create(const char* options_json, ovt_Metric** out) noexcept {
  return create_of(Kind::kPsnr, options_json, out);
}
ovt_status ssim_create(const char* options_json, ovt_Metric** out) noexcept {
  return create_of(Kind::kSsim, options_json, out);
}

const ovt_MetricApi kPu21PsnrApi = {
    sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, psnr_descriptor, psnr_create, pu21_destroy, pu21_score, pu21_finish};
const ovt_MetricApi kPu21SsimApi = {
    sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, ssim_descriptor, ssim_create, pu21_destroy, pu21_score, pu21_finish};

}  // namespace

const ovt_MetricApi* pu21_psnr_metric_api() noexcept {
  return &kPu21PsnrApi;
}

const ovt_MetricApi* pu21_ssim_metric_api() noexcept {
  return &kPu21SsimApi;
}

}  // namespace ovt::metrics
