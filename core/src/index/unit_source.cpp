// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Container-backed unit sources (WI-1.131, #942): the Role A sample walk over a track's SampleTable and the Role B
// packet path of chapter 08 §8.7. See unit_source.h.

#include "index/unit_source.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "container/container.hpp"
#include "container/format.hpp"
#include "container/unit_source.h"
#include "demux/demuxer.h"
#include "demux/unit_split.h"
#include "io/ovt_file.hpp"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::index {
namespace {

constexpr size_t kAvcCFixed = 6;       // configurationVersion .. numOfSequenceParameterSets
constexpr size_t kHvcCFixed = 23;      // configurationVersion .. numOfArrays
constexpr uint8_t kAv1CMarker = 0x81;  // marker = 1, version = 1
constexpr int32_t kMaxTimebase = std::numeric_limits<int32_t>::max();

// Role B: how far past AVPacket::pos the packet bytes may start in the file. Matroska puts pos on the SimpleBlock /
// BlockGroup element: its ID (1-4 bytes), size (1-8), the track number (1-8), the 16-bit timecode and the flags byte
// precede the frame, plus the Block element header inside a BlockGroup.
constexpr uint64_t kPacketSearchWindow = 64;
// Role B: where a Matroska CodecPrivate is looked for (the Tracks element is near the start of the file).
constexpr uint64_t kRecordSearchWindow = uint64_t{4} << 20U;

uint32_t be16(std::span<const uint8_t> b, size_t pos) {
  return (uint32_t{b[pos]} << 8U) | b[pos + 1];
}

bool is_video_codec(fb::Codec c) {
  return c == fb::Codec::H264 || c == fb::Codec::H265 || c == fb::Codec::AV1;
}

// The `count` length-prefixed (16-bit) NAL units at `pos`; false when the list overruns the record.
bool read_nal_list(std::span<const uint8_t> rec, size_t& pos, unsigned count, uint64_t payload_offset,
                   std::vector<ConfigUnit>& out) {
  for (unsigned k = 0; k < count; ++k) {
    if (pos + 2 > rec.size()) {
      return false;
    }
    const uint32_t len = be16(rec, pos);
    pos += 2;
    if (pos + len > rec.size()) {
      return false;
    }
    if (len > 0) {
      out.push_back(ConfigUnit{payload_offset + pos, static_cast<uint32_t>(pos), len});
    }
    pos += len;
  }
  return true;
}

// ISO/IEC 14496-15 §5.3.3.1: version, profile, compatibility, level, lengthSizeMinusOne, the SPS and PPS lists.
bool parse_avcc(std::span<const uint8_t> rec, uint64_t payload_offset, SampleEntryConfig& c) {
  if (rec.size() < kAvcCFixed || rec[0] != 1) {
    return false;
  }
  c.nal_length_size = static_cast<uint8_t>((rec[4] & 0x03U) + 1U);
  size_t pos = 5;
  const unsigned sps = rec[pos++] & 0x1FU;
  if (!read_nal_list(rec, pos, sps, payload_offset, c.parameter_sets)) {
    return false;
  }
  if (pos == rec.size()) {
    return true;
  }
  const unsigned pps = rec[pos++];
  return read_nal_list(rec, pos, pps, payload_offset, c.parameter_sets);
}

// ISO/IEC 14496-15 §8.3.3.1: 22 fixed bytes (lengthSizeMinusOne in byte 21), numOfArrays, then the NAL arrays.
bool parse_hvcc(std::span<const uint8_t> rec, uint64_t payload_offset, SampleEntryConfig& c) {
  if (rec.size() < kHvcCFixed || rec[0] != 1) {
    return false;
  }
  c.nal_length_size = static_cast<uint8_t>((rec[21] & 0x03U) + 1U);
  size_t pos = kHvcCFixed;
  const unsigned arrays = rec[kHvcCFixed - 1];
  for (unsigned a = 0; a < arrays; ++a) {
    if (pos + 3 > rec.size()) {
      return false;
    }
    const unsigned nalus = be16(rec, pos + 1);
    pos += 3;
    if (!read_nal_list(rec, pos, nalus, payload_offset, c.parameter_sets)) {
      return false;
    }
  }
  return true;
}

bool out_of_band(std::string_view sample_entry) {
  static constexpr std::array<std::string_view, 5> kOutOfBand = {"avc1", "avc2", "hvc1", "dvh1", "dva1"};
  return std::ranges::find(kOutOfBand, sample_entry) != kOutOfBand.end();
}

const SampleTiming* timing_or_null(const SampleTiming& t, bool valid) {
  return valid ? &t : nullptr;
}

// The parameter-set units of `config` as the builder takes them, all attributed to sample `sample_index`.
void feed_parameter_sets(const SampleEntryConfig& config, int64_t sample_index, const SampleTiming* timing,
                         const SourceUnitCallback& unit) {
  const std::span<const uint8_t> rec(config.record);
  for (const ConfigUnit& cu : config.parameter_sets) {
    syntax::ScannedUnit u;
    u.file_offset = cu.file_offset;
    u.bytes = rec.subspan(cu.offset_in_record, cu.length);
    u.prefix_span = syntax::ByteRange{cu.file_offset - 2, 2};
    u.container_sample_index = sample_index;
    unit(u, timing);
  }
}

// Splits one sample (or packet) and feeds its units. `file_base` is the file offset of sample[0].
void feed_sample(std::span<const uint8_t> sample, uint64_t file_base, int64_t sample_index, const SampleTiming* timing,
                 const SampleEntryConfig& config, bool first, std::vector<uint8_t>& scratch,
                 const SourceUnitCallback& unit, const SourceDiagnosticCallback& diag) {
  const demux::SplitResult split = demux::split_units(sample, config.framing, config.nal_length_size, scratch);
  for (const fb::DiagnosticT& d : split.diagnostics) {
    diag(SourceDiagnostic{d.severity, d.code,
                          fmt::format("sample {} (file offset {}): {}", sample_index, file_base, d.message)});
  }
  // Spec (#953): the record's sets are fed once, before the first sample, unless it carries its own. An avc3 / hev1
  // entry may carry them in-band, in the record or in both (14496-15): FFmpeg writes hev1 with the sets only in hvcC.
  // Fed for those entries too when the first sample carries none (#1195, #1190).
  if (first && config.codec != fb::Codec::AV1 && !config.parameter_sets.empty() &&
      !carries_parameter_sets(config.codec, sample, split.units)) {
    feed_parameter_sets(config, sample_index, timing, unit);
  }
  for (const demux::UnitSpan& span : split.units) {
    if (span.length == 0) {
      continue;
    }
    syntax::ScannedUnit u;
    u.file_offset = file_base + span.offset_in_packet;
    // The original bytes, never the size-field rewrite of an unsized last AV1 OBU: Unit.file_span is what the
    // index re-reads (ovt_stream_unit_syntax), and the AV1 header parser takes an OBU that runs to its end.
    u.bytes = sample.subspan(static_cast<size_t>(span.offset_in_packet), span.length);
    u.prefix_span = syntax::ByteRange{u.file_offset - span.prefix_length, span.prefix_length};
    u.container_sample_index = sample_index;
    unit(u, timing);
  }
}

// ---- Role A: isobmff SampleTable -----------------------------------------------------------------------------

class SampleTableSource final : public UnitSource {
 public:
  SampleTableSource(ovt_Container& c, int track, uint32_t track_id, SampleEntryConfig config)
      : container_(&c), track_(track), track_id_(track_id), config_(std::move(config)) {}

  [[nodiscard]] fb::Codec codec() const noexcept override { return config_.codec; }
  [[nodiscard]] int track_index() const noexcept override { return track_; }

  [[nodiscard]] demux::CodecPrivateBytes codec_private() const override {
    demux::StreamInfo stream;
    stream.codec = config_.codec;
    const std::vector<uint8_t> info = container_->reader->track_info(track_);
    if (info.empty()) {
      return {};
    }
    const std::unique_ptr<fb::TrackInfoT> track(flatbuffers::GetRoot<fb::TrackInfo>(info.data())->UnPack());
    return demux::resolve_codec_private(stream, track.get());
  }

  void run(const SourceUnitCallback& unit, const SourceDiagnosticCallback& diag) const override {
    diag(SourceDiagnostic{
        fb::Severity::Info, "CNT-0001",
        fmt::format("unit source: own reader (isobmff SampleTable of track {}, track_ID {})", track_, track_id_)});
    const std::vector<uint8_t> bytes = container_->reader->sample_table(track_, 0, 0);
    if (bytes.empty()) {
      return;  // the builder reports the empty stream
    }
    const fb::SampleTable& t = *flatbuffers::GetRoot<fb::SampleTable>(bytes.data());
    if (t.offset() == nullptr || t.size() == nullptr) {
      return;
    }
    const io::RandomAccessFile& file = *container_->file->file;
    const auto n = std::min<uint64_t>({t.count(), t.offset()->size(), t.size()->size()});
    const bool timed = t.dts() != nullptr && t.dts()->size() >= n && t.timescale() != 0 &&
                       t.timescale() <= static_cast<uint32_t>(kMaxTimebase);
    const bool has_cts = t.cts_offset() != nullptr && t.cts_offset()->size() >= n;
    std::vector<uint8_t> scratch;
    for (uint64_t i = 0; i < n; ++i) {
      const auto k = static_cast<flatbuffers::uoffset_t>(i);
      const uint64_t offset = t.offset()->Get(k);
      const uint32_t size = t.size()->Get(k);
      SampleTiming timing;
      if (timed) {
        timing.dts = t.dts()->Get(k);
        timing.pts = timing.dts + (has_cts ? t.cts_offset()->Get(k) : 0);
        timing.timebase_num = 1;
        timing.timebase_den = static_cast<int32_t>(t.timescale());
      }
      const uint64_t available = offset >= file.size() ? 0 : std::min<uint64_t>(size, file.size() - offset);
      if (available < size) {
        diag(SourceDiagnostic{fb::Severity::Error, "IO-0001",
                              fmt::format("unexpected end of file at offset {} ({} bytes requested) in sample {}",
                                          file.size(), size, i)});
      }
      if (available == 0) {
        continue;
      }
      const io::RandomAccessFile::Holder h = file.view(offset, static_cast<size_t>(available));
      feed_sample(h.bytes, offset, static_cast<int64_t>(i), timing_or_null(timing, timed), config_, i == 0, scratch,
                  unit, diag);
    }
  }

 private:
  ovt_Container* container_;  // not owned; outlives the stream
  int track_;
  uint32_t track_id_;
  SampleEntryConfig config_;
};

// The file offset of the payload of the box at `box_offset` (8- or 16-byte header).
std::optional<uint64_t> box_payload_offset(const io::RandomAccessFile& file, uint64_t box_offset) {
  std::array<uint8_t, 4> size{};
  if (file.read(box_offset, size.size(), size.data()) != size.size()) {
    return std::nullopt;
  }
  const bool large = size[0] == 0 && size[1] == 0 && size[2] == 0 && size[3] == 1;
  return box_offset + (large ? 16U : 8U);
}

// The TrackInfo of the first video track whose codec has a unit map (FR-GEN-005); its index goes to `track_index`.
std::vector<uint8_t> default_track(const container::Reader& reader, int& track_index) {
  for (int i = 0; i < reader.track_count(); ++i) {
    std::vector<uint8_t> b = reader.track_info(i);
    if (b.empty()) {
      continue;
    }
    const fb::TrackInfo& ti = *flatbuffers::GetRoot<fb::TrackInfo>(b.data());
    if (ti.handler() == fb::HandlerType::Video && is_video_codec(ti.codec())) {
      track_index = i;
      return b;
    }
  }
  return {};
}

// The first avcC / hvcC / av1C record of the track that fits its codec; nullptr when there is none.
const fb::CodecPrivate* record_of(const fb::TrackInfo& ti, std::string_view wanted) {
  if (ti.codec_private() == nullptr) {
    return nullptr;
  }
  for (const fb::CodecPrivate* cp : *ti.codec_private()) {
    if (cp->fourcc() != nullptr && cp->fourcc()->string_view() == wanted && cp->bytes() != nullptr) {
      return cp;
    }
  }
  return nullptr;
}

// The sample entry type that decides where the parameter sets are: frma's original format when encrypted.
std::string_view entry_fourcc(const fb::TrackInfo& ti) {
  if (ti.original_format() != nullptr && !ti.original_format()->string_view().empty()) {
    return ti.original_format()->string_view();
  }
  return ti.sample_entry_fourcc() != nullptr ? ti.sample_entry_fourcc()->string_view() : std::string_view{};
}

ovt::Result<std::unique_ptr<UnitSource>> open_isobmff(ovt_Container& c, int track_index) {
  using R = ovt::Result<std::unique_ptr<UnitSource>>;
  const int count = c.reader ? c.reader->track_count() : 0;
  if (track_index >= count) {
    return R::error(OVT_E_INVALID_ARG, fmt::format("track {} does not exist ({} tracks)", track_index, count));
  }
  const std::vector<uint8_t> info_bytes =
      track_index < 0 ? default_track(*c.reader, track_index) : c.reader->track_info(track_index);
  if (info_bytes.empty()) {
    return R::error(OVT_E_UNSUPPORTED, track_index < 0 ? std::string("no H264, H265 or AV1 video track (FR-GEN-005)")
                                                       : fmt::format("track {} has no TrackInfo", track_index));
  }
  const fb::TrackInfo& ti = *flatbuffers::GetRoot<fb::TrackInfo>(info_bytes.data());
  if (!is_video_codec(ti.codec())) {
    return R::error(OVT_E_UNSUPPORTED, fmt::format("track {}: codec has no unit map", track_index));
  }
  // FR-CNT-008 (WI-1.224f, #1471): the slice data of a protected track is ciphertext, so no index is built. Only the
  // selected track counts; the message starts with the diagnostic code so every caller can show it as CNT-0040.
  if (ti.is_encrypted()) {
    return R::error(OVT_E_UNSUPPORTED,
                    fmt::format("CNT-0040: track {} is encrypted; slice/OBU payloads are not parsed and the stream is "
                                "not decodable",
                                ti.track_id()));
  }
  using namespace std::string_view_literals;
  const std::string_view wanted = ti.codec() == fb::Codec::H264   ? "avcC"sv
                                  : ti.codec() == fb::Codec::H265 ? "hvcC"sv
                                                                  : "av1C"sv;
  const fb::CodecPrivate* record = record_of(ti, wanted);
  const std::optional<uint64_t> payload =
      record != nullptr ? box_payload_offset(*c.file->file, record->box_offset()) : std::nullopt;
  std::optional<SampleEntryConfig> config;
  if (payload.has_value()) {
    config = parse_sample_entry_config(ti.codec(), entry_fourcc(ti), {record->bytes()->data(), record->bytes()->size()},
                                       *payload);
  }
  if (!config.has_value()) {
    return R::error(OVT_E_CORRUPT,
                    fmt::format("track {}: no usable {} record in the sample entry", track_index, wanted));
  }
  return R::ok(std::make_unique<SampleTableSource>(c, track_index, ti.track_id(), std::move(*config)));
}

// ---- Role A over Reader::read_sample: Matroska and MPEG-TS (WI-4.215b) ---------------------------------------------

// One sample of a Reader-served track, ready for feed_sample().
struct ReaderSample {
  std::vector<uint8_t> bytes;
  uint64_t base = 0;    // file offset of bytes[0] (a prefix re-inserted in front of the file's bytes counts back)
  bool located = true;  // the units' file_span is their place in the file
  bool truncated = false;
  uint64_t stored = 0;  // SampleTable size, for the IO-0001 message
  SampleTiming timing;
  bool timed = false;
};

// The SampleTable walk shared by ReaderSampleSource::run() and its cursor.
class ReaderSamples {
 public:
  ReaderSamples(ovt_Container& c, int track, const SampleEntryConfig& config)
      : container_(&c), track_(track), config_(&config), table_(c.reader->sample_table(track, 0, 0)) {
    if (table_.empty()) {
      return;
    }
    const fb::SampleTable& t = *flatbuffers::GetRoot<fb::SampleTable>(table_.data());
    if (t.offset() == nullptr || t.size() == nullptr) {
      return;
    }
    count_ = std::min<uint64_t>({t.count(), t.offset()->size(), t.size()->size()});
    timed_ = t.dts() != nullptr && t.dts()->size() >= count_ && t.timescale() != 0 &&
             t.timescale() <= static_cast<uint32_t>(kMaxTimebase);
    has_cts_ = t.cts_offset() != nullptr && t.cts_offset()->size() >= count_;
  }

  [[nodiscard]] uint64_t count() const noexcept { return count_; }

  // False when the reader cannot serve sample `i` (an unsupported Matroska compression).
  bool read(uint64_t i, ReaderSample& out) const {
    const fb::SampleTable& t = *flatbuffers::GetRoot<fb::SampleTable>(table_.data());
    const auto k = static_cast<flatbuffers::uoffset_t>(i);
    const std::optional<container::SampleRead> got = container_->reader->read_sample(track_, i, out.bytes);
    if (!got.has_value()) {
      return false;
    }
    out.stored = t.size()->Get(k);
    out.truncated = got->truncated;
    out.timed = timed_;
    if (timed_) {
      out.timing.dts = t.dts()->Get(k);
      out.timing.pts = out.timing.dts + (has_cts_ ? t.cts_offset()->Get(k) : 0);
      out.timing.timebase_num = 1;
      out.timing.timebase_den = static_cast<int32_t>(t.timescale());
    }
    out.base = got->file_offset;
    out.located = got->contiguous;
    if (got->contiguous && got->prefix_length != 0) {
      // Header stripping (the rule of locate_stripped): when the stripped bytes lie inside the first unit's length
      // field every unit's bytes are in the file, and the sample is located at its offset minus the prefix.
      const bool in_length_field = config_->framing == demux::Framing::LengthPrefixed &&
                                   got->prefix_length <= config_->nal_length_size &&
                                   got->file_offset >= got->prefix_length;
      out.located = in_length_field;
      if (in_length_field) {
        out.base = got->file_offset - got->prefix_length;
      }
    }
    return true;
  }

 private:
  ovt_Container* container_;
  int track_;
  const SampleEntryConfig* config_;
  std::vector<uint8_t> table_;
  uint64_t count_ = 0;
  bool timed_ = false;
  bool has_cts_ = false;
};

demux::CodecPrivateBytes reader_codec_private(ovt_Container& c, int track, fb::Codec codec) {
  demux::StreamInfo stream;
  stream.codec = codec;
  const std::vector<uint8_t> info = c.reader->track_info(track);
  if (info.empty()) {
    return {};
  }
  const std::unique_ptr<fb::TrackInfoT> ti(flatbuffers::GetRoot<fb::TrackInfo>(info.data())->UnPack());
  return demux::resolve_codec_private(stream, ti.get());
}

class ReaderSampleCursor final : public UnitCursor {
 public:
  ReaderSampleCursor(ovt_Container& c, int track, const SampleEntryConfig& config)
      : samples_(c, track, config), config_(&config) {}

  bool next(std::vector<uint8_t>* bytes) override {
    while (queue_.empty()) {
      if (ordinal_ >= samples_.count()) {
        return false;
      }
      ReaderSample s;
      const uint64_t i = ordinal_++;
      if (!samples_.read(i, s) || s.bytes.empty()) {
        continue;
      }
      feed_sample(
          s.bytes, s.base, static_cast<int64_t>(i), nullptr, *config_, i == 0, scratch_,
          [this](const syntax::ScannedUnit& u, const SampleTiming*) {
            queue_.emplace_back(u.bytes.begin(), u.bytes.end());
          },
          [](const SourceDiagnostic&) {});
    }
    *bytes = std::move(queue_.front());
    queue_.pop_front();
    return true;
  }

 private:
  ReaderSamples samples_;
  const SampleEntryConfig* config_;
  std::deque<std::vector<uint8_t>> queue_;
  std::vector<uint8_t> scratch_;
  uint64_t ordinal_ = 0;
};

class ReaderSampleSource final : public UnitSource {
 public:
  ReaderSampleSource(ovt_Container& c, int track, uint32_t track_id, SampleEntryConfig config)
      : container_(&c), track_(track), track_id_(track_id), config_(std::move(config)) {}

  [[nodiscard]] fb::Codec codec() const noexcept override { return config_.codec; }
  [[nodiscard]] int track_index() const noexcept override { return track_; }
  [[nodiscard]] bool units_at_file_span() const noexcept override { return !unlocated_.load(); }
  [[nodiscard]] std::unique_ptr<UnitCursor> cursor() const override {
    return std::make_unique<ReaderSampleCursor>(*container_, track_, config_);
  }
  [[nodiscard]] demux::CodecPrivateBytes codec_private() const override {
    return reader_codec_private(*container_, track_, config_.codec);
  }

  void run(const SourceUnitCallback& unit, const SourceDiagnosticCallback& diag) const override {
    diag(SourceDiagnostic{fb::Severity::Info, "CNT-0001",
                          fmt::format("unit source: own reader ({} SampleTable of track {}, track_ID {})",
                                      container::format_name(container_->format), track_, track_id_)});
    const ReaderSamples samples(*container_, track_, config_);
    std::vector<uint8_t> scratch;
    uint64_t unlocated = 0;
    ReaderSample s;
    for (uint64_t i = 0; i < samples.count(); ++i) {
      if (!samples.read(i, s)) {
        diag(SourceDiagnostic{fb::Severity::Error, "CNT-0001",
                              fmt::format("sample {} of track {} cannot be read by the own reader", i, track_)});
        break;
      }
      if (s.truncated) {
        diag(SourceDiagnostic{fb::Severity::Error, "IO-0001",
                              fmt::format("unexpected end of file at offset {} ({} bytes requested) in sample {}",
                                          container_->file->file->size(), s.stored, i)});
      }
      if (s.bytes.empty()) {
        continue;
      }
      if (!s.located) {
        ++unlocated;
      }
      feed_sample(s.bytes, s.base, static_cast<int64_t>(i), timing_or_null(s.timing, s.timed), config_, i == 0, scratch,
                  unit, diag);
    }
    unlocated_.store(unlocated > 0);
    if (unlocated > 0) {
      diag(SourceDiagnostic{fb::Severity::Info, "CNT-0001",
                            fmt::format("{} of {} samples are not stored contiguously in the file: their units' "
                                        "file_span starts at the sample position, not at the unit bytes",
                                        unlocated, samples.count())});
    }
  }

 private:
  ovt_Container* container_;  // not owned; outlives the stream
  int track_;
  uint32_t track_id_;
  SampleEntryConfig config_;
  mutable std::atomic<bool> unlocated_{false};
};

// The offset at which `needle` starts within [from, from + window + needle.size()) of the file; nullopt if absent.
std::optional<uint64_t> locate(const io::RandomAccessFile& file, uint64_t from, uint64_t window,
                               std::span<const uint8_t> needle);

// The framing and parameter sets of a Matroska or MPEG-TS video track (WI-4.215b).
ovt::Result<SampleEntryConfig> reader_config(ovt_Container& c, const fb::TrackInfo& ti, int track_index, bool ts) {
  using R = ovt::Result<SampleEntryConfig>;
  SampleEntryConfig config;
  config.codec = ti.codec();
  if (ti.codec() == fb::Codec::AV1) {
    config.framing = demux::Framing::Av1Obu;
    return R::ok(std::move(config));
  }
  if (ts) {
    config.framing = demux::Framing::AnnexB;  // parameter sets are in-band
    return R::ok(std::move(config));
  }
  using namespace std::string_view_literals;
  const std::string_view wanted = ti.codec() == fb::Codec::H264 ? "avcC"sv : "hvcC"sv;
  const fb::CodecPrivate* record = record_of(ti, wanted);
  if (record == nullptr) {
    config.framing = demux::Framing::AnnexB;  // no CodecPrivate: the frames carry their own start codes
    return R::ok(std::move(config));
  }
  const std::span<const uint8_t> bytes(record->bytes()->data(), record->bytes()->size());
  // box_offset is the CodecPrivate element: its record starts a few bytes in (id and size).
  const std::optional<uint64_t> payload = locate(*c.file->file, record->box_offset(), 16, bytes);
  std::optional<SampleEntryConfig> parsed;
  if (payload.has_value()) {
    parsed = parse_sample_entry_config(ti.codec(), ti.codec() == fb::Codec::H264 ? "avc1" : "hvc1", bytes, *payload);
  }
  if (!parsed.has_value()) {
    return R::error(OVT_E_CORRUPT,
                    fmt::format("track {}: no usable {} record in the CodecPrivate", track_index, wanted));
  }
  return R::ok(std::move(*parsed));
}

ovt::Result<std::unique_ptr<UnitSource>> open_reader_samples(ovt_Container& c, int track_index) {
  using R = ovt::Result<std::unique_ptr<UnitSource>>;
  const int count = c.reader ? c.reader->track_count() : 0;
  if (track_index >= count) {
    return R::error(OVT_E_INVALID_ARG, fmt::format("track {} does not exist ({} tracks)", track_index, count));
  }
  if (count == 0 && c.format == container::Format::Mpegts) {
    // SPEC-ASSUMPTION(#2116): tracks come from the PMT; PES the file carries without one are not listed.
    return R::error(OVT_E_UNSUPPORTED,
                    "the transport stream lists no track: it has no PAT/PMT naming an elementary stream with PES "
                    "packets (CNT-TS-1003), so its streams cannot be analysed");
  }
  const std::vector<uint8_t> info_bytes =
      track_index < 0 ? default_track(*c.reader, track_index) : c.reader->track_info(track_index);
  if (info_bytes.empty()) {
    return R::error(OVT_E_UNSUPPORTED, track_index < 0 ? std::string("no H264, H265 or AV1 video track (FR-GEN-005)")
                                                       : fmt::format("track {} has no TrackInfo", track_index));
  }
  const fb::TrackInfo& ti = *flatbuffers::GetRoot<fb::TrackInfo>(info_bytes.data());
  const bool ts = c.format == container::Format::Mpegts;
  if (!is_video_codec(ti.codec()) || (ts && ti.codec() == fb::Codec::AV1)) {
    return R::error(OVT_E_UNSUPPORTED, fmt::format("track {}: codec has no unit map", track_index));
  }
  if (ti.is_encrypted()) {
    return R::error(OVT_E_UNSUPPORTED,
                    fmt::format("CNT-0040: track {} is encrypted; slice/OBU payloads are not parsed and the stream is "
                                "not decodable",
                                ti.track_id()));
  }
  auto built = reader_config(c, ti, track_index, ts);
  if (!built) {
    return R::error(built.status(), built.message());
  }
  SampleEntryConfig config = std::move(built).value();
  // A sample the reader cannot reproduce (Matroska ContentCompAlgo other than 3) is not silently read another way
  // (#1358): the stream does not open. SPEC-ASSUMPTION(#2115).
  const ReaderSamples probe(c, track_index, config);
  ReaderSample first;
  if (probe.count() != 0 && !probe.read(0, first)) {
    return R::error(
        OVT_E_UNSUPPORTED,
        fmt::format("track {}: the content compression of its frames is not supported (CNT-0001)", track_index));
  }
  return R::ok(std::make_unique<ReaderSampleSource>(c, track_index, ti.track_id(), std::move(config)));
}

// ---- Role B: libavformat packets ------------------------------------------------------------------------------

// The demuxer wants shared ownership; the container lends the file for the lifetime of the stream. Demuxer only calls
// the const read() / size() members, so the non-owning alias is safe.
std::shared_ptr<io::RandomAccessFile> borrow(ovt_Container& c) {
  return {std::shared_ptr<void>{}, c.file->file.get()};
}

ovt::Result<std::unique_ptr<demux::Demuxer>> open_demuxer(ovt_Container& c) {
  return demux::Demuxer::open(borrow(c), container::format_name(c.format));
}

// The offset at which `needle` starts within [from, from + window + needle.size()) of the file; nullopt if absent.
std::optional<uint64_t> locate(const io::RandomAccessFile& file, uint64_t from, uint64_t window,
                               std::span<const uint8_t> needle) {
  if (needle.empty() || from >= file.size()) {
    return std::nullopt;
  }
  const uint64_t len = std::min<uint64_t>(file.size() - from, window + needle.size());
  if (len > std::numeric_limits<size_t>::max() || len < needle.size()) {
    return std::nullopt;
  }
  const io::RandomAccessFile::Holder h = file.view(from, static_cast<size_t>(len));
  const auto it = std::search(h.bytes.begin(), h.bytes.end(), needle.begin(), needle.end());
  if (it == h.bytes.end()) {
    return std::nullopt;
  }
  return from + static_cast<uint64_t>(it - h.bytes.begin());
}

// Matroska header stripping (ContentCompAlgo 3) leaves a fixed prefix of every frame out of the file, and
// libavformat puts it back into the packet, so the packet is not found as a whole. When the rest of the packet is
// found and the stripped bytes lie inside the first unit's length field, every unit's bytes are in the file: the
// packet is located at the found offset minus the prefix (the first unit's prefix_span is then partly outside the
// file's bytes). Chapter 7 WI-1.131 step 3 (#992 item 3); stripping deeper than the length field stays unlocated.
std::optional<uint64_t> locate_stripped(const io::RandomAccessFile& file, uint64_t from,
                                        std::span<const uint8_t> packet, const SampleEntryConfig& config) {
  constexpr size_t kMinMatch = 16;  // the part found must be long enough not to match by chance
  if (config.framing != demux::Framing::LengthPrefixed) {
    return std::nullopt;
  }
  for (size_t k = 1; k <= config.nal_length_size && k + kMinMatch <= packet.size(); ++k) {
    const std::optional<uint64_t> at = locate(file, from, kPacketSearchWindow, packet.subspan(k));
    if (at.has_value() && *at >= k) {
      return *at - k;
    }
  }
  return std::nullopt;
}

// The timing of a packet in its stream's time base; false when it has none.
bool packet_timing(const demux::Packet& p, AVRational time_base, SampleTiming& out) {
  const int64_t dts = p.dts != AV_NOPTS_VALUE ? p.dts : p.pts;
  const int64_t pts = p.pts != AV_NOPTS_VALUE ? p.pts : p.dts;
  if (dts == AV_NOPTS_VALUE || time_base.num <= 0 || time_base.den <= 0) {
    return false;
  }
  out = SampleTiming{pts, dts, time_base.num, time_base.den};
  return true;
}

class FileSpanCursor final : public UnitCursor {
 public:
  FileSpanCursor(const fb::StreamIndex& index, const io::RandomAccessFile& file) : index_(&index), file_(&file) {}

  bool next(std::vector<uint8_t>* bytes) override {
    const auto* units = index_->units();
    if (units == nullptr || next_ >= units->size()) {
      return false;
    }
    const auto* span = units->Get(next_++)->file_span();
    bytes->resize(span != nullptr ? span->length() : 0U);
    if (!bytes->empty()) {
      bytes->resize(file_->read(span->offset(), bytes->size(), bytes->data()));
    }
    return true;
  }

 private:
  const fb::StreamIndex* index_;
  const io::RandomAccessFile* file_;
  flatbuffers::uoffset_t next_ = 0;
};

// The pull-style twin of PacketSource::run(): the same packet walk and feed_sample() split, one unit per next().
class PacketCursor final : public UnitCursor {
 public:
  PacketCursor(std::unique_ptr<demux::Demuxer> demuxer, int stream, SampleEntryConfig config)
      : demuxer_(std::move(demuxer)), stream_(stream), config_(std::move(config)) {
    demuxer_->select_streams(std::span<const int>(&stream_, 1));
  }

  bool next(std::vector<uint8_t>* bytes) override {
    while (queue_.empty()) {
      if (ended_) {
        return false;
      }
      auto r = demuxer_->read_packet();
      if (!r) {
        if (r.status() == OVT_E_IO) {
          throw io::IoError(OVT_E_IO, 0, r.message());
        }
        ended_ = true;  // libavformat stopped: run() reports it as CNT-0001, the index ends here too
        return false;
      }
      const std::optional<demux::Packet>& got = r.value();
      if (!got.has_value()) {
        ended_ = true;
        return false;
      }
      const demux::Packet& p = *got;
      if (p.avstream_index != stream_ || p.data.empty()) {
        continue;
      }
      const int64_t sample = p.sample_index >= 0 ? p.sample_index : ordinal_;
      const uint64_t base = p.file_pos >= 0 ? static_cast<uint64_t>(p.file_pos) : 0;
      feed_sample(
          p.data, base, sample, nullptr, config_, ordinal_ == 0, scratch_,
          [this](const syntax::ScannedUnit& u, const SampleTiming*) {
            queue_.emplace_back(u.bytes.begin(), u.bytes.end());
          },
          [](const SourceDiagnostic&) {});
      ++ordinal_;
    }
    *bytes = std::move(queue_.front());
    queue_.pop_front();
    return true;
  }

 private:
  std::unique_ptr<demux::Demuxer> demuxer_;
  int stream_;
  SampleEntryConfig config_;
  std::deque<std::vector<uint8_t>> queue_;
  std::vector<uint8_t> scratch_;
  int64_t ordinal_ = 0;
  bool ended_ = false;
};

class PacketSource final : public UnitSource {
 public:
  PacketSource(ovt_Container& c, int stream, fb::Codec codec, std::string demuxer_name)
      : container_(&c), stream_(stream), codec_(codec), demuxer_name_(std::move(demuxer_name)) {}

  [[nodiscard]] bool units_at_file_span() const noexcept override { return !unlocated_.load(); }

  [[nodiscard]] std::unique_ptr<UnitCursor> cursor() const override {
    auto opened = open_demuxer(*container_);
    if (!opened) {
      throw io::IoError(opened.status(), 0, opened.message());
    }
    const demux::StreamInfo& info = opened.value()->streams().at(static_cast<size_t>(stream_));
    SampleEntryConfig config = config_of(info, *container_->file->file);
    return std::make_unique<PacketCursor>(std::move(opened).value(), stream_, std::move(config));
  }

  [[nodiscard]] fb::Codec codec() const noexcept override { return codec_; }
  [[nodiscard]] int track_index() const noexcept override { return stream_; }

  // Spec rc122 (#1358): libavformat's extradata of the stream, the bytes a Matroska CodecPrivate holds.
  [[nodiscard]] demux::CodecPrivateBytes codec_private() const override {
    auto opened = open_demuxer(*container_);
    if (!opened) {
      throw io::IoError(opened.status(), 0, opened.message());
    }
    return demux::resolve_codec_private(opened.value()->streams().at(static_cast<size_t>(stream_)), nullptr);
  }

  void run(const SourceUnitCallback& unit, const SourceDiagnosticCallback& diag) const override {
    diag(SourceDiagnostic{fb::Severity::Info, "CNT-0001",
                          fmt::format("unit source: libavformat ({} demuxer, stream {})", demuxer_name_, stream_)});
    auto opened = open_demuxer(*container_);
    if (!opened) {
      throw io::IoError(opened.status(), 0, opened.message());  // it opened in ovt_stream_open: the file changed
    }
    demux::Demuxer& demuxer = *opened.value();
    const io::RandomAccessFile& file = *container_->file->file;
    const demux::StreamInfo& info = demuxer.streams().at(static_cast<size_t>(stream_));
    const SampleEntryConfig config = config_of(info, file);
    demuxer.select_streams(std::span<const int>(&stream_, 1));
    std::vector<uint8_t> scratch;
    int64_t ordinal = 0;
    uint64_t unlocated = 0;
    for (;;) {
      auto r = demuxer.read_packet();
      if (!r) {
        if (r.status() == OVT_E_IO) {
          throw io::IoError(OVT_E_IO, 0, r.message());
        }
        diag(SourceDiagnostic{fb::Severity::Error, "CNT-0001",
                              fmt::format("libavformat stopped after {} packets: {}", ordinal, r.message())});
        break;
      }
      const std::optional<demux::Packet>& got = r.value();
      if (!got.has_value()) {
        break;
      }
      const demux::Packet& p = *got;
      if (p.avstream_index != stream_ || p.data.empty()) {
        continue;
      }
      std::optional<uint64_t> at;
      if (p.file_pos >= 0) {
        const auto pos = static_cast<uint64_t>(p.file_pos);
        at = locate(file, pos, kPacketSearchWindow, p.data);
        if (!at.has_value()) {
          at = locate_stripped(file, pos, p.data, config);
        }
      }
      if (!at.has_value()) {
        ++unlocated;
      }
      SampleTiming timing;
      const bool timed = packet_timing(p, info.time_base, timing);
      const int64_t sample = p.sample_index >= 0 ? p.sample_index : ordinal;
      const uint64_t base = at.value_or(p.file_pos >= 0 ? static_cast<uint64_t>(p.file_pos) : 0);
      feed_sample(p.data, base, sample, timing_or_null(timing, timed), config, ordinal == 0, scratch, unit, diag);
      ++ordinal;
    }
    unlocated_.store(unlocated > 0);
    if (unlocated > 0) {
      // Spec (#953): §8.7 has no code for a packet whose bytes are not contiguous in the file (Matroska
      // lacing or header stripping beyond the first length field, MPEG-TS PES payloads); its units keep the packet
      // position as file_span.offset.
      diag(SourceDiagnostic{fb::Severity::Info, "CNT-0001",
                            fmt::format("{} of {} packets are not stored contiguously in the file: their units' "
                                        "file_span starts at the packet position, not at the unit bytes",
                                        unlocated, ordinal)});
    }
  }

 private:
  // The framing and parameter sets of the stream from its StreamInfo (§8.7.6): length-prefixed with avcC / hvcC,
  // AV1 OBUs, or Annex B.
  [[nodiscard]] SampleEntryConfig config_of(const demux::StreamInfo& info, const io::RandomAccessFile& file) const {
    SampleEntryConfig config;
    config.codec = codec_;
    if (codec_ == fb::Codec::AV1) {
      config.framing = demux::Framing::Av1Obu;
      return config;
    }
    if (!info.length_prefixed) {
      config.framing = demux::Framing::AnnexB;
      return config;
    }
    const std::optional<uint64_t> at = locate(file, 0, kRecordSearchWindow, info.codec_private);
    const std::string_view entry = codec_ == fb::Codec::H264 ? "avc1" : "hvc1";
    if (auto parsed = parse_sample_entry_config(codec_, entry, info.codec_private, at.value_or(0)); parsed) {
      if (!at) {
        parsed->parameter_sets.clear();  // without file offsets the units could not be re-read
      }
      return std::move(*parsed);
    }
    config.framing = demux::Framing::LengthPrefixed;
    config.nal_length_size = info.nal_length_size;
    return config;
  }

  ovt_Container* container_;  // not owned; outlives the stream
  int stream_;
  fb::Codec codec_;
  std::string demuxer_name_;
  mutable std::atomic<bool> unlocated_{false};  // set by run(): some packets were not found in the file
};

// Spec (#953): Role B tracks are libavformat stream indices (no TrackInfo before WI-4.215); a packet's
// sample index is its ordinal when the demuxer has no SampleMap for it.
ovt::Result<std::unique_ptr<UnitSource>> open_packets(ovt_Container& c, int track_index) {
  using R = ovt::Result<std::unique_ptr<UnitSource>>;
  auto opened = open_demuxer(c);
  if (!opened) {
    return R::error(opened.status(), opened.message());
  }
  const std::vector<demux::StreamInfo>& streams = opened.value()->streams();
  if (track_index >= static_cast<int>(streams.size())) {
    return R::error(OVT_E_INVALID_ARG,
                    fmt::format("stream {} does not exist ({} streams)", track_index, streams.size()));
  }
  if (track_index < 0) {
    const auto it = std::ranges::find_if(streams, [](const demux::StreamInfo& s) {
      return s.media_type == AVMEDIA_TYPE_VIDEO && is_video_codec(s.codec);
    });
    if (it == streams.end()) {
      return R::error(OVT_E_UNSUPPORTED, "no H264, H265 or AV1 video stream (FR-GEN-005)");
    }
    track_index = it->avstream_index;
  }
  const demux::StreamInfo& s = streams.at(static_cast<size_t>(track_index));
  if (s.media_type != AVMEDIA_TYPE_VIDEO || !is_video_codec(s.codec)) {
    return R::error(OVT_E_UNSUPPORTED, fmt::format("stream {}: codec has no unit map", track_index));
  }
  const char* name = opened.value()->raw()->iformat != nullptr ? opened.value()->raw()->iformat->name : "unknown";
  return R::ok(std::make_unique<PacketSource>(c, track_index, s.codec, std::string(name)));
}

}  // namespace

std::unique_ptr<UnitCursor> file_span_cursor(const fb::StreamIndex& index, const io::RandomAccessFile& file) {
  return std::make_unique<FileSpanCursor>(index, file);
}

std::optional<SampleEntryConfig> parse_sample_entry_config(fb::Codec codec, std::string_view sample_entry,
                                                           std::span<const uint8_t> payload, uint64_t payload_offset) {
  SampleEntryConfig c;
  c.codec = codec;
  c.record.assign(payload.begin(), payload.end());
  c.out_of_band_parameter_sets = codec != fb::Codec::AV1 && out_of_band(sample_entry);
  const std::span<const uint8_t> rec(c.record);
  bool ok = false;
  switch (codec) {
    case fb::Codec::AV1:
      c.framing = demux::Framing::Av1Obu;
      ok = !rec.empty() && rec[0] == kAv1CMarker;
      break;
    case fb::Codec::H264:
      ok = parse_avcc(rec, payload_offset, c);
      break;
    case fb::Codec::H265:
      ok = parse_hvcc(rec, payload_offset, c);
      break;
    default:
      break;
  }
  if (!ok || c.nal_length_size == 3) {
    return std::nullopt;  // lengthSizeMinusOne 2 is reserved
  }
  return c;
}

bool carries_parameter_sets(fb::Codec codec, std::span<const uint8_t> sample,
                            std::span<const demux::UnitSpan> units) noexcept {
  return std::ranges::any_of(units, [&](const demux::UnitSpan& u) {
    if (u.length == 0 || u.offset_in_packet >= sample.size()) {
      return false;
    }
    const uint8_t b0 = sample[static_cast<size_t>(u.offset_in_packet)];
    if (codec == fb::Codec::H264) {
      const unsigned type = b0 & 0x1FU;
      return type == 7 || type == 8;
    }
    const unsigned type = (b0 >> 1U) & 0x3FU;
    return codec == fb::Codec::H265 && type >= 32 && type <= 34;
  });
}

ovt::Result<std::unique_ptr<UnitSource>> open_unit_source(ovt_Container& container, int track_index) {
  using R = ovt::Result<std::unique_ptr<UnitSource>>;
  if (container.file == nullptr || container.file->file == nullptr || track_index < -1) {
    return R::error(OVT_E_INVALID_ARG, "no file or a negative track index");
  }
  const container::UnitSourcePolicy policy = container::unit_source_policy(container.format);
  if (container.format == container::Format::Isobmff) {
    return open_isobmff(container, track_index);
  }
  if (policy == container::UnitSourcePolicy::OwnReader &&
      (container.format == container::Format::Ebml || container.format == container::Format::Mpegts)) {
    return open_reader_samples(container, track_index);  // WI-4.215b
  }
  if (policy == container::UnitSourcePolicy::Libavformat) {
    return open_packets(container, track_index);
  }
  return R::error(OVT_E_UNSUPPORTED, "no container unit source for this format");
}

ovt::Result<std::unique_ptr<UnitSource>> open_libavformat_unit_source(ovt_Container& container, int stream_index) {
  using R = ovt::Result<std::unique_ptr<UnitSource>>;
  if (container.file == nullptr || container.file->file == nullptr || stream_index < -1) {
    return R::error(OVT_E_INVALID_ARG, "no file or a negative stream index");
  }
  return open_packets(container, stream_index);
}

}  // namespace ovt::index
