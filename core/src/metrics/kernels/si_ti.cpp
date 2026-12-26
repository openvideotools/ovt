// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `si_ti` metric (chapter 9 §9.4.9; WI-4.303): ITU-T P.910 Spatial Information (SI) and Temporal Information (TI)
// behind ovt_metric_v1. No-reference, luma only, domain CodeValue (the metric converts the luma code values itself).
//
//   options  {"definition": "2008" | "2023" (default "2023"), "domain": "pq" | "pu21" (default "pq")}
//   values (per frame) = [si, ti]   ti is NaN for the first frame
//   values (finish)    = [si_max, ti_max, si_mean, ti_mean]   a FrameScore without `frame` (#394)
//
// 2008 (P.910 04/2008 §7.7, as FFmpeg's siti filter): the luma plane at 8 bits (deeper samples are shifted right),
// expanded from limited to full range unless the colour description says full range (FFmpeg's convert_full_range:
// 255 * (clamp(Y - 16, 0, 219)) / 219 in integer arithmetic), Sobel gradient magnitude on the interior pixels,
// SI_t = population std of the magnitudes, TI_t = population std of the difference to the previous frame (whole
// frame). SPEC-ASSUMPTION(#1378): the range expansion is not in §9.4.9; FFmpeg applies it and the oracle needs it.
//
// 2023 (P.910 10/2023 annex): the same steps on the float luma after the display model and the OETF, scaled by 255.
// The exact conversions are those of the pinned siti-tools (docs/si_ti.md lists every constant with its file:line):
// limited-range normalisation, BT.1886 with Lw = 300 / Lb = 0.1 for SDR, the BT.2100 HLG curve for transfer 18,
// no conversion for PQ (transfer 16), then PQ or PU21 (banding) re-encoding. SPEC-ASSUMPTION(#1378): PQ input is
// used as the signal itself for both domains, as siti-tools does.

#include "metrics/kernels/si_ti.h"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <vector>

#include "metrics/kernels/plane_check.h"
#include "metrics/normalize/domain.h"
#include "ovt_metrics_generated.h"

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// An upper bound of SI and TI: the Sobel magnitude of a [0,1] picture scaled by 255 is at most 4·sqrt(2)·255 = 1442.5.
constexpr double kRangeMax = 1443.0;

struct Options {
  bool definition_2023 = true;
  bool pu21 = false;
};

bool parse_options(const char* text, Options& out) {
  const auto j = nlohmann::json::parse(text, nullptr, false);
  if (!j.is_object()) {
    return false;
  }
  for (const auto& [key, value] : j.items()) {
    if (!value.is_string()) {
      return false;
    }
    const std::string v = value.get<std::string>();
    if (key == "definition" && (v == "2008" || v == "2023")) {
      out.definition_2023 = v == "2023";
    } else if (key == "domain" && (v == "pq" || v == "pu21")) {
      out.pu21 = v == "pu21";
    } else {
      return false;  // rule 6: unknown keys and values are rejected
    }
  }
  return true;
}

const std::vector<uint8_t>& descriptor_bytes() {
  static const std::vector<uint8_t> bytes = [] {
    flatbuffers::FlatBufferBuilder fbb(1024);
    const auto id = fbb.CreateString("si_ti");
    const auto name = fbb.CreateString("SI/TI (ITU-T P.910)");
    const auto outputs = fbb.CreateVectorOfStrings(std::vector<std::string>{"si", "ti"});
    const auto license = fbb.CreateString("LGPL-2.1-or-later");
    const auto version = fbb.CreateString("si_ti 1.0");
    ovt::fb::MetricDescriptorBuilder d(fbb);
    d.add_id(id);
    d.add_display_name(name);
    d.add_kind(ovt::fb::MetricKind::NoReference);
    d.add_domain(ovt::fb::WorkingDomain::CodeValue);
    d.add_per_plane(false);
    d.add_higher_is_better(false);
    d.add_range_min(0.0);
    d.add_range_max(kRangeMax);
    d.add_temporal_unit_frames(1);
    d.add_outputs(outputs);
    d.add_license(license);
    d.add_version(version);
    fbb.Finish(d.Finish());
    return std::vector<uint8_t>(
        fbb.GetBufferPointer(),
        fbb.GetBufferPointer() + fbb.GetSize());  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }();
  return bytes;
}

// ---- the 2023 conversion: one double per luma code value (a look-up table) -------------------------------

// siti-tools 0.6.0, siti_tools/siti.py: DEFAULT_GAMMA (l. 97), DEFAULT_L_MIN / DEFAULT_L_MAX (l. 98-99),
// DEFAULT_L_MIN_HDR / DEFAULT_L_MAX_HDR (l. 100-101).
constexpr double kSdrGamma = 2.4;
constexpr double kSdrLMin = 0.1;
constexpr double kSdrLMax = 300.0;
constexpr double kHlgLMin = 0.01;
constexpr double kHlgLMax = 1000.0;
constexpr double kHlgGamma = 1.2;  // eotf_hlg: l_max <= 1000

// eotf_hlg (siti.py l. 487-489): a, b, c as written there (b is subtracted, as the file does).
constexpr double kHlgA = 0.17883277;
constexpr double kHlgB = 0.02372241;
constexpr double kHlgC = 1.00429347;

// oetf_pu21, mode "banding" (siti.py l. 399-413).
constexpr std::array<double, 7> kPu21P = {1.070275272, 0.4088273932, 0.153224308, 0.2520326168,
                                          1.063512885, 1.14115047,   521.4527484};
constexpr double kPu21Min = -1.5580e-07;
constexpr double kPu21Max = 520.4673;

// SiTiCalculator.LIMITED_RANGE (siti.py l. 104-108) is 16..235 at 8 bits scaled by 2^(depth - 8); the same rule
// gives 64..940 at 10 and 256..3760 at 12 bits.
struct CodeRange {
  double lo;
  double hi;
};

CodeRange limited_range(uint32_t bit_depth) {
  const double scale = std::ldexp(1.0, static_cast<int>(bit_depth) - 8);
  return {16.0 * scale, 235.0 * scale};
}

double pu21_oetf(double nits) {
  const double y = std::pow(nits, kPu21P[3]);
  const double v =
      kPu21P[6] * (std::pow((kPu21P[0] + (kPu21P[1] * y)) / (1.0 + (kPu21P[2] * y)), kPu21P[4]) - kPu21P[5]);
  return (v - kPu21Min) / (kPu21Max - kPu21Min);
}

// normalize_between_0_1 (siti.py l. 521-548).
double normalise(uint32_t code, uint32_t bit_depth, bool full_range) {
  if (full_range) {
    return static_cast<double>(code) / (std::ldexp(1.0, static_cast<int>(bit_depth)) - 1.0);
  }
  const CodeRange r = limited_range(bit_depth);
  return (static_cast<double>(code) - r.lo) / (r.hi - r.lo);
}

// The 2008 definition's luma value: the 8-bit sample, expanded to full range the way vf_siti.c does for limited range
// (convert_full_range with factor 1: shift 16, limit_upper 219, full_upper 255, integer division).
double value_2008(uint32_t code, uint32_t bit_depth, bool full_range) {
  const int y8 = static_cast<int>(code >> (bit_depth - 8U));
  if (full_range) {
    return y8;
  }
  const int limited = std::clamp(y8 - 16, 0, 219);
  const int expanded = (255 * limited) / 219;
  return expanded;
}

// The value SI and TI are computed on, for one luma code value, in the 2023 definition (before the final ×255).
double value_2023(uint32_t code, uint32_t bit_depth, bool full_range, uint8_t transfer, bool pu21) {
  const double x = normalise(code, bit_depth, full_range);
  if (transfer == 16) {
    return x;  // HdrMode.HDR10: "nothing to do, we are already in PQ domain" (siti.py l. 633-636)
  }
  const double xc = std::clamp(x, 0.0, 1.0);
  double nits = 0.0;
  if (transfer == 18) {  // HdrMode.HLG: eotf_hlg (l. 495-503)
    const double e = xc <= 0.5 ? xc * xc / 3.0 : std::exp((xc - kHlgC) / kHlgA) - kHlgB;
    nits = ((kHlgLMax - kHlgLMin) * std::pow(e, kHlgGamma)) + kHlgLMin;
  } else {  // HdrMode.SDR: apply_display_model with BT.1886 (l. 324-358, eotf_1886 with l_min 0, l_max 1)
    nits = ((kSdrLMax - kSdrLMin) * std::pow(xc, kSdrGamma)) + kSdrLMin;
  }
  return pu21 ? pu21_oetf(nits) : ovt::metrics::pq_inverse_eotf(nits);  // oetf_pq: the ST 2084 inverse EOTF
}

// The instance behind the opaque ovt_Metric* of the ABI (see the note at X264State in ssim_x264.cpp).
struct SiTiState {
  Options options;
  // The stream format of the first frame; it must not change mid-sequence.
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t bit_depth = 0;
  uint8_t transfer = 0;
  bool full_range = false;
  std::vector<double> lut;         // code value -> value SI/TI are computed on (already scaled to the output unit)
  std::vector<uint16_t> previous;  // the previous frame's luma code values, width x height
  std::vector<double> rows;        // three converted rows for the Sobel window
  uint64_t frames = 0;
  double si_max = kNaN;
  double ti_max = kNaN;
  double si_sum = 0.0;
  double ti_sum = 0.0;
  uint64_t ti_frames = 0;
  std::unique_ptr<flatbuffers::FlatBufferBuilder> last;  // the FrameScore of the last score() / finish() (rule 4)
};

// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): ovt_Metric is opaque to the ABI's callers.
ovt_Metric* handle(SiTiState* s) noexcept {
  return reinterpret_cast<ovt_Metric*>(s);
}
SiTiState* state(ovt_Metric* m) noexcept {
  return reinterpret_cast<SiTiState*>(m);
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

void build_lut(SiTiState& m) {
  const size_t n = size_t{1} << m.bit_depth;
  m.lut.resize(n);
  for (size_t code = 0; code < n; ++code) {
    if (m.options.definition_2023) {
      m.lut[code] = value_2023(static_cast<uint32_t>(code), m.bit_depth, m.full_range, m.transfer, m.options.pu21);
    } else {
      m.lut[code] = value_2008(static_cast<uint32_t>(code), m.bit_depth, m.full_range);
    }
  }
}

// Running population standard deviation of a stream of doubles, with a shift against cancellation.
struct Spread {
  double shift = 0.0;
  double sum = 0.0;
  double sum_sq = 0.0;
  uint64_t n = 0;
  void add(double v) noexcept {
    if (n == 0) {
      shift = v;
    }
    const double d = v - shift;
    sum += d;
    sum_sq += d * d;
    ++n;
  }
  [[nodiscard]] double stddev() const noexcept {
    const auto cnt = static_cast<double>(n);
    return std::sqrt(std::max(0.0, (sum_sq - (sum * sum / cnt)) / cnt));
  }
};

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): rows of the strided luma plane that the caller's
// checks validated (non-null, non-zero geometry).
void convert_row(const SiTiState& m, const ovt_MetricPlanes& p, uint32_t y, std::span<double> out) noexcept {
  const uint8_t* const row = p.data[0] + (static_cast<ptrdiff_t>(y) * p.stride_bytes[0]);
  for (uint32_t x = 0; x < m.width; ++x) {
    out[x] = m.lut[ovt::metrics::load_sample(row, x, p.sample_bytes)];
  }
}

void store_codes(const ovt_MetricPlanes& p, uint32_t w, uint32_t h, std::vector<uint16_t>& out) {
  out.resize(static_cast<size_t>(w) * h);
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t* const row = p.data[0] + (static_cast<ptrdiff_t>(y) * p.stride_bytes[0]);
    for (uint32_t x = 0; x < w; ++x) {
      out[(static_cast<size_t>(y) * w) + x] = static_cast<uint16_t>(ovt::metrics::load_sample(row, x, p.sample_bytes));
    }
  }
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

}  // namespace

namespace ovt::metrics {

namespace {

// SI of the frame in `p`: std of the Sobel magnitudes over the interior pixels (the 1-pixel border is excluded).
double frame_si(SiTiState& m, const ovt_MetricPlanes& p) {
  const uint32_t w = m.width;
  const uint32_t h = m.height;
  m.rows.resize(static_cast<size_t>(w) * 3);
  const std::span<double> all(m.rows);
  std::array<std::span<double>, 3> r = {all.subspan(0, w), all.subspan(w, w),
                                        all.subspan(2 * static_cast<size_t>(w), w)};
  Spread grad;
  convert_row(m, p, 0, r[0]);
  convert_row(m, p, 1, r[1]);
  for (uint32_t y = 1; y + 1 < h; ++y) {
    convert_row(m, p, y + 1, r[2]);
    for (uint32_t x = 1; x + 1 < w; ++x) {
      const double gx = (r[0][x + 1] - r[0][x - 1]) + (2.0 * (r[1][x + 1] - r[1][x - 1])) + (r[2][x + 1] - r[2][x - 1]);
      const double gy = (r[2][x - 1] - r[0][x - 1]) + (2.0 * (r[2][x] - r[0][x])) + (r[2][x + 1] - r[0][x + 1]);
      grad.add(std::sqrt((gx * gx) + (gy * gy)));
    }
    std::rotate(r.begin(), r.begin() + 1, r.end());
  }
  return grad.stddev();
}

// TI of the frame in `p` against `m.previous`: std of the sample differences over the whole frame.
double frame_ti(SiTiState& m, const ovt_MetricPlanes& p) {
  const uint32_t w = m.width;
  m.rows.resize(w);
  Spread diff;
  for (uint32_t y = 0; y < m.height; ++y) {
    convert_row(m, p, y, m.rows);
    const std::span<const uint16_t> prev = std::span<const uint16_t>(m.previous).subspan(static_cast<size_t>(y) * w, w);
    for (uint32_t x = 0; x < w; ++x) {
      diff.add(m.rows[x] - m.lut[prev[x]]);
    }
  }
  return diff.stddev();
}

ovt_Buffer si_ti_descriptor() noexcept {
  try {
    const auto& b = descriptor_bytes();
    return ovt_Buffer{b.data(), b.size()};
  } catch (...) {
    return ovt_Buffer{nullptr, 0};
  }
}

ovt_status si_ti_create(const char* options_json, ovt_Metric** out) noexcept {
  if (options_json == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;
  try {
    auto m = std::make_unique<SiTiState>();
    if (!parse_options(options_json, m->options)) {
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

void si_ti_destroy(ovt_Metric* m) noexcept {
  delete state(m);  // NOLINT(cppcoreguidelines-owning-memory): the ABI hands the instance over as a raw pointer
}

// The ABI's call rules for a NoReference metric: `ref` is NULL, `dist` is the picture. Only the luma plane is read.
ovt_status si_ti_score(ovt_Metric* handle_in, const ovt_MetricPlanes* ref, const ovt_MetricPlanes* dist, ovt_FrameId id,
                       ovt_Buffer* out) noexcept {
  SiTiState* const m = state(handle_in);
  if (m == nullptr || dist == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  (void)ref;
  *out = ovt_Buffer{nullptr, 0};
  if (!code_value_plane_ok(*dist) || dist->data[0] == nullptr || dist->width[0] < 3 || dist->height[0] < 3) {
    return OVT_E_INVALID_ARG;  // the Sobel window needs an interior pixel
  }
  const uint8_t transfer = dist->color.transfer;
  const bool full_range = dist->color.full_range != 0;
  if (m->frames != 0 && (m->width != dist->width[0] || m->height != dist->height[0] ||
                         m->bit_depth != dist->bit_depth || m->transfer != transfer || m->full_range != full_range)) {
    return OVT_E_INVALID_ARG;  // the stream's format must not change mid-sequence
  }
  try {
    if (m->frames == 0) {
      m->width = dist->width[0];
      m->height = dist->height[0];
      m->bit_depth = dist->bit_depth;
      m->transfer = transfer;
      m->full_range = full_range;
      build_lut(*m);
    }
    // 2008 is on the 8-bit scale as it stands; 2023 is on [0,1] and reported on the 0..255 scale (siti.py l. 514-519).
    const double unit = m->options.definition_2023 ? 255.0 : 1.0;
    const double si = frame_si(*m, *dist) * unit;
    const double ti = m->frames == 0 ? kNaN : frame_ti(*m, *dist) * unit;
    store_codes(*dist, m->width, m->height, m->previous);

    m->si_max = m->frames == 0 ? si : std::max(m->si_max, si);
    m->si_sum += si;
    if (m->frames != 0) {
      m->ti_max = m->ti_frames == 0 ? ti : std::max(m->ti_max, ti);
      m->ti_sum += ti;
      ++m->ti_frames;
    }
    ++m->frames;

    auto fbb = std::make_unique<flatbuffers::FlatBufferBuilder>(256);
    const ovt::fb::FrameId fid(id.decode_index, id.display_index);
    const auto vec = fbb->CreateVector(std::vector<double>{si, ti});
    fbb->Finish(ovt::fb::CreateFrameScore(*fbb, &fid, vec));
    m->last = std::move(fbb);
    *out = ovt_Buffer{m->last->GetBufferPointer(), m->last->GetSize()};
    return OVT_OK;
  } catch (const std::bad_alloc&) {
    return OVT_E_NOMEM;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

ovt_status si_ti_finish(ovt_Metric* handle_in, ovt_Buffer* out) noexcept {
  SiTiState* const m = state(handle_in);
  if (m == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (m->frames == 0) {
    return OVT_OK;  // nothing scored, nothing to report
  }
  try {
    // The sequence score: a FrameScore without `frame` (#394 point 2). TI has no value for the first frame, so a
    // one-frame sequence has no TI maximum or mean.
    auto fbb = std::make_unique<flatbuffers::FlatBufferBuilder>(256);
    const double ti_mean = m->ti_frames == 0 ? kNaN : m->ti_sum / static_cast<double>(m->ti_frames);
    const std::vector<double> values = {m->si_max, m->ti_max, m->si_sum / static_cast<double>(m->frames), ti_mean};
    const auto vec = fbb->CreateVector(values);
    fbb->Finish(ovt::fb::CreateFrameScore(*fbb, nullptr, vec));
    m->last = std::move(fbb);
    *out = ovt_Buffer{m->last->GetBufferPointer(), m->last->GetSize()};
    return OVT_OK;
  } catch (const std::bad_alloc&) {
    return OVT_E_NOMEM;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

const ovt_MetricApi kSiTiApi = {sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, si_ti_descriptor,
                                si_ti_create,          si_ti_destroy,          si_ti_score,
                                si_ti_finish};

}  // namespace

const ovt_MetricApi* si_ti_metric_api() noexcept {
  return &kSiTiApi;
}

}  // namespace ovt::metrics
