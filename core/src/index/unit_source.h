// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Container-backed unit sources of an ovt_Stream (WI-1.131, #942): they turn the coded samples of one container track
// into the unit sequence the StreamIndex builder consumes unchanged (chapter 7 §7.4.2), so that a container file
// gives the same Unit sequence and StreamIndex as its Annex B / OBU twin. The source is chosen by
// ovt::container::unit_source_policy() (chapter 08 §8.1.1 rule 4) and reports the choice as CNT-0001 (Info):
//  - Role A (isobmff): walks the track's SampleTable (moov tables, then the fragment part built from the
//    FragmentTimeline) sample by sample, reads each sample through RandomAccessFile and splits it with
//    ovt::demux::split_units (§8.7.4) using the sample entry's avcC / hvcC lengthSizeMinusOne, or as AV1 OBUs;
//  - Role B (Matroska, MPEG-TS, MXF): reads libavformat packets of the selected stream (§8.7) and splits them the
//    same way.
// avc1 / hvc1 tracks carry their parameter sets in the sample entry: they are fed as units before the first sample
// unless that sample carries its own (the h264_mp4toannexb / hevc_mp4toannexb rule for the first random access
// point). Start codes are never added (WI-1.231 rule). Internal header (not installed).

#ifndef OVT_INDEX_UNIT_SOURCE_H
#define OVT_INDEX_UNIT_SOURCE_H

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "demux/codec_private.h"
#include "demux/unit_split.h"
#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/result.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "ovt_model_generated.h"

struct ovt_Container;

namespace ovt::index {

/// A stream-level finding of a unit source: CNT-0001, the CNT-9001..9003 findings of the splitter, IO-0001.
struct SourceDiagnostic {
  fb::Severity severity = fb::Severity::Info;
  std::string code;
  std::string message;
};

/// Receives each unit with the timing of the sample it came from (null when the container gives none).
using SourceUnitCallback = std::function<void(const syntax::ScannedUnit&, const SampleTiming*)>;
using SourceDiagnosticCallback = std::function<void(const SourceDiagnostic&)>;

/// One parameter set of an avcC / hvcC record: the NAL unit and its 16-bit length field, as file offsets.
struct ConfigUnit {
  uint64_t file_offset = 0;  // first byte of the NAL unit
  uint32_t offset_in_record = 0;
  uint32_t length = 0;
};

/// What the walk needs from a sample entry's decoder configuration record.
struct SampleEntryConfig {
  fb::Codec codec = fb::Codec::Unknown;
  demux::Framing framing = demux::Framing::LengthPrefixed;
  uint8_t nal_length_size = 0;              // lengthSizeMinusOne + 1; 0 for AV1
  bool out_of_band_parameter_sets = false;  // avc1 / avc2 / hvc1 / dvh1 / dva1 (avc3 / hev1 are fed too, #1195)
  std::vector<uint8_t> record;              // the record payload (box header excluded)
  std::vector<ConfigUnit> parameter_sets;   // H.264: SPS then PPS; H.265: the NAL arrays in record order
};

/// Parses the payload of an avcC / hvcC / av1C record whose first byte is at file offset `payload_offset`.
/// `sample_entry` is the sample entry fourcc (its original_format when encrypted). std::nullopt when the record does
/// not fit `codec` or is malformed (a truncated parameter-set list, lengthSizeMinusOne == 2).
[[nodiscard]] std::optional<SampleEntryConfig> parse_sample_entry_config(fb::Codec codec, std::string_view sample_entry,
                                                                         std::span<const uint8_t> payload,
                                                                         uint64_t payload_offset);

/// True when `units` (the NAL units of one sample) contain an SPS or PPS (H.264) or a VPS, SPS or PPS (H.265).
[[nodiscard]] bool carries_parameter_sets(fb::Codec codec, std::span<const uint8_t> sample,
                                          std::span<const demux::UnitSpan> units) noexcept;

/// A pull-style walk over the units of a stream in index order (unit k of the walk is StreamIndex.units[k]), prefix
/// excluded and unframed (the reader adds start codes / obu_size): the playback host (WI-2.171c, #1055) feeds a
/// decoder from it. file_span_cursor() reads the units at their file_span; UnitSource::cursor() walks the packets of a
/// Role B stream whose units are not stored contiguously in the file.
class UnitCursor {
 public:
  UnitCursor() = default;
  UnitCursor(const UnitCursor&) = delete;
  UnitCursor& operator=(const UnitCursor&) = delete;
  UnitCursor(UnitCursor&&) = delete;
  UnitCursor& operator=(UnitCursor&&) = delete;
  virtual ~UnitCursor() = default;
  /// The next unit's bytes (prefix excluded, as Unit.file_span); false at the end. Throws io::IoError when the file
  /// fails.
  virtual bool next(std::vector<uint8_t>* bytes) = 0;
};

/// The cursor of a stream whose units are at their file_span (elementary streams, Role A containers, contiguous
/// Role B packets): unit k of the walk is `index.units[k]` read from `file`.
[[nodiscard]] std::unique_ptr<UnitCursor> file_span_cursor(const fb::StreamIndex& index,
                                                           const io::RandomAccessFile& file);

/// A unit source over one track of a container. One run() per index build; run() may be called again.
class UnitSource {
 public:
  UnitSource() = default;
  UnitSource(const UnitSource&) = delete;
  UnitSource& operator=(const UnitSource&) = delete;
  UnitSource(UnitSource&&) = delete;
  UnitSource& operator=(UnitSource&&) = delete;
  virtual ~UnitSource() = default;

  [[nodiscard]] virtual fb::Codec codec() const noexcept = 0;
  /// The track the source reads (what ovt_stream_open resolved -1 to).
  [[nodiscard]] virtual int track_index() const noexcept = 0;
  /// Feeds CNT-0001 first, then every unit in decode order. Throws io::IoError when the file fails and what the
  /// callbacks throw (ovt::Cancelled).
  virtual void run(const SourceUnitCallback& unit, const SourceDiagnosticCallback& diag) const = 0;
  /// False when the last run() met packets whose bytes are not contiguous in the file (Matroska lacing, MPEG-TS):
  /// their units' file_span starts at the packet position, so a reader has to take the units from cursor().
  [[nodiscard]] virtual bool units_at_file_span() const noexcept { return true; }
  /// A fresh walk from the first unit, for sources whose units are not at their file_span; nullptr for the others.
  [[nodiscard]] virtual std::unique_ptr<UnitCursor> cursor() const { return nullptr; }
  /// What the plugin's create() receives for this track (chapter 08 §8.7.6, WI-4.215 step 4): the avcC / hvcC / av1C
  /// record (Role A: the track's record, Role B: libavformat's extradata) or, for an Annex B track, the parameter-set
  /// NAL units its extradata carries. Default: none. Throws io::IoError when the file fails.
  [[nodiscard]] virtual demux::CodecPrivateBytes codec_private() const { return {}; }
};

/// The unit source of track `track_index` of `container` (-1 = FR-GEN-005: the first video track whose codec is
/// H264, H265 or AV1). Role A tracks are numbered as ovt_container_track_info() numbers them; Role B tracks are the
/// libavformat stream indices. Errors: OVT_E_INVALID_ARG (no such track), OVT_E_UNSUPPORTED (a format without a unit
/// source, a track whose codec has no unit map, no default track), OVT_E_CORRUPT (an unusable decoder configuration
/// record), and what Demuxer::open returns. `container` must outlive the source.
[[nodiscard]] ovt::Result<std::unique_ptr<UnitSource>> open_unit_source(ovt_Container& container, int track_index);

/// The libavformat packet path (Role B) of `container`'s format, whatever unit_source_policy() says: the oracle of the
/// Role A / Role B equivalence test (WI-4.215b, §8.1.1 rule 4). Tracks are libavformat stream indices (-1 as above).
[[nodiscard]] ovt::Result<std::unique_ptr<UnitSource>> open_libavformat_unit_source(ovt_Container& container,
                                                                                    int stream_index);

}  // namespace ovt::index

#endif  // OVT_INDEX_UNIT_SOURCE_H
