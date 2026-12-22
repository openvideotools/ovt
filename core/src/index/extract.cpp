// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_stream_extract() (chapter 12 §12.3.8, WI-1.508 step 3): the selected units of a stream re-framed as a new
// elementary stream. Annex B (H.264 / H.265): every unit behind a 4-byte start code; AUDs travel like any other
// unit. OBU (AV1): Section 5 low-overhead OBUs, each with obu_has_size_field = 1 (an Annex B OBU gets its obu_size
// field, container/obu.hpp); a temporal unit whose temporal delimiter the container stripped (ISOBMFF samples) gets
// one back, since a Section 5 stream starts every temporal unit with one (AV1 §7.5). IVF: the 32-byte header and one
// 12-byte frame header per temporal unit, the time base and timestamps as the index recorded them. The bytes come
// from the units' file spans, or from a Role B container walk when the packets are not contiguous in the file
// (index/unit_source.h), as the playback host reads them.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "api/stream_internal.hpp"
#include "container/container.hpp"
#include "container/obu.hpp"
#include "index/extract.h"
#include "index/unit_source.h"
#include "io/ovt_file.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/index.h"
#include "ovt_model_generated.h"

namespace ovt::index {

namespace {

constexpr std::array<uint8_t, 4> kStartCode = {0, 0, 0, 1};
constexpr std::array<uint8_t, 2> kTemporalDelimiter = {0x12, 0x00};  // OBU_TEMPORAL_DELIMITER, has_size_field, size 0
constexpr uint32_t kIvfHeaderSize = 32;
constexpr uint32_t kIvfDefaultRate = 30;  // time base when the index has none
constexpr uint32_t kIvfDefaultScale = 1;

template <class T>
void append_le(std::vector<uint8_t>& out, T value) {
  for (size_t i = 0; i < sizeof(T); ++i) {
    out.push_back(static_cast<uint8_t>(static_cast<uint64_t>(value) >> (8 * i)));
  }
}

template <class T>
void patch_le(std::vector<uint8_t>& out, size_t at, T value) {
  for (size_t i = 0; i < sizeof(T); ++i) {
    out[at + i] = static_cast<uint8_t>(static_cast<uint64_t>(value) >> (8 * i));
  }
}

// The bytes of each unit (prefix excluded) in ascending index order: read at the file span, or taken from a walk
// over the container's packets when they are not contiguous in the file (#1055, index/unit_source.h).
class UnitReader {
 public:
  UnitReader(const ovt_Stream& stream, const fb::StreamIndex& index)
      : index_(index), file_(*stream.container->file->file) {
    if (stream.framing == ovt::api::Framing::Container && stream.source != nullptr &&
        !stream.source->units_at_file_span()) {
      cursor_ = stream.source->cursor();
    }
  }

  // False when the unit cannot be read as stored.
  bool read(uint32_t unit, std::vector<uint8_t>& out) {
    if (cursor_ != nullptr) {
      while (next_ <= unit) {
        if (!cursor_->next(&scratch_)) {
          return false;
        }
        ++next_;
      }
      out = scratch_;
      return true;
    }
    const fb::ByteSpan* span = index_.units()->Get(unit)->file_span();
    if (span == nullptr || span->length() > std::numeric_limits<size_t>::max()) {
      return false;
    }
    out.resize(span->length());
    return out.empty() || file_.read(span->offset(), out.size(), out.data()) == out.size();
  }

 private:
  const fb::StreamIndex& index_;
  const ovt::io::RandomAccessFile& file_;
  std::unique_ptr<UnitCursor> cursor_;
  uint32_t next_ = 0;  // the walk's position: units below it were handed out
  std::vector<uint8_t> scratch_;
};

ovt_status write_annexb(UnitReader& reader, std::span<const uint32_t> units, std::vector<uint8_t>& out) {
  std::vector<uint8_t> bytes;
  for (const uint32_t u : units) {
    if (!reader.read(u, bytes) || bytes.empty()) {
      return OVT_E_CORRUPT;
    }
    out.insert(out.end(), kStartCode.begin(), kStartCode.end());
    out.insert(out.end(), bytes.begin(), bytes.end());
  }
  return OVT_OK;
}

// The IVF header fields the index gives: the coded size of the first frame among the written units and the time
// base of the frames (pts units; the IVF reader of §8.6.2 turned the file's rate / scale into exactly these).
struct IvfParams {
  uint16_t width = 0;
  uint16_t height = 0;
  uint32_t rate = kIvfDefaultRate;
  uint32_t scale = kIvfDefaultScale;
  bool timed = false;  // frame timestamps are pts; else the temporal unit ordinal
};

IvfParams ivf_params(const fb::StreamIndex& index, std::span<const uint32_t> units) {
  IvfParams p;
  const auto* frames = index.frames();
  if (frames == nullptr || frames->empty()) {
    return p;
  }
  const fb::FrameInfo* first = nullptr;
  for (const uint32_t u : units) {
    const fb::FrameId* id = index.units()->Get(u)->frame();
    if (id != nullptr && id->decode_index() >= 0 && static_cast<uint32_t>(id->decode_index()) < frames->size()) {
      first = frames->Get(static_cast<uint32_t>(id->decode_index()));
      break;
    }
  }
  if (first == nullptr) {
    first = frames->Get(0);
  }
  if (first->coded_size() != nullptr && first->coded_size()->w() > 0 && first->coded_size()->h() > 0) {
    p.width = static_cast<uint16_t>(std::min<int32_t>(first->coded_size()->w(), UINT16_MAX));
    p.height = static_cast<uint16_t>(std::min<int32_t>(first->coded_size()->h(), UINT16_MAX));
  }
  if (first->timebase_num() > 0 && first->timebase_den() > 0) {
    p.timed = true;
    p.scale = static_cast<uint32_t>(first->timebase_num());
    p.rate = static_cast<uint32_t>(first->timebase_den());
  }
  return p;
}

// Section 5 OBUs, grouped into temporal units for IVF frames. A temporal unit starts at a temporal delimiter OBU,
// or where the container sample changes (a sample is one temporal unit, its delimiter stripped: one is written).
class ObuWriter {
 public:
  ObuWriter(const fb::StreamIndex& index, std::span<const uint32_t> units, bool ivf, std::vector<uint8_t>& out)
      : index_(index), ivf_(ivf), out_(out) {
    if (ivf_) {
      params_ = ivf_params(index, units);
      out_.insert(out_.end(), {'D', 'K', 'I', 'F'});
      append_le<uint16_t>(out_, 0);
      append_le<uint16_t>(out_, kIvfHeaderSize);
      out_.insert(out_.end(), {'A', 'V', '0', '1'});
      append_le<uint16_t>(out_, params_.width);
      append_le<uint16_t>(out_, params_.height);
      append_le<uint32_t>(out_, params_.rate);
      append_le<uint32_t>(out_, params_.scale);
      append_le<uint32_t>(out_, 0);  // frame_count, patched by finish()
      append_le<uint32_t>(out_, 0);
    }
  }

  bool add(uint32_t unit, std::span<const uint8_t> stored) {
    if (!ovt::container::reframe_annexb_obu(stored, obu_)) {
      return false;
    }
    const ovt::container::ObuHeader h = ovt::container::parse_obu_header(obu_);
    const fb::Unit& u = *index_.units()->Get(unit);
    const bool delimiter = h.obu_type == ovt::container::kObuTemporalDelimiter;
    const bool new_sample = u.sample_index() >= 0 && u.sample_index() != sample_;
    if (count_ == 0 || delimiter || new_sample) {
      flush_temporal_unit();
      if (!delimiter) {
        tu_.insert(tu_.end(), kTemporalDelimiter.begin(), kTemporalDelimiter.end());
      }
      tu_pts_ = -1;
    }
    if (tu_pts_ < 0 && u.frame() != nullptr && u.frame()->decode_index() >= 0 && index_.frames() != nullptr &&
        static_cast<uint32_t>(u.frame()->decode_index()) < index_.frames()->size()) {
      tu_pts_ = index_.frames()->Get(static_cast<uint32_t>(u.frame()->decode_index()))->pts();
    }
    sample_ = u.sample_index();
    tu_.insert(tu_.end(), obu_.begin(), obu_.end());
    ++count_;
    return true;
  }

  void finish() {
    flush_temporal_unit();
    if (ivf_) {
      patch_le<uint32_t>(out_, 24, temporal_units_);
    }
  }

 private:
  void flush_temporal_unit() {
    if (tu_.empty()) {
      return;
    }
    if (ivf_) {
      const uint64_t timestamp =
          params_.timed && tu_pts_ >= 0 ? static_cast<uint64_t>(tu_pts_) : static_cast<uint64_t>(temporal_units_);
      append_le<uint32_t>(out_, static_cast<uint32_t>(std::min<size_t>(tu_.size(), UINT32_MAX)));
      append_le<uint64_t>(out_, timestamp);
    }
    out_.insert(out_.end(), tu_.begin(), tu_.end());
    tu_.clear();
    ++temporal_units_;
  }

  const fb::StreamIndex& index_;
  bool ivf_;
  std::vector<uint8_t>& out_;
  IvfParams params_;
  std::vector<uint8_t> obu_;
  std::vector<uint8_t> tu_;  // the open temporal unit
  int64_t tu_pts_ = -1;
  int32_t sample_ = -1;
  uint32_t count_ = 0;
  uint32_t temporal_units_ = 0;
};

ovt_status write_obus(const fb::StreamIndex& index, UnitReader& reader, std::span<const uint32_t> units, bool ivf,
                      std::vector<uint8_t>& out) {
  ObuWriter writer(index, units, ivf, out);
  std::vector<uint8_t> bytes;
  for (const uint32_t u : units) {
    if (!reader.read(u, bytes) || bytes.empty() || !writer.add(u, bytes)) {
      return OVT_E_CORRUPT;
    }
  }
  writer.finish();
  return OVT_OK;
}

}  // namespace

std::optional<ExtractFormat> parse_extract_format(std::string_view name) noexcept {
  if (name == "annexb") {
    return ExtractFormat::AnnexB;
  }
  if (name == "obu") {
    return ExtractFormat::Obu;
  }
  if (name == "ivf") {
    return ExtractFormat::Ivf;
  }
  return std::nullopt;
}

std::string_view extract_format_name(ExtractFormat format) noexcept {
  switch (format) {
    case ExtractFormat::AnnexB:
      return "annexb";
    case ExtractFormat::Obu:
      return "obu";
    case ExtractFormat::Ivf:
      return "ivf";
  }
  return "";
}

bool extract_format_fits(ExtractFormat format, fb::Codec codec) noexcept {
  if (format == ExtractFormat::AnnexB) {
    return codec == fb::Codec::H264 || codec == fb::Codec::H265;
  }
  return codec == fb::Codec::AV1;
}

std::optional<ExtractFormat> default_extract_format(fb::Codec codec) noexcept {
  switch (codec) {
    case fb::Codec::H264:
    case fb::Codec::H265:
      return ExtractFormat::AnnexB;
    case fb::Codec::AV1:
      return ExtractFormat::Obu;
    default:
      return std::nullopt;
  }
}

ovt_status extract_units(const ovt_Stream& stream, std::span<const uint32_t> units, ExtractFormat format,
                         std::vector<uint8_t>& out) {
  out.clear();
  if (!stream.built || stream.index.data() == nullptr || stream.container == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  if (!extract_format_fits(format, stream.codec)) {
    return OVT_E_UNSUPPORTED;
  }
  const fb::StreamIndex& index = *flatbuffers::GetRoot<fb::StreamIndex>(stream.index.data());
  const uint32_t count = index.units() == nullptr ? 0 : index.units()->size();
  std::vector<uint32_t> sorted(units.begin(), units.end());
  std::sort(sorted.begin(), sorted.end());
  sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
  if (!sorted.empty() && sorted.back() >= count) {
    return OVT_E_INVALID_ARG;
  }
  UnitReader reader(stream, index);
  return format == ExtractFormat::AnnexB ? write_annexb(reader, sorted, out)
                                         : write_obus(index, reader, sorted, format == ExtractFormat::Ivf, out);
}

}  // namespace ovt::index

OVT_API ovt_status ovt_stream_extract(ovt_Stream* stream, const uint32_t* unit_indices, size_t count,
                                      const char* to_format, ovt_Buffer* out_bytes) noexcept {
  ovt::api::clear_last_error();
  if (out_bytes != nullptr) {
    *out_bytes = ovt_Buffer{nullptr, 0};
  }
  if (stream == nullptr || out_bytes == nullptr || to_format == nullptr || (unit_indices == nullptr && count > 0) ||
      !stream->built) {
    return OVT_E_INVALID_ARG;
  }
  const auto format = ovt::index::parse_extract_format(to_format);
  if (!format) {
    // §12.2.7 names mp4 as an output format (its writer arrives in phase 4): recognised but not implemented is
    // OVT_E_UNSUPPORTED (§12.1); a name the spec does not know is OVT_E_INVALID_ARG.
    return std::string_view(to_format) == "mp4" ? OVT_E_UNSUPPORTED : OVT_E_INVALID_ARG;
  }
  try {
    std::vector<uint8_t> bytes;
    const std::span<const uint32_t> units(unit_indices, count);
    if (const ovt_status st = ovt::index::extract_units(*stream, units, *format, bytes); st != OVT_OK) {
      return st;
    }
    if (bytes.empty()) {
      return OVT_OK;  // nothing selected: *out_bytes stays {NULL, 0}
    }
    return ovt::api::make_buffer(bytes.data(), bytes.size(), out_bytes);
  } catch (...) {
    return ovt::api::record_current_exception("index");
  }
}
