// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Temporal alignment (chapter 9 §9.3.1; WI-3.304).

#include "metrics/align/temporal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

namespace ovt::metrics::align {
namespace {

constexpr uint32_t kMinPairs = 8;                                // N_o >= 8, else the candidate is skipped
constexpr int kGopSearchFrames = 3;                              // K for per-GOP re-alignment (step 7)
constexpr uint32_t kGopProbeFrames = 60;                         // P = min(GOP length, 60)
constexpr std::array<int, 5> kDriftPer1000 = {0, -1, 1, -2, 2};  // 0 first: a tie keeps the no-drift candidate

// Lazily fetched signatures of one stream and their squared norms.
class SigCache {
 public:
  explicit SigCache(const SignatureSource& src)
      : src_(src), sig_(src.count), norm2_(src.count), loaded_(src.count, false) {}

  // Loads [lo, hi) clamped to [0, count).
  Result<void> fetch(int64_t lo, int64_t hi) {
    lo = std::max<int64_t>(lo, 0);
    hi = std::min<int64_t>(hi, src_.count);
    for (int64_t i = lo; i < hi; ++i) {
      const auto k = static_cast<size_t>(i);
      if (loaded_[k]) {
        continue;
      }
      if (!src_.get) {
        return Result<void>::error(OVT_E_INVALID_ARG, "temporal alignment: no signature source");
      }
      auto s = src_.get(static_cast<uint32_t>(i));
      if (!s) {
        return Result<void>::error(s.status(), s.message());
      }
      sig_[k] = s.value();
      double n2 = 0.0;
      for (const float v : sig_[k]) {
        n2 += static_cast<double>(v) * static_cast<double>(v);
      }
      norm2_[k] = n2;
      loaded_[k] = true;
    }
    return Result<void>::ok();
  }

  [[nodiscard]] const Signature& sig(int64_t i) const { return sig_[static_cast<size_t>(i)]; }
  [[nodiscard]] double norm2(int64_t i) const { return norm2_[static_cast<size_t>(i)]; }
  [[nodiscard]] uint32_t count() const noexcept { return src_.count; }

 private:
  const SignatureSource& src_;
  std::vector<Signature> sig_;
  std::vector<double> norm2_;
  std::vector<bool> loaded_;
};

// NCC(a, b) = Σ a·b / sqrt(Σ a² · Σ b²); 0 when either norm is 0.
double ncc(const SigCache& dist, int64_t i, const SigCache& ref, int64_t j) {
  const double denom = std::sqrt(dist.norm2(i) * ref.norm2(j));
  if (!(denom > 0.0)) {
    return 0.0;
  }
  double dot = 0.0;
  const Signature& a = dist.sig(i);
  const Signature& b = ref.sig(j);
  for (size_t k = 0; k < kSignatureSize; ++k) {
    dot += static_cast<double>(a[k]) * static_cast<double>(b[k]);
  }
  return dot / denom;
}

struct Window {  // loaded index windows: dist [0, dist_hi) and ref [ref_lo, ref_hi)
  int64_t dist_lo = 0, dist_hi = 0, ref_lo = 0, ref_hi = 0;
};

// S(o) (with drift d per 1000 frames when d != 0): the mean NCC over the dist frames whose reference partner lies
// inside the window. nullopt when fewer than `min_pairs` pairs exist.
std::optional<double> score(const SigCache& dist, const SigCache& ref, const Window& w, int o, int d,
                            uint32_t min_pairs) {
  double sum = 0.0;
  uint32_t n = 0;
  for (int64_t i = w.dist_lo; i < w.dist_hi; ++i) {
    const int64_t j = (d == 0 ? i : std::llround(static_cast<double>(i) * (1.0 + d / 1000.0))) + o;
    if (j < w.ref_lo || j >= w.ref_hi) {
      continue;
    }
    sum += ncc(dist, i, ref, j);
    ++n;
  }
  if (n < min_pairs || n == 0) {
    return std::nullopt;
  }
  return sum / static_cast<double>(n);
}

struct Candidate {
  int offset = 0;
  int drift = 0;
  double score = 0.0;
};

struct Search {
  std::vector<Candidate> per_offset;  // the best (offset, drift) per offset
  bool any_nonzero = false;           // some S(o) != 0
};

Search search_offsets(const SigCache& dist, const SigCache& ref, const Window& w, int o_lo, int o_hi, bool drift,
                      uint32_t min_pairs) {
  Search out;
  for (int o = o_lo; o <= o_hi; ++o) {
    std::optional<Candidate> best;
    for (const int d : kDriftPer1000) {
      if (d != 0 && !drift) {
        continue;
      }
      const auto s = score(dist, ref, w, o, d, min_pairs);
      if (s && (!best || *s > best->score)) {
        best = Candidate{o, d, *s};
      }
    }
    if (best) {
      out.any_nonzero = out.any_nonzero || best->score != 0.0;
      out.per_offset.push_back(*best);
    }
  }
  return out;
}

// argmax with a tie going to the smaller |offset|, then the smaller offset; second = best of the others.
struct Verdict {
  Candidate best;
  double second = 0.0;
  bool has_second = false;
};

std::optional<Verdict> decide(const Search& s) {
  if (s.per_offset.empty() || !s.any_nonzero) {
    return std::nullopt;
  }
  const auto better = [](const Candidate& a, const Candidate& b) {
    if (a.score != b.score) {
      return a.score > b.score;
    }
    if (std::abs(a.offset) != std::abs(b.offset)) {
      return std::abs(a.offset) < std::abs(b.offset);
    }
    return a.offset < b.offset;
  };
  Verdict v;
  v.best = s.per_offset.front();
  for (const Candidate& c : s.per_offset) {
    if (better(c, v.best)) {
      v.best = c;
    }
  }
  for (const Candidate& c : s.per_offset) {
    if (c.offset != v.best.offset && (!v.has_second || c.score > v.second)) {
      v.second = c.score;
      v.has_second = true;
    }
  }
  return v;
}

// SPEC-ASSUMPTION(#1210): segments content and the per-GOP window as proposed in the issue.
// Step 7: one segment per reference RAP, searched over o_prev ± 3 against the first min(GOP, 60) reference frames.
Result<void> realign_gops(const TemporalConfig& cfg, const TemporalInputs& in, SigCache& ref, SigCache& dist,
                          int first_offset, std::vector<std::pair<int, int>>& segments) {
  segments.emplace_back(0, first_offset);
  int prev = first_offset;
  const auto& raps = in.ref_rap_display_indices;
  for (size_t k = 0; k < raps.size(); ++k) {
    const uint32_t r = raps[k];
    if (r == 0 || r >= ref.count()) {
      continue;
    }
    const uint32_t next = k + 1 < raps.size() ? std::min(raps[k + 1], ref.count()) : ref.count();
    if (next <= r) {
      continue;
    }
    const uint32_t len = std::min(next - r, kGopProbeFrames);
    Window w;
    w.ref_lo = r;
    w.ref_hi = static_cast<int64_t>(r) + len;
    w.dist_lo = std::max<int64_t>(0, w.ref_lo - (prev + kGopSearchFrames));
    w.dist_hi = std::min<int64_t>(dist.count(), w.ref_hi - (prev - kGopSearchFrames));
    if (w.dist_hi <= w.dist_lo) {
      continue;
    }
    if (auto st = ref.fetch(w.ref_lo, w.ref_hi); !st) {
      return st;
    }
    if (auto st = dist.fetch(w.dist_lo, w.dist_hi); !st) {
      return st;
    }
    const Search s =
        search_offsets(dist, ref, w, prev - kGopSearchFrames, prev + kGopSearchFrames, false, std::min(kMinPairs, len));
    const auto v = decide(s);
    if (!v) {
      continue;  // flat or too short: keep the previous offset
    }
    const double conf = v->has_second ? v->best.score - v->second : 0.0;
    if (conf >= cfg.min_confidence && v->best.offset != prev) {
      prev = v->best.offset;
      segments.emplace_back(static_cast<int>(r), prev);
    }
  }
  return Result<void>::ok();
}

std::string low_confidence_message(const AlignmentReport& r, double min_confidence) {
  std::ostringstream os;
  os << "alignment confidence " << std::fixed << std::setprecision(3) << r.confidence << " below " << std::defaultfloat
     << min_confidence << "; using offset " << r.offset_frames;
  return os.str();
}

// SPEC-ASSUMPTION(#1210): VQ-ALIGN-0004 (Reviewer D, ruling 4) is the temporal-offset warning: raised in auto mode
// for a non-zero offset (status ok or low_confidence) and for each segment whose offset differs from the previous
// one; never in fixed mode or for undetermined. VQ-ALIGN-0002 stays the spatial-shift code (§9.3.2).
AlignDiagnostic offset_diagnostic(int offset) {
  const std::string o = std::to_string(offset);
  return {"VQ-ALIGN-0004", 1,
          "distorted stream is offset by " + o + " frames (dist frame i <-> ref frame i + " + o + ")"};
}

std::vector<AlignDiagnostic> diagnostics_of(const AlignmentReport& r, double min_confidence) {
  std::vector<AlignDiagnostic> out;
  if (r.status == "low_confidence") {
    out.push_back({"VQ-ALIGN-0001", 1, low_confidence_message(r, min_confidence)});
  }
  if (r.status == "fixed" || r.status == "undetermined") {
    return out;
  }
  if (r.offset_frames != 0) {
    out.push_back(offset_diagnostic(r.offset_frames));
  }
  for (size_t i = 1; i < r.segments.size(); ++i) {
    if (r.segments[i].second != r.segments[i - 1].second) {
      out.push_back(offset_diagnostic(r.segments[i].second));
    }
  }
  return out;
}

}  // namespace

Result<TemporalConfig> temporal_config_from_json(const nlohmann::json& resolved) {
  try {
    const auto& t = resolved.at("temporal");
    TemporalConfig c;
    c.fixed = t.at("mode").get<std::string>() == "fixed";
    c.offset_frames = t.at("offset_frames").get<int>();
    c.search_frames = t.at("search_frames").get<int>();
    c.probe_frames = t.at("probe_frames").get<int>();
    c.drift_search = t.at("drift_search").get<bool>();
    c.min_confidence = t.at("min_confidence").get<double>();
    c.realign_per_gop = t.at("realign_per_gop").get<bool>();
    return Result<TemporalConfig>::ok(c);
  } catch (const nlohmann::json::exception& e) {
    return Result<TemporalConfig>::error(OVT_E_INVALID_ARG, std::string("temporal configuration: ") + e.what());
  }
}

Result<void> align_temporal(const TemporalConfig& config, const TemporalInputs& inputs, AlignmentReport& report,
                            std::vector<AlignDiagnostic>& diagnostics) {
  AlignmentReport out = report;
  out.ref_frames = inputs.ref.count;
  out.dist_frames = inputs.dist.count;
  out.segments.clear();
  out.drift_per_1000 = 0.0;
  out.confidence = 0.0;
  out.best_score = 0.0;
  out.second_score = 0.0;
  if (config.fixed) {  // step 8: --align N / --align none
    out.status = "fixed";
    out.offset_frames = config.offset_frames;
    for (auto& d : diagnostics_of(out, config.min_confidence)) {
      diagnostics.push_back(std::move(d));
    }
    report = out;
    return Result<void>::ok();
  }
  if (config.search_frames < 0 || config.probe_frames < 1) {
    return Result<void>::error(OVT_E_INVALID_ARG, "temporal alignment: search_frames/probe_frames out of range");
  }
  SigCache ref(inputs.ref);
  SigCache dist(inputs.dist);
  // Step 1: the first P reference frames and the first P + 2K distorted frames.
  const int64_t k = config.search_frames;
  Window w;
  w.ref_hi = std::min<int64_t>(config.probe_frames, inputs.ref.count);
  w.dist_hi = std::min<int64_t>(config.probe_frames + 2 * k, inputs.dist.count);
  if (auto st = ref.fetch(0, w.ref_hi); !st) {
    return st;
  }
  if (auto st = dist.fetch(0, w.dist_hi); !st) {
    return st;
  }
  // Steps 3 to 6.
  const Search s =
      search_offsets(dist, ref, w, static_cast<int>(-k), static_cast<int>(k), config.drift_search, kMinPairs);
  const auto v = decide(s);
  out.offset_frames = 0;
  if (!v) {
    out.status = "undetermined";  // static content: S ≡ 0, or no candidate has enough frame pairs
  } else {
    out.offset_frames = v->best.offset;
    out.drift_per_1000 = v->best.drift;
    out.best_score = v->best.score;
    out.second_score = v->has_second ? v->second : 0.0;
    // SPEC-ASSUMPTION(#1210): with a single candidate offset there is no o₂; the confidence is 0 (never trusted).
    out.confidence = v->has_second ? std::max(0.0, v->best.score - v->second) : 0.0;
    out.status = out.confidence < config.min_confidence ? "low_confidence" : "ok";
  }
  // Step 7.
  if (config.realign_per_gop) {
    if (auto st = realign_gops(config, inputs, ref, dist, out.offset_frames, out.segments); !st) {
      return st;
    }
  }
  for (auto& d : diagnostics_of(out, config.min_confidence)) {
    diagnostics.push_back(std::move(d));
  }
  report = std::move(out);
  return Result<void>::ok();
}

void write_back_offset(nlohmann::json& resolved, const AlignmentReport& report) {
  resolved["temporal"]["offset_frames"] = report.offset_frames;
}

}  // namespace ovt::metrics::align
