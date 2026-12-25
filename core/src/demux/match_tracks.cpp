// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Track ↔ stream matching (chapter 08 §8.1.4, WI-1.232): ovt::demux::match_tracks() and the text of
// `ovt probe --demux-check`.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "container/diagnostics.h"
#include "demux/demuxer.h"

namespace ovt::demux {

namespace {

using container::DiagCode;
using fb::HandlerType;
using TrackPtr = std::unique_ptr<fb::TrackInfoT>;

// The libavformat media type a handler is matched against (§8.1.4 step 2); AVMEDIA_TYPE_UNKNOWN for handlers the
// matching ignores (meta, hint, tmcd, auxv).
AVMediaType media_type_of(HandlerType h) {
  switch (h) {
    case HandlerType::Video:
      return AVMEDIA_TYPE_VIDEO;
    case HandlerType::Audio:
      return AVMEDIA_TYPE_AUDIO;
    case HandlerType::Subtitle:
    case HandlerType::Text:
      return AVMEDIA_TYPE_SUBTITLE;
    default:
      return AVMEDIA_TYPE_UNKNOWN;
  }
}

// Step 6: the handlers whose tracks are expected to appear as streams.
bool expects_stream(HandlerType h) {
  return media_type_of(h) != AVMEDIA_TYPE_UNKNOWN;
}

const char* media_name(AVMediaType t) {
  const char* n = av_get_media_type_string(t);
  return n != nullptr ? n : "unknown";
}

fb::DiagnosticT make_diag(DiagCode code, std::string message, std::optional<fb::Severity> severity = std::nullopt) {
  const auto& info = container::diag(code);
  fb::DiagnosticT d;
  d.severity = severity.value_or(static_cast<fb::Severity>(info.severity));
  d.code = std::string(info.code);
  d.message = std::move(message);
  d.spec_ref = std::string(info.spec_ref);
  return d;
}

bool is_config_fourcc(const std::string& f) {
  return f == "avcC" || f == "hvcC" || f == "av1C";
}

// Step 4: the differences between a matched pair, as CNT-0901 diagnostics (`item` names what differs).
std::vector<fb::DiagnosticT> verify_pair(const fb::TrackInfoT& t, const StreamInfo& s) {
  std::vector<fb::DiagnosticT> out;
  const std::string who = "track_ID " + std::to_string(t.track_id) + " / stream " + std::to_string(s.avstream_index);
  // (a) codec type vs handler.
  const AVMediaType expected = media_type_of(t.handler);
  if (expected != AVMEDIA_TYPE_UNKNOWN && s.media_type != expected) {
    out.push_back(make_diag(DiagCode::CNT_0901, who + ": codec type differs (handler '" + t.handler_fourcc +
                                                    "', libavformat " + media_name(s.media_type) + ")"));
  }
  // (b) extradata vs codec_private[0]: avcC / hvcC / av1C only. vpcC is never compared (libavformat leaves extradata
  // empty, §8.7.6); esds and Opus are not compared either (SPEC-ASSUMPTION in demuxer.h).
  if (!t.codec_private.empty() && t.codec_private[0] && is_config_fourcc(t.codec_private[0]->fourcc)) {
    const fb::CodecPrivateT& cp = *t.codec_private[0];
    if (s.codec_private_fourcc != cp.fourcc || s.codec_private != cp.bytes) {
      // libavformat may rewrite the arrays of an `hev1` hvcC: only Info there (§8.1.4 step 4).
      const bool info_only = cp.fourcc == "hvcC" && t.sample_entry_fourcc == "hev1";
      out.push_back(make_diag(DiagCode::CNT_0901,
                              who + ": extradata differs from the " + cp.fourcc + " payload (" +
                                  std::to_string(s.codec_private.size()) + " vs " + std::to_string(cp.bytes.size()) +
                                  " bytes)",
                              info_only ? std::optional<fb::Severity>(fb::Severity::Info) : std::nullopt));
    }
  }
  // (c) frame count, non-fragmented files only.
  if (s.nb_frames > 0 && !t.is_fragmented && t.sample_count != 0 &&
      static_cast<uint64_t>(s.nb_frames) != t.sample_count) {
    out.push_back(make_diag(DiagCode::CNT_0901, who + ": frame count differs (libavformat " +
                                                    std::to_string(s.nb_frames) + ", container " +
                                                    std::to_string(t.sample_count) + ")"));
  }
  return out;
}

// The state of one match_tracks() run; the steps of §8.1.4 are its member functions.
class Matcher {
 public:
  Matcher(std::vector<TrackPtr>& tracks, const std::vector<StreamInfo>& streams)
      : tracks_(tracks), streams_(streams), stream_matched_(streams.size(), false) {
    for (auto& t : tracks_) {
      if (t) {
        t->avstream_index = -1;
      }
    }
  }

  std::vector<fb::DiagnosticT> run() {
    match_by_id();
    match_by_order();
    report_unmatched_streams();
    report_unmatched_tracks();
    return std::move(diags_);
  }

 private:
  [[nodiscard]] bool track_free(size_t ti) const { return tracks_[ti] && tracks_[ti]->avstream_index == -1; }

  void pair_up(size_t track, size_t stream) {
    tracks_[track]->avstream_index = streams_[stream].avstream_index;
    stream_matched_[stream] = true;
    for (auto& d : verify_pair(*tracks_[track], streams_[stream])) {
      tracks_[track]->diagnostics.push_back(std::make_unique<fb::DiagnosticT>(d));
      diags_.push_back(std::move(d));
    }
  }

  // The first track that has the stream's id and no stream yet (steps 1 and 3), or nullopt.
  [[nodiscard]] std::optional<size_t> free_track_with_id(int id) const {
    for (size_t ti = 0; id >= 0 && ti < tracks_.size(); ++ti) {
      if (track_free(ti) && tracks_[ti]->track_id == static_cast<uint32_t>(id)) {
        return ti;
      }
    }
    return std::nullopt;
  }

  // Steps 1 and 3. A stream without an id (IVF, Annex B, Y4M) or without a free track goes to step 2.
  void match_by_id() {
    for (size_t si = 0; si < streams_.size(); ++si) {
      if (const auto ti = free_track_with_id(streams_[si].container_track_id)) {
        pair_up(*ti, si);
      }
    }
  }

  // Step 2: order matching within the media type, over what step 1 left. One track and one stream (IVF, Annex B, OBU,
  // Y4M: track_id 1, stream 0) is the trivial mapping and raises nothing.
  void match_by_order() {
    for (const AVMediaType type : {AVMEDIA_TYPE_VIDEO, AVMEDIA_TYPE_AUDIO, AVMEDIA_TYPE_SUBTITLE}) {
      std::vector<size_t> free_tracks;
      for (size_t ti = 0; ti < tracks_.size(); ++ti) {
        if (track_free(ti) && media_type_of(tracks_[ti]->handler) == type) {
          free_tracks.push_back(ti);
        }
      }
      size_t next = 0;
      for (size_t si = 0; si < streams_.size() && next < free_tracks.size(); ++si) {
        if (stream_matched_[si] || streams_[si].media_type != type) {
          continue;
        }
        const size_t ti = free_tracks[next++];
        const bool trivial = streams_.size() == 1 && tracks_.size() == 1 && streams_[si].container_track_id < 0;
        pair_up(ti, si);
        if (!trivial) {
          diags_.push_back(make_diag(DiagCode::CNT_0902, "track_ID " + std::to_string(tracks_[ti]->track_id) +
                                                             " matched to stream " + std::to_string(si) +
                                                             " by order within " + media_name(type) + " streams"));
        }
      }
    }
  }

  // Step 5.
  void report_unmatched_streams() {
    for (size_t si = 0; si < streams_.size(); ++si) {
      if (!stream_matched_[si]) {
        diags_.push_back(make_diag(
            DiagCode::CNT_0903, "libavformat stream " + std::to_string(si) + " has no container track; playback only"));
      }
    }
  }

  // Step 6. A track_ID shared with another track (the reader's CNT-1012) explains why the track has no stream (step 3).
  void report_unmatched_tracks() {
    for (size_t ti = 0; ti < tracks_.size(); ++ti) {
      if (!track_free(ti) || !expects_stream(tracks_[ti]->handler)) {
        continue;
      }
      const auto id = tracks_[ti]->track_id;
      const bool shared =
          std::ranges::count_if(tracks_, [id](const TrackPtr& o) { return o && o->track_id == id; }) > 1;
      const std::string why = shared ? " is used by more than one track; the trak at index " +
                                           std::to_string(tracks_[ti]->index) + " is not matched"
                                     : " not exposed by libavformat";
      diags_.push_back(make_diag(DiagCode::CNT_0901, "track_ID " + std::to_string(id) + why));
    }
  }

  std::vector<TrackPtr>& tracks_;
  const std::vector<StreamInfo>& streams_;
  std::vector<bool> stream_matched_;
  std::vector<fb::DiagnosticT> diags_;
};

}  // namespace

std::vector<fb::DiagnosticT> match_tracks(std::vector<TrackPtr>& tracks, const Demuxer& demuxer) {
  return Matcher(tracks, demuxer.streams()).run();
}

std::string describe_matches(const std::vector<TrackPtr>& tracks, const Demuxer& demuxer,
                             const std::vector<fb::DiagnosticT>& diagnostics) {
  static constexpr std::array<const char*, 4> kSeverity{"INFO", "WARNING", "ERROR", "FATAL"};
  std::string out;
  std::vector<bool> used(demuxer.streams().size(), false);
  for (const auto& t : tracks) {
    if (!t) {
      continue;
    }
    out += "track_ID " + std::to_string(t->track_id) + " (" + t->handler_fourcc + ") -> ";
    if (t->avstream_index >= 0 && static_cast<size_t>(t->avstream_index) < used.size()) {
      used[static_cast<size_t>(t->avstream_index)] = true;
      out += "stream " + std::to_string(t->avstream_index) + "\n";
    } else {
      out += "unmatched\n";
    }
  }
  for (size_t i = 0; i < used.size(); ++i) {
    if (!used[i]) {
      out += "stream " + std::to_string(i) + " -> no track\n";
    }
  }
  for (const auto& d : diagnostics) {
    out += std::string(kSeverity.at(std::min<size_t>(static_cast<size_t>(d.severity), 3))) + " " + d.code + " " +
           d.message + "\n";
  }
  return out;
}

}  // namespace ovt::demux
