// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Aligning state on two FrameSources (see align_inputs.h).

#include "metrics/host/align_inputs.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <utility>

#include "metrics/align/crop_detect.h"
#include "metrics/align/signature.h"
#include "metrics/align/spatial.h"
#include "metrics/host/frame_source.h"
#include "metrics/normalize/pipeline.h"

namespace ovt::metrics {
namespace {

template <typename T>
Result<T> cancelled_error() {
  return Result<T>::error(OVT_E_CANCELLED, "cancelled");
}

// The crop the job applies before the alignment looks at a picture: the container crop (when honoured) and the
// user rectangle of that stream, if any.
struct StreamCrop {
  bool honour_container = true;
  std::optional<Rect> user;
};

std::optional<Rect> rect_of(const nlohmann::json& j) {
  if (!j.is_object()) {
    return std::nullopt;
  }
  return Rect{j.value("x", 0), j.value("y", 0), j.value("w", 0), j.value("h", 0)};
}

// One stream's pictures, signatures memoised so that the spatial search reuses the temporal search's.
class AlignStream {
 public:
  AlignStream(FrameSource& src, StreamCrop crop, const std::function<bool()>& cancelled)
      : src_(src), crop_(crop), cancelled_(cancelled) {}

  [[nodiscard]] uint32_t count() const noexcept { return static_cast<uint32_t>(src_.info().frame_count); }
  [[nodiscard]] FrameSource& source() noexcept { return src_; }
  void set_user_crop(std::optional<Rect> r) { crop_.user = r; }

  // The picture at `i` with the stream crop applied; `keep` holds the decoded picture alive.
  [[nodiscard]] Result<PictureView> cropped(uint32_t i, SourcePicture& keep, bool with_user_crop = true) {
    if (cancelled_ && cancelled_()) {
      return cancelled_error<PictureView>();
    }
    Result<SourcePicture> pic = src_.picture(i);
    if (!pic) {
      return Result<PictureView>::error(pic.status(), pic.message());
    }
    keep = std::move(pic.value());
    return crop_picture(keep.view, crop_.honour_container, with_user_crop ? crop_.user : std::nullopt);
  }

  [[nodiscard]] Result<align::Signature> signature(uint32_t i) {
    if (const auto it = memo_.find(i); it != memo_.end()) {
      return Result<align::Signature>::ok(it->second);
    }
    SourcePicture keep;
    Result<PictureView> view = cropped(i, keep);
    if (!view) {
      return Result<align::Signature>::error(view.status(), view.message());
    }
    Result<align::Signature> sig = align::compute_signature(view.value());
    if (sig) {
      memo_.emplace(i, sig.value());
    }
    return sig;
  }

  [[nodiscard]] bool has_signature(uint32_t i) const { return memo_.contains(i); }

  [[nodiscard]] align::SignatureSource signature_source(uint32_t limit) {
    align::SignatureSource s;
    s.count = std::min(limit, count());
    s.get = [this](uint32_t i) { return signature(i); };
    return s;
  }

 private:
  FrameSource& src_;
  StreamCrop crop_;
  const std::function<bool()>& cancelled_;
  std::map<uint32_t, align::Signature> memo_;
};

// NCC(a, b) = Σ a·b / sqrt(Σ a² · Σ b²), 0 when either norm is 0 (§9.3.1, the per-pair score of the search).
double ncc(const align::Signature& a, const align::Signature& b) {
  double ab = 0.0;
  double aa = 0.0;
  double bb = 0.0;
  for (size_t k = 0; k < a.size(); ++k) {
    ab += static_cast<double>(a[k]) * static_cast<double>(b[k]);
    aa += static_cast<double>(a[k]) * static_cast<double>(a[k]);
    bb += static_cast<double>(b[k]) * static_cast<double>(b[k]);
  }
  return aa > 0.0 && bb > 0.0 ? ab / std::sqrt(aa * bb) : 0.0;
}

int64_t ref_index_of(int64_t dist_index, const AlignmentReport& report) {
  const double d = report.drift_per_1000;
  const int64_t scaled = d == 0.0 ? dist_index : std::llround(static_cast<double>(dist_index) * (1.0 + d / 1000.0));
  return scaled + report.offset_frames;
}

// §9.3.2 "Crop detection" on the first 16 pictures of one stream (container crop only: the detected rectangle is
// relative to the container-cropped picture, like crop.ref / crop.dist).
Result<Rect> detect_crop(AlignStream& s) {
  const uint32_t n = std::min<uint32_t>(16, s.count());
  std::vector<SourcePicture> keep(n);
  std::vector<align::LumaPlane> planes;
  planes.reserve(n);
  uint8_t depth = 8;
  uint8_t chroma = 3;
  for (uint32_t i = 0; i < n; ++i) {
    Result<PictureView> v = s.cropped(i, keep[i], false);
    if (!v) {
      return Result<Rect>::error(v.status(), v.message());
    }
    depth = v.value().bit_depth;
    chroma = v.value().chroma_format;
    planes.push_back(align::luma_of(v.value()));
  }
  return align::detect_letterbox(planes, depth, chroma);
}

bool is_full_frame(const Rect& r, const FrameSourceInfo& info) {
  return r.x == 0 && r.y == 0 && static_cast<uint32_t>(r.w) == info.width && static_cast<uint32_t>(r.h) == info.height;
}

// The window a stream is scored on after crop detection: the crop rectangle if it has one, else the whole picture.
std::pair<int, int> window_size(const nlohmann::json& crop, const char* key, const FrameSourceInfo& info) {
  if (const std::optional<Rect> r = rect_of(crop.value(key, nlohmann::json()))) {
    return {r->w, r->h};
  }
  return {static_cast<int>(info.width), static_cast<int>(info.height)};
}

Result<void> run_crop_detection(AlignStream& ref, AlignStream& dist, nlohmann::json& resolved, AlignmentReport& report,
                                std::vector<align::AlignDiagnostic>& diagnostics) {
  nlohmann::json& crop = resolved["crop"];
  if (!crop.value("auto_detect", false)) {
    return Result<void>::ok();
  }
  Result<Rect> r = detect_crop(ref);
  if (!r) {
    return Result<void>::error(r.status(), "reference crop detection: " + r.message());
  }
  Result<Rect> d = detect_crop(dist);
  if (!d) {
    return Result<void>::error(d.status(), "distorted crop detection: " + d.message());
  }
  report.ref_crop_detected = r.value();
  report.dist_crop_detected = d.value();
  if (!crop.value("auto_apply", false)) {
    return Result<void>::ok();
  }
  // SPEC-ASSUMPTION(#1389): auto_apply fills crop.ref / crop.dist only where the user gave no rectangle, and only
  // when a border was found; a user rectangle always wins over the detected one.
  const auto apply = [&crop](const char* key, const Rect& found, const FrameSourceInfo& info, AlignStream& s) {
    if (rect_of(crop.value(key, nlohmann::json())) || is_full_frame(found, info)) {
      return false;
    }
    crop[key] = nlohmann::json{{"h", found.h}, {"w", found.w}, {"x", found.x}, {"y", found.y}};
    s.set_user_crop(found);
    return true;
  };
  const bool applied_ref = apply("ref", r.value(), ref.source().info(), ref);
  const bool applied_dist = apply("dist", d.value(), dist.source().info(), dist);
  // SPEC-ASSUMPTION(#1444): when an auto-applied crop leaves the two windows at different sizes, the §9.2.4 scale step
  // rescales the distorted picture to the reference, which changes every score: say so once (VQ-ALIGN-0005).
  const auto [rw, rh] = window_size(crop, "ref", ref.source().info());
  const auto [dw, dh] = window_size(crop, "dist", dist.source().info());
  if ((applied_ref || applied_dist) && (rw != dw || rh != dh)) {
    diagnostics.push_back({"VQ-ALIGN-0005", 1,
                           "auto-applied crops differ in size: reference " + std::to_string(rw) + "x" +
                               std::to_string(rh) + ", distorted " + std::to_string(dw) + "x" + std::to_string(dh) +
                               "; the distorted picture is rescaled to the reference"});
  }
  return Result<void>::ok();
}

// The (ref, dist) display indices the spatial search may use: the pairs at the chosen alignment whose signatures
// the temporal search computed, or the first probe_frames pairs when it did not run (fixed offset).
std::vector<std::pair<uint32_t, uint32_t>> spatial_candidates(AlignStream& ref, AlignStream& dist,
                                                              const AlignmentReport& report, uint32_t probe) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  bool any_memo = false;
  for (uint32_t i = 0; i < dist.count(); ++i) {
    any_memo = any_memo || dist.has_signature(i);
  }
  for (uint32_t i = 0; i < dist.count(); ++i) {
    const int64_t j = ref_index_of(i, report);
    if (j < 0 || j >= ref.count()) {
      continue;
    }
    const auto r = static_cast<uint32_t>(j);
    if (any_memo ? (dist.has_signature(i) && ref.has_signature(r)) : out.size() < probe) {
      out.emplace_back(r, i);
    }
  }
  return out;
}

Result<void> run_spatial(AlignStream& ref, AlignStream& dist, const nlohmann::json& resolved, AlignmentReport& report,
                         std::vector<align::AlignDiagnostic>& diagnostics, uint32_t probe) {
  Result<align::SpatialConfig> sc = align::spatial_config_from_json(resolved);
  if (!sc) {
    return Result<void>::error(sc.status(), sc.message());
  }
  if (!sc.value().search) {
    return Result<void>::ok();
  }
  const std::vector<std::pair<uint32_t, uint32_t>> cand = spatial_candidates(ref, dist, report, probe);
  std::vector<double> scores;
  scores.reserve(cand.size());
  for (const auto& [r, i] : cand) {
    Result<align::Signature> a = ref.signature(r);
    if (!a) {
      return Result<void>::error(a.status(), a.message());
    }
    Result<align::Signature> b = dist.signature(i);
    if (!b) {
      return Result<void>::error(b.status(), b.message());
    }
    scores.push_back(ncc(a.value(), b.value()));
  }
  const std::vector<uint32_t> best = align::select_best_pairs(scores, 8);
  std::vector<SourcePicture> keep(2 * best.size());
  std::vector<align::FramePair> pairs;
  pairs.reserve(best.size());
  uint8_t chroma = 0;
  for (size_t k = 0; k < best.size(); ++k) {
    const auto& [r, i] = cand[best[k]];
    Result<PictureView> rv = ref.cropped(r, keep[2 * k]);
    if (!rv) {
      return Result<void>::error(rv.status(), rv.message());
    }
    Result<PictureView> dv = dist.cropped(i, keep[(2 * k) + 1]);
    if (!dv) {
      return Result<void>::error(dv.status(), dv.message());
    }
    chroma = rv.value().chroma_format;
    pairs.push_back({align::luma_of(rv.value()), align::luma_of(dv.value())});
  }
  if (const Result<void> s = align::align_spatial(sc.value(), pairs, report, diagnostics, chroma); !s) {
    return Result<void>::error(s.status(), "spatial alignment: " + s.message());
  }
  return Result<void>::ok();
}

}  // namespace

Result<void> align_inputs(FrameSource& ref, FrameSource& dist, nlohmann::json& resolved, AlignmentReport& report,
                          std::vector<align::AlignDiagnostic>& diagnostics, const std::function<bool()>& cancelled) {
  const nlohmann::json& crop = resolved.at("crop");
  const bool honour = crop.value("honour_container_crop", true);
  AlignStream rs(ref, {honour, rect_of(crop.value("ref", nlohmann::json()))}, cancelled);
  AlignStream ds(dist, {honour, rect_of(crop.value("dist", nlohmann::json()))}, cancelled);
  if (Result<void> c = run_crop_detection(rs, ds, resolved, report, diagnostics); !c) {
    return c;
  }
  Result<align::TemporalConfig> temporal = align::temporal_config_from_json(resolved);
  if (!temporal) {
    return Result<void>::error(temporal.status(), temporal.message());
  }
  const align::TemporalConfig& tc = temporal.value();
  if (!tc.fixed) {
    align::TemporalInputs inputs;
    // Per-GOP re-alignment scores every GOP, so it may read signatures anywhere in the streams (§9.3.1 step 7).
    const auto window = static_cast<uint32_t>(tc.probe_frames + (2 * tc.search_frames));
    inputs.ref = rs.signature_source(tc.realign_per_gop ? rs.count() : static_cast<uint32_t>(tc.probe_frames));
    inputs.dist = ds.signature_source(tc.realign_per_gop ? ds.count() : window);
    if (tc.realign_per_gop) {
      inputs.ref_rap_display_indices = ref.rap_display_indices();
    }
    if (const Result<void> r = align::align_temporal(tc, inputs, report, diagnostics); !r) {
      return r.status() == OVT_E_CANCELLED ? r : Result<void>::error(r.status(), "temporal alignment: " + r.message());
    }
    align::write_back_offset(resolved, report);
  }
  if (Result<void> s = run_spatial(rs, ds, resolved, report, diagnostics, static_cast<uint32_t>(tc.probe_frames)); !s) {
    return s;
  }
  align::write_back_shift(resolved, report);
  return Result<void>::ok();
}

std::vector<std::pair<uint32_t, uint32_t>> pair_by_segments(uint32_t ref_frames, uint32_t dist_frames,
                                                            AlignmentReport& report) {
  std::vector<std::pair<uint32_t, uint32_t>> pairs;
  std::vector<bool> used(dist_frames, false);
  const double scale = 1.0 + (report.drift_per_1000 / 1000.0);
  size_t seg = 0;
  int offset = report.offset_frames;
  for (uint32_t r = 0; r < ref_frames; ++r) {
    while (seg < report.segments.size() && static_cast<int64_t>(report.segments[seg].first) <= r) {
      offset = report.segments[seg].second;
      ++seg;
    }
    const auto base = static_cast<double>(static_cast<int64_t>(r) - offset);
    const int64_t i = report.drift_per_1000 == 0.0 ? static_cast<int64_t>(base) : std::llround(base / scale);
    if (i < 0 || i >= dist_frames || used[static_cast<size_t>(i)]) {
      continue;
    }
    used[static_cast<size_t>(i)] = true;
    pairs.emplace_back(r, static_cast<uint32_t>(i));
  }
  report.ref_frames = ref_frames;
  report.dist_frames = dist_frames;
  report.paired_frames = static_cast<uint32_t>(pairs.size());
  report.skipped_ref_frames = ref_frames - report.paired_frames;
  report.skipped_dist_frames = dist_frames - report.paired_frames;
  return pairs;
}

}  // namespace ovt::metrics
