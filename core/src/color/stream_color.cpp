// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_stream_color (WI-1.240a, #1356): the bitstream description of a built stream merged with its container's.

#include "color/stream_color.hpp"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "api/stream_internal.hpp"
#include "color/bitstream_probe.hpp"
#include "color/merge.hpp"
#include "container/container.hpp"
#include "container/format.hpp"
#include "container/isobmff/hdr_summary.h"
#include "index/unit_source.h"
#include "io/ovt_file.hpp"
#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::color {

namespace {

namespace bs = bitstream;

// What the probe found; the first of each kind is kept, as the §8.4.6 summary keeps them.
class Collect final : public bs::Sink {
 public:
  [[nodiscard]] bool wants_colour() const override { return !colour_; }
  void colour(bs::StreamColour s, bs::UnitPos /*at*/) override { colour_ = std::move(s); }
  void mdcv(std::string_view /*source*/, bs::UnitPos /*at*/, const bs::Mdcv& m) override { mdcv_ = mdcv_.value_or(m); }
  void cll(std::string_view /*source*/, bs::UnitPos /*at*/, const bs::Cll& c) override { cll_ = cll_.value_or(c); }
  void hdr10plus(std::string_view /*source*/, bs::UnitPos /*at*/, uint8_t /*application_version*/,
                 uint8_t /*num_windows*/, std::string /*summary*/) override {
    hdr10plus_ = true;
  }
  void dolby_rpu(std::string_view /*source*/, bs::UnitPos /*at*/, std::string /*summary*/) override { rpu_ = true; }
  void dolby_el(std::string_view /*source*/, bs::UnitPos /*at*/, std::string /*summary*/) override {}
  void note(std::string_view /*source*/, bs::UnitPos /*at*/, std::string /*summary*/) override {}

  // The bitstream description, in the shape merge_color takes as `decoded`.
  [[nodiscard]] ovt_ColorDescription description() const;

 private:
  std::optional<bs::StreamColour> colour_;
  std::optional<bs::Mdcv> mdcv_;
  std::optional<bs::Cll> cll_;
  bool hdr10plus_ = false;
  bool rpu_ = false;
};

ovt_ColorDescription Collect::description() const {
  ovt_ColorDescription d{};
  d.struct_size = sizeof(ovt_ColorDescription);
  d.primaries = bs::kUnspecified;
  d.transfer = bs::kUnspecified;
  d.matrix = bs::kUnspecified;
  if (colour_) {
    if (colour_->description_present) {
      d.primaries = colour_->triple.primaries;
      d.transfer = colour_->triple.transfer;
      d.matrix = colour_->triple.matrix;
    }
    d.full_range = colour_->triple.full_range ? 1 : 0;
    d.chroma_siting = colour_->chroma_siting;
    d.chroma_format = colour_->chroma_format;
    d.bit_depth = colour_->bit_depth;
  }
  if (mdcv_) {
    for (size_t i = 0; i < 3; ++i) {
      d.mdcv_primaries[i][0] = mdcv_->x.at(i);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index): i < 3
      d.mdcv_primaries[i][1] = mdcv_->y.at(i);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index): i < 3
    }
    d.mdcv_white_point[0] = mdcv_->wx;
    d.mdcv_white_point[1] = mdcv_->wy;
    d.mdcv_max_luminance = mdcv_->max;
    d.mdcv_min_luminance = mdcv_->min;
  }
  if (cll_) {
    d.max_cll = cll_->max_cll;
    d.max_fall = cll_->max_fall;
  }
  d.has_hdr10plus = hdr10plus_ ? 1 : 0;
  d.has_dolby_vision = rpu_ ? 1 : 0;  // profile 0: an RPU alone names no profile (merge_color prefers a record)
  return d;
}

std::optional<bs::Codec> probe_codec(fb::Codec codec) {
  switch (codec) {
    case fb::Codec::H264:
      return bs::Codec::H264;
    case fb::Codec::H265:
      return bs::Codec::H265;
    case fb::Codec::AV1:
      return bs::Codec::AV1;
    default:
      return std::nullopt;
  }
}

// The unit types that can carry colour or HDR information (bitstream_probe.hpp ignores the others).
bool wanted(bs::Codec codec, uint8_t type) {
  switch (codec) {
    case bs::Codec::H265:
      return type == 33 || type == 39 || type == 40 || type == 62 || type == 63;  // SPS, SEI, Dolby Vision
    case bs::Codec::H264:
      return type == 7 || type == 6;  // SPS, SEI
    case bs::Codec::AV1:
      return type == 1 || type == 5;  // OBU_SEQUENCE_HEADER, OBU_METADATA
  }
  return false;
}

// The units the probe reads, ascending: every unit of the first `max_raps` random access frames and every unit before
// the first of them (the parameter sets and SEI that precede it). With no random access frame: the parameter sets
// and SEI the index lists.
std::vector<uint32_t> selected_units(const fb::StreamIndex& index, bs::Codec codec, uint32_t max_raps) {
  std::vector<uint32_t> picked;
  uint32_t raps = 0;
  uint32_t first_rap_unit = UINT32_MAX;
  for (flatbuffers::uoffset_t f = 0; index.frames() != nullptr && f < index.frames()->size() && raps < max_raps; ++f) {
    const fb::FrameInfo* frame = index.frames()->Get(f);
    if (frame == nullptr || !frame->is_rap() || frame->units() == nullptr) {
      continue;
    }
    ++raps;
    for (const uint32_t u : *frame->units()) {
      picked.push_back(u);
      first_rap_unit = std::min(first_rap_unit, u);
    }
  }
  if (raps > 0) {
    for (uint32_t u = 0; u < first_rap_unit; ++u) {
      picked.push_back(u);
    }
  } else {
    for (const auto* list : {index.parameter_sets(), index.sei()}) {
      for (flatbuffers::uoffset_t k = 0; list != nullptr && k < list->size(); ++k) {
        picked.push_back(list->Get(k)->index());
      }
    }
  }
  const auto* units = index.units();
  const auto count = units != nullptr ? units->size() : 0U;
  std::erase_if(picked, [&](uint32_t u) { return u >= count || !wanted(codec, units->Get(u)->type()); });
  std::ranges::sort(picked);
  const auto [first, last] = std::ranges::unique(picked);
  picked.erase(first, last);
  return picked;
}

// Feeds the selected units to the probe, at most `bounds.max_bytes` of them. Units at their file_span are read from
// the file; the units of a Role B stream whose packets are not contiguous come from the source's cursor.
void probe_stream(const ovt_Stream& stream, const fb::StreamIndex& index, bs::Codec codec,
                  const StreamColorBounds& bounds, Collect& sink) {
  const std::vector<uint32_t> picked = selected_units(index, codec, bounds.max_sync_frames);
  if (picked.empty()) {
    return;
  }
  const io::RandomAccessFile& file = *stream.container->file->file;
  const std::unique_ptr<index::UnitCursor> cursor =
      stream.source && !stream.source->units_at_file_span() ? stream.source->cursor() : nullptr;
  uint64_t budget = 0;
  std::vector<uint8_t> bytes;
  uint32_t walked = 0;  // the cursor's next unit
  for (const uint32_t u : picked) {
    const fb::Unit* unit = index.units()->Get(u);
    if (cursor) {
      while (walked <= u && cursor->next(&bytes)) {
        ++walked;
      }
      if (walked <= u) {
        return;  // the walk ended early
      }
    } else {
      const fb::ByteSpan* span = unit->file_span();
      if (span == nullptr || budget + span->length() > bounds.max_bytes) {
        continue;
      }
      bytes.resize(span->length());
      bytes.resize(file.read(span->offset(), bytes.size(), bytes.data()));
    }
    if (budget + bytes.size() > bounds.max_bytes) {
      return;
    }
    budget += bytes.size();
    try {
      bs::probe_unit(codec, bytes, {unit->frame() != nullptr ? unit->frame()->decode_index() : -1, u}, sink);
    } catch (const ParseError&) {
      // A malformed unit ends its own probe; what was found before it stays (§8.4.6 step 2).
    }
  }
}

// The colour of the track's HdrMetadata summary: ISOBMFF tracks (Role A, numbered as the reader numbers them).
std::optional<ovt_ColorDescription> container_color(const ovt_Stream& stream) {
  const ovt_Container& c = *stream.container;
  if (c.format != container::Format::Isobmff || !c.reader || !stream.source) {
    return std::nullopt;
  }
  const int track = stream.source->track_index();
  if (track < 0 || track >= c.reader->track_count()) {
    return std::nullopt;
  }
  const std::vector<uint8_t> meta = c.reader->hdr_metadata(track, jobs::Cancel::never());
  if (meta.empty()) {
    return std::nullopt;
  }
  const auto* m = flatbuffers::GetRoot<fb::HdrMetadata>(meta.data());
  if (m == nullptr || m->color() == nullptr) {
    return std::nullopt;
  }
  return container::isobmff::color_from_image(std::vector<uint8_t>(m->color()->begin(), m->color()->end()));
}

}  // namespace

ovt_status stream_color(ovt_Stream& stream, ovt_ColorDescription& out, const StreamColorBounds& bounds) {
  const std::optional<bs::Codec> codec = probe_codec(stream.codec);
  if (!codec) {
    return OVT_E_UNSUPPORTED;
  }
  const fb::StreamIndex& index = *flatbuffers::GetRoot<fb::StreamIndex>(stream.index.data());
  Collect sink;
  probe_stream(stream, index, *codec, bounds, sink);
  const std::optional<ovt_ColorDescription> box = container_color(stream);
  MergeResult merged = merge_color(sink.description(), MergeSources{box ? &*box : nullptr, nullptr});
  if (!merged.conflict.empty() && !stream.color_conflict_logged) {
    stream.color_conflict_logged = true;
    log::write(log::Level::Warn, "index", "", "ovt_stream_color: " + merged.conflict);
  }
  merged.color.struct_size = sizeof(ovt_ColorDescription);
  out = merged.color;
  return OVT_OK;
}

}  // namespace ovt::color
