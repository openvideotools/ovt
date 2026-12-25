// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Stream Info summary (chapter 11 §11.3.8, WI-1.461): every derived value of the panel, computed once per index in
// C++ so that the QML only shows strings. Definitions follow `ovt index --summary` (cli/src/cmd/index.cpp): counts by
// frame type, RAP count, mean GOP length (RAP to RAP, frames before the first RAP in none), mean bit rate (Σ AU bytes
// over the shown frames' presentation span, the last frame lasting an average one), profile and level from the first
// parameter set that carries them. Names (profile, level, frame rate) are the core's own `derived` / enum values of the
// parameter-set SyntaxNode, never a table of this file.

#ifndef OVT_APP_MODELS_STREAM_SUMMARY_H
#define OVT_APP_MODELS_STREAM_SUMMARY_H

#include <QString>
#include <QStringList>
#include <QVariantList>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::app {

// The frame rate shown for a stream that states no timing (the index then carries the 1/1 base and SYN-GEN-0104,
// #1539), labelled "(assumed)". SPEC-ASSUMPTION(#1539): defined here until the shared constant of the #1539 fix
// (`ovt index`, metrics, playback) lands; the fix replaces this definition with that one and nothing else changes.
inline constexpr double kAssumedFrameRate = 25.0;

// What the open job reads from the container beside the chosen TrackInfo (§11.3.8 Container group).
struct ContainerBrief {
  bool valid = false;
  QString format;       // ovt_container_format(): "isobmff", "annexb", ...
  QStringList brands;   // ftyp major brand, then the compatible brands; empty without an ftyp
  int track_count = 0;  // every track of the file, not only video
};

// The Colour group's inputs, formatted by the HDR metadata model (names of H.273 codes, the HDR format label).
struct ColourBrief {
  bool valid = false;
  QString primaries;
  QString transfer;
  QString matrix;
  QString range;
  QString hdr_format;  // "HDR10", "HLG", "SDR (BT.709)", ...
  QString dolby;       // "Dolby Vision profile 8.1, level 6"; empty without Dolby Vision
};

// The Analysis group's inputs.
struct AnalysisBrief {
  bool available = false;   // an analysis plugin serves this codec
  int analysed_frames = 0;  // frames whose FrameAnalysis is in the store
};

struct SummaryRow {
  QString key;
  QString value;
  QString link;  // "syntax", "hdr" or "timeline" when the value opens that panel; else empty
  QString tip;   // how the value is derived, for the tooltip; empty without one
};

struct SummaryGroup {
  QString title;
  std::vector<SummaryRow> rows;
};

struct TypeCount {
  std::uint64_t count = 0;
  std::uint64_t bytes = 0;
  std::int64_t qp_sum = 0;
};

struct StreamSummary {
  QString codec;           // "H.264", "H.265", "AV1"
  QString profile;         // "Main 10 @ L5.1 Main tier"; empty when no parameter set carries one
  int chroma_format = -1;  // 0 400, 1 420, 2 422, 3 444 of the first frame; -1 without frames
  int bit_depth = 0;
  int coded_w = 0;
  int coded_h = 0;
  int crop_w = 0;
  int crop_h = 0;
  std::optional<double> container_fps;  // sample count / track duration
  std::optional<double> vui_fps;        // timing info of the parameter sets
  std::uint64_t frames = 0;
  std::uint64_t hidden_frames = 0;  // not shown (AV1)
  std::uint64_t raps = 0;
  std::optional<double> mean_gop;  // frames per GOP
  int temporal_layers = 0;
  std::optional<double> duration_s;  // the track's, else the presentation span of the index
  std::uint64_t total_bytes = 0;     // Σ AU size_bytes
  std::optional<double> mean_bitrate_bps;
  // The largest sum of AU bytes over any sliding 1 s window of the shown frames' presentation time. Not the fixed 1 s
  // bins of `ovt probe --bitrate`: it is equal to or higher than the busiest of those bins.
  std::optional<double> peak_bitrate_bps;
  std::uint64_t min_frame_bytes = 0;
  std::uint64_t max_frame_bytes = 0;
  std::array<TypeCount, 8> types{};  // by ovt.fb.FrameType
  bool has_index = false;
  // The index carries SYN-GEN-0104: the stream states no timing (#1539).
  bool timing_assumed = false;
  // The rate behind duration and bit rates is kAssumedFrameRate (or an unknown base): they are labelled "(assumed)".
  bool rate_assumed = false;
};

// The summary of `index` (never null) and, when the container has one, the chosen track's `track`.
[[nodiscard]] StreamSummary summarize_stream(const fb::StreamIndex& index, const fb::TrackInfo* track);

// The four groups of §11.3.8 as rows of text. `track` supplies the container flags.
[[nodiscard]] std::vector<SummaryGroup> summary_groups(const StreamSummary& s, const fb::TrackInfo* track,
                                                       const ContainerBrief& container, const ColourBrief& colour,
                                                       const AnalysisBrief& analysis);

[[nodiscard]] QString summary_text(const std::vector<SummaryGroup>& groups);
[[nodiscard]] QString summary_json(const std::vector<SummaryGroup>& groups);
[[nodiscard]] QVariantList summary_variants(const std::vector<SummaryGroup>& groups);

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_STREAM_SUMMARY_H
