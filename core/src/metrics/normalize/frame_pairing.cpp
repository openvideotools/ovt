// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Normalisation step 8, frame pairing (chapter 9 §9.3.3, §9.3.4; WI-3.301). Frames are paired by display index
// (dist frame i <-> ref frame i + offset_frames, D9); only when the two frame rates differ does time decide, under
// the frame_rate.policy. Pairing never interpolates frames.
//
// SPEC-ASSUMPTION(#1125), the three readings this file implements:
//  * the rates differ when the longer frame duration is at least 0.1 % above the shorter one (so 30000/1001 against
//    30 fps, exactly 0.1 %, counts as different, as acceptance test 2 requires);
//  * match_timestamps pairs a reference frame with the nearest distorted frame (after the offset, applied as a
//    time shift of offset_frames / ref_fps) when it lies within half the shorter frame duration (FR-VQ-004);
//    pairing is one-to-one, a reference frame whose nearest distorted frame is already paired is skipped;
//    epsilon_seconds is a lower bound on that tolerance (it only matters above 1000 fps); equal distances go to the
//    earlier distorted frame;
//  * resample_to_reference pairs every reference frame with its nearest distorted frame (a frame may repeat) as
//    long as the reference time lies within half a distorted frame duration of the distorted stream's span.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "metrics/normalize/pipeline.h"

namespace ovt::metrics {

namespace {

constexpr double kRateDifference = 0.001;  // 0.1 %
constexpr double kSlack = 1e-9;            // seconds / ratio slack for the boundary comparisons

using Pairs = std::vector<std::pair<uint32_t, uint32_t>>;

void index_pairing(PairingPlan& plan, int offset) {
  const int64_t refs = plan.ref_frames;
  for (uint32_t i = 0; i < plan.dist_frames; ++i) {
    const int64_t r = static_cast<int64_t>(i) + offset;
    if (r >= 0 && r < refs) {
      plan.pairs.emplace_back(static_cast<uint32_t>(r), i);
    }
  }
  plan.frame_count_mismatch = refs != static_cast<int64_t>(plan.dist_frames) + offset;
}

// Times relative to the first frame of each stream; the target dist time of ref frame i is rel_ref[i] - shift.
std::vector<double> relative(const StreamTiming& t) {
  std::vector<double> out;
  out.reserve(t.pts_seconds.size());
  for (const double p : t.pts_seconds) {
    out.push_back(p - t.pts_seconds.front());
  }
  return out;
}

void time_pairing(PairingPlan& plan, const std::vector<double>& tr, const std::vector<double>& td,
                  const PairingConfig& cfg) {
  const double shift = static_cast<double>(cfg.offset_frames) / plan.ref_fps;
  const double dist_dur = 1.0 / plan.dist_fps;
  const double tol = std::max(0.5 * std::min(1.0 / plan.ref_fps, dist_dur), cfg.epsilon_seconds);
  const bool resample = cfg.policy == FrameRatePolicy::ResampleToReference;
  size_t j = 0;
  int64_t last_used = -1;
  uint32_t distinct = 0;
  for (size_t i = 0; i < tr.size(); ++i) {
    const double t = tr[i] - shift;
    while (j + 1 < td.size() && std::fabs(td[j + 1] - t) + kSlack < std::fabs(td[j] - t)) {
      ++j;
    }
    const double dist = std::fabs(td[j] - t);
    if (resample) {
      if (t < td.front() - (0.5 * dist_dur) - kSlack || t > td.back() + (0.5 * dist_dur) + kSlack) {
        continue;
      }
    } else if (dist > tol + kSlack || static_cast<int64_t>(j) <= last_used) {
      continue;
    }
    plan.pairs.emplace_back(static_cast<uint32_t>(i), static_cast<uint32_t>(j));
    if (static_cast<int64_t>(j) != last_used) {
      ++distinct;
    }
    last_used = static_cast<int64_t>(j);
  }
  plan.duplicated_dist_frames = static_cast<uint32_t>(plan.pairs.size()) - distinct;
}

}  // namespace

double median_frame_rate(const StreamTiming& t) {
  std::vector<double> deltas;
  for (size_t i = 1; i < t.pts_seconds.size(); ++i) {
    const double d = t.pts_seconds[i] - t.pts_seconds[i - 1];
    if (d > 0.0) {
      deltas.push_back(d);
    }
  }
  if (deltas.empty()) {
    return 0.0;
  }
  std::sort(deltas.begin(), deltas.end());
  const size_t mid = deltas.size() / 2;
  const double median = deltas.size() % 2 == 1 ? deltas[mid] : 0.5 * (deltas[mid - 1] + deltas[mid]);
  return 1.0 / median;
}

Result<PairingPlan> plan_frame_pairs(const StreamTiming& ref, const StreamTiming& dist, const PairingConfig& cfg) {
  PairingPlan plan;
  plan.ref_frames = static_cast<uint32_t>(ref.pts_seconds.size());
  plan.dist_frames = static_cast<uint32_t>(dist.pts_seconds.size());
  plan.ref_fps = median_frame_rate(ref);
  plan.dist_fps = median_frame_rate(dist);
  if (plan.ref_fps > 0.0 && plan.dist_fps > 0.0) {
    const double ratio = std::max(plan.ref_fps, plan.dist_fps) / std::min(plan.ref_fps, plan.dist_fps);
    plan.rates_differ = ratio - 1.0 >= kRateDifference - kSlack;
  }

  if (!plan.rates_differ || plan.ref_frames == 0 || plan.dist_frames == 0) {
    index_pairing(plan, cfg.offset_frames);
  } else if (cfg.policy == FrameRatePolicy::Refuse) {
    return Result<PairingPlan>::error(OVT_E_UNSUPPORTED,
                                      "VQ-FPS-0001: frame rates differ (" + std::to_string(plan.ref_fps) + " vs " +
                                          std::to_string(plan.dist_fps) + ") and frame_rate.policy = refuse");
  } else {
    time_pairing(plan, relative(ref), relative(dist), cfg);
  }

  const auto paired = static_cast<uint32_t>(plan.pairs.size());
  if (cfg.policy == FrameRatePolicy::ResampleToReference && plan.rates_differ) {
    plan.skipped_ref_frames = plan.ref_frames - paired;
    plan.skipped_dist_frames = plan.dist_frames - (paired - plan.duplicated_dist_frames);
  } else {
    plan.skipped_ref_frames = plan.ref_frames - paired;
    plan.skipped_dist_frames = plan.dist_frames - paired;
  }
  return Result<PairingPlan>::ok(std::move(plan));
}

void fill_alignment_counts(const PairingPlan& plan, AlignmentReport& report) noexcept {
  report.ref_frames = plan.ref_frames;
  report.dist_frames = plan.dist_frames;
  report.paired_frames = static_cast<uint32_t>(plan.pairs.size());
  report.skipped_ref_frames = plan.skipped_ref_frames;
  report.skipped_dist_frames = plan.skipped_dist_frames;
}

}  // namespace ovt::metrics
