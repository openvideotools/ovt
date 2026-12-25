// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The `de_itp` metric (chapter 9 §9.4.10, §9.2.5 (f); WI-4.301) behind ovt_metric_v1: ΔE-ITP of ITU-R BT.2124 per
// pixel from the ICtCp domain planes of the reference and the distorted picture.
//
//   options  {"map_block": 8|16|32|64|null}
//   values (per frame) = [mean, p95, max]   lower is better
//   values (finish)    = none               (sequence pooling is WI-3.311)
//
// ΔE_ITP = 720·sqrt(ΔI² + 0.25·ΔCt² + ΔCp²) (BT.2124 Eq. 1, T = 0.5·Ct) in double per pixel; mean is the double sum
// in raster order over the pixel count; p95 is the 95th percentile with linear interpolation between order
// statistics (NumPy's default, h = (n − 1)·0.95), as §9.8 uses for pooled percentiles; max the largest value.
// The map is the block mean of ΔE (§9.4.7), component 3 (combined), value_kind 1 (lower is better).
// SPEC-ASSUMPTION(#1542): the p95 rule is §9.8's; the map's <component> field is "itp".

#include "metrics/kernels/de_itp.h"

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
#include <string>
#include <vector>

#include "metrics/kernels/map_sink.h"
#include "metrics/normalize/domain.h"
#include "ovt_metrics_generated.h"

namespace {

// The largest ΔE-ITP: I ∈ [0, 1] and Ct, Cp ∈ [−0.5, 0.5] give 720·sqrt(1 + 0.25 + 1).
constexpr double kRangeMax = 1080.0;

struct Options {
  uint32_t map_block = 0;  // 0 = no maps
};

bool parse_options(const char* text, Options& out) {
  const auto j = nlohmann::json::parse(text, nullptr, false);
  if (!j.is_object()) {
    return false;
  }
  for (const auto& [key, value] : j.items()) {
    if (key != "map_block") {
      return false;  // rule 6: unknown keys are rejected
    }
    if (value.is_null()) {
      out.map_block = 0;
      continue;
    }
    const int64_t b = value.is_number_integer() ? value.get<int64_t>() : 0;
    if (b != 8 && b != 16 && b != 32 && b != 64) {
      return false;
    }
    out.map_block = static_cast<uint32_t>(b);
  }
  return true;
}

const std::vector<uint8_t>& descriptor_bytes() {
  static const std::vector<uint8_t> bytes = [] {
    flatbuffers::FlatBufferBuilder fbb(1024);
    const auto id = fbb.CreateString("de_itp");
    const auto name = fbb.CreateString("ΔE-ITP");
    const auto outputs = fbb.CreateVectorOfStrings(std::vector<std::string>{"mean", "p95", "max", "map"});
    const auto license = fbb.CreateString("LGPL-2.1-or-later");
    const auto version = fbb.CreateString("de_itp 1.0");
    ovt::fb::MetricDescriptorBuilder d(fbb);
    d.add_id(id);
    d.add_display_name(name);
    d.add_kind(ovt::fb::MetricKind::FullReference);
    d.add_domain(ovt::fb::WorkingDomain::ICtCp);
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

// The instance behind the opaque ovt_Metric* of the ABI (psnr_metric.cpp owns the name ovt_Metric).
struct DeItpState {
  Options options;
  std::vector<double> de;                                // ΔE of every pixel of the current frame, raster order
  std::unique_ptr<flatbuffers::FlatBufferBuilder> last;  // the FrameScore of the last score() (rule 4)
};

// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): ovt_Metric is opaque to the ABI's callers.
ovt_Metric* handle(DeItpState* s) noexcept {
  return reinterpret_cast<ovt_Metric*>(s);
}
DeItpState* state(ovt_Metric* m) noexcept {
  return reinterpret_cast<DeItpState*>(m);
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

bool plane_ok(const ovt_MetricPlanes& p) {
  return p.struct_size >= sizeof(ovt_MetricPlanes) && p.planes == 3 && p.domain == OVT_METRIC_DOMAIN_ICTCP &&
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

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): rows of the strided planes pair_ok() validated.
std::array<double, 3> itp_at(const ovt_MetricPlanes& m, uint32_t x, uint32_t y) {
  std::array<double, 3> v{};
  for (uint8_t p = 0; p < 3; ++p) {
    float f = 0.0F;
    std::memcpy(&f, m.data[p] + (static_cast<ptrdiff_t>(y) * m.stride_bytes[p]) + (static_cast<ptrdiff_t>(x) * 4),
                sizeof f);
    v.at(p) = static_cast<double>(f);
  }
  return v;
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

// The p-quantile of `v` (destroys its order) with linear interpolation between order statistics.
double quantile_linear(std::vector<double>& v, double p) {
  const double h = static_cast<double>(v.size() - 1) * p;
  const auto lo = static_cast<size_t>(std::floor(h));
  std::nth_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(lo), v.end());
  const double a = v[lo];
  if (lo + 1 >= v.size()) {
    return a;
  }
  const double b = *std::min_element(v.begin() + static_cast<ptrdiff_t>(lo) + 1, v.end());
  return a + ((h - static_cast<double>(lo)) * (b - a));
}

// "de_itp/itp/<decode_index:06>/<B>" (§9.4.7).
std::string blob_id(int32_t decode_index, uint32_t block) {
  std::string num = std::to_string(decode_index);
  if (num.size() < 6) {
    num.insert(0, 6 - num.size(), '0');
  }
  return "de_itp/itp/" + num + "/" + std::to_string(block);
}

// Block means of de (w x h, raster order) over a B-sample grid; edge blocks use the samples that exist.
std::vector<float> block_means(const std::vector<double>& de, uint32_t w, uint32_t h, uint32_t block,
                               uint32_t& blocks_w, uint32_t& blocks_h) {
  blocks_w = (w + block - 1) / block;
  blocks_h = (h + block - 1) / block;
  std::vector<double> sum(static_cast<size_t>(blocks_w) * blocks_h, 0.0);
  std::vector<uint32_t> count(sum.size(), 0);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const size_t i = (static_cast<size_t>(y / block) * blocks_w) + (x / block);
      sum[i] += de[(static_cast<size_t>(y) * w) + x];
      ++count[i];
    }
  }
  std::vector<float> out(sum.size());
  for (size_t i = 0; i < sum.size(); ++i) {
    out[i] = static_cast<float>(sum[i] / static_cast<double>(count[i]));  // every block holds a sample
  }
  return out;
}

}  // namespace

namespace ovt::metrics {

namespace {

ovt_Buffer de_itp_descriptor() noexcept {
  try {
    const auto& b = descriptor_bytes();
    return ovt_Buffer{b.data(), b.size()};
  } catch (...) {
    return ovt_Buffer{nullptr, 0};
  }
}

ovt_status de_itp_create(const char* options_json, ovt_Metric** out) noexcept {
  if (options_json == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;
  try {
    auto m = std::make_unique<DeItpState>();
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

void de_itp_destroy(ovt_Metric* m) noexcept {
  delete state(m);  // NOLINT(cppcoreguidelines-owning-memory): the ABI hands the instance over as a raw pointer
}

ovt_status de_itp_score(ovt_Metric* handle_in, const ovt_MetricPlanes* ref, const ovt_MetricPlanes* dist,
                        ovt_FrameId id, ovt_Buffer* out) noexcept {
  DeItpState* const st = state(handle_in);
  if (st == nullptr || ref == nullptr || dist == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  if (!pair_ok(*ref, *dist)) {
    return OVT_E_INVALID_ARG;
  }
  try {
    const uint32_t w = ref->width[0];
    const uint32_t h = ref->height[0];
    st->de.resize(static_cast<size_t>(w) * h);
    double sum = 0.0;
    double max = 0.0;
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        const double v = delta_e_itp(itp_at(*ref, x, y), itp_at(*dist, x, y));
        st->de[(static_cast<size_t>(y) * w) + x] = v;
        sum += v;
        max = std::max(max, v);
      }
    }
    const double mean = sum / static_cast<double>(st->de.size());

    MapSink* const sink = map_sink();
    const bool mapped = sink != nullptr && st->options.map_block != 0;
    if (mapped) {  // before the percentile reorders st->de
      uint32_t bw = 0;
      uint32_t bh = 0;
      const std::vector<float> means = block_means(st->de, w, h, st->options.map_block, bw, bh);
      sink->put(blob_id(id.decode_index, st->options.map_block),
                encode_ovtmap(bw, bh, static_cast<uint16_t>(st->options.map_block), 3, 1, 0.0F,
                              std::numeric_limits<float>::quiet_NaN(), means));
    }
    const double p95 = quantile_linear(st->de, 0.95);

    auto fbb = std::make_unique<flatbuffers::FlatBufferBuilder>(256);
    const ovt::fb::FrameId fid(id.decode_index, id.display_index);
    const auto vec = fbb->CreateVector(std::vector<double>{mean, p95, max});
    const auto blob = mapped ? fbb->CreateString(blob_id(id.decode_index, st->options.map_block))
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

ovt_status de_itp_finish(ovt_Metric* m, ovt_Buffer* out) noexcept {
  if (m == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};  // no sequence score: pooling of the per-frame series is WI-3.311
  return OVT_OK;
}

const ovt_MetricApi kDeItpApi = {sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, de_itp_descriptor, de_itp_create,
                                 de_itp_destroy,        de_itp_score,           de_itp_finish};

}  // namespace

const ovt_MetricApi* de_itp_metric_api() noexcept {
  return &kDeItpApi;
}

}  // namespace ovt::metrics
