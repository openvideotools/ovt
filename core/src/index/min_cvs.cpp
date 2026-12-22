// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_stream_min_cvs_units() (chapter 12 §12.3.8, WI-1.508 step 2): the smallest decodable sequence that contains
// one frame. The chain runs from the random access point at or before the target (§7.4.2 S11) to the target in
// decode order, preceded by the parameter sets a decoder starting there needs: the last one of each (type, id)
// before the chain, the rule the analysis session and the playback host share (analysis/session.hpp). Two codec
// pitfalls of the WI block: an H.265 RASL picture after a CRA is not decodable from that CRA, so its chain starts at
// the previous RAP; an AV1 show_existing_frame picture needs the chain of the frame it shows.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <unordered_set>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "analysis/session.hpp"
#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "api/stream_internal.hpp"
#include "container/container.hpp"
#include "index/extract.h"
#include "io/ovt_file.hpp"
#include "ovt/index.h"
#include "ovt_model_generated.h"

namespace ovt::index {

namespace {

// The random access point the chain to `target` starts from (§12.2.7 Notes / pitfalls).
int32_t chain_start(const ovt_Stream& stream, const fb::StreamIndex& index, int32_t target) {
  const fb::FrameInfo& frame = *index.frames()->Get(static_cast<uint32_t>(target));
  int64_t anchor = target;
  if (index.codec() == fb::Codec::AV1 && frame.show_existing_of() >= 0 && frame.show_existing_of() < target) {
    anchor = frame.show_existing_of();  // the shown frame's chain contains the shown frame
  }
  int32_t rap = stream.raps.rap_before(anchor);
  if (rap < 0) {
    return 0;  // no RAP at all before the target: the whole stream up to it is the best a caller can get
  }
  if (anchor == target && stream.raps.skip_when_starting_at_rap(target) && rap > 0) {
    const int32_t previous = stream.raps.rap_before(rap - 1);
    if (previous >= 0) {
      rap = previous;  // RASL after a CRA / BLA_W_LP: decodable only from the RAP before
    }
  }
  return rap;
}

// True for a unit that carries picture data: an H.264 slice (types 1 to 5), an H.265 VCL NAL (types 0 to 31) or an
// AV1 frame, frame header or tile group OBU.
bool is_vcl(fb::Codec codec, uint32_t type) {
  switch (codec) {
    case fb::Codec::H264:
      return type >= 1 && type <= 5;
    case fb::Codec::H265:
      return type <= 31;
    case fb::Codec::AV1:
      return type == 3 || type == 4 || type == 6;
    default:
      return false;
  }
}

}  // namespace

ovt_status min_cvs_units(const ovt_Stream& stream, int decode_index, bool with_sei, std::vector<uint32_t>& out) {
  out.clear();
  if (!stream.built || stream.index.data() == nullptr || stream.container == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  const fb::StreamIndex& index = *flatbuffers::GetRoot<fb::StreamIndex>(stream.index.data());
  const auto* frames = index.frames();
  const auto* units = index.units();
  if (frames == nullptr || units == nullptr || decode_index < 0 ||
      static_cast<uint32_t>(decode_index) >= frames->size()) {
    return OVT_E_INVALID_ARG;
  }
  const int32_t rap = chain_start(stream, index, decode_index);
  const auto* rap_units = frames->Get(static_cast<uint32_t>(rap))->units();
  const auto* target_units = frames->Get(static_cast<uint32_t>(decode_index))->units();
  if (rap_units == nullptr || rap_units->empty() || target_units == nullptr || target_units->empty()) {
    return OVT_E_CORRUPT;  // a frame without units cannot come out of the builder (§7.4.2 S5)
  }
  // The frame's units include the non-VCL units collected before its first VCL unit (parameter sets, SEI, AUD).
  const uint32_t first = *std::min_element(rap_units->begin(), rap_units->end());
  const uint32_t last = std::min(*std::max_element(target_units->begin(), target_units->end()), units->size() - 1);
  if (first > last) {
    return OVT_E_CORRUPT;
  }
  std::unordered_set<uint32_t> sei;
  if (!with_sei && index.sei() != nullptr) {
    for (const fb::Unit* u : *index.sei()) {
      sei.insert(u->index());
    }
  }
  // The parameter sets the RAP needs: the last of each (type, id) before its first VCL unit. One the RAP frame carries
  // itself lies in [first, last] already, so only those before `first` are prepended (the chain stays minimal).
  uint32_t first_vcl = last + 1;
  for (const uint32_t u : *rap_units) {
    if (u < first_vcl && is_vcl(index.codec(), units->Get(u)->type())) {
      first_vcl = u;
    }
  }
  const ovt::io::RandomAccessFile& file = *stream.container->file->file;
  for (const uint32_t u : ovt::analysis::parameter_set_units_before(index, first_vcl, file)) {
    if (u < first) {
      out.push_back(u);  // ascending
    }
  }
  out.reserve(out.size() + static_cast<size_t>(last - first) + 1);
  for (uint32_t u = first; u <= last; ++u) {
    if (sei.empty() || !sei.contains(u)) {
      out.push_back(u);
    }
  }
  return OVT_OK;
}

}  // namespace ovt::index

OVT_API ovt_status ovt_stream_min_cvs_units(ovt_Stream* stream, int decode_index, int with_sei,
                                            ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (out != nullptr) {
    *out = ovt_Buffer{nullptr, 0};
  }
  if (stream == nullptr || out == nullptr || !stream->built) {
    return OVT_E_INVALID_ARG;
  }
  try {
    std::vector<uint32_t> units;
    if (const ovt_status st = ovt::index::min_cvs_units(*stream, decode_index, with_sei != 0, units); st != OVT_OK) {
      return st;
    }
    flatbuffers::FlatBufferBuilder fbb(units.size() * sizeof(uint32_t) + 64);
    fbb.Finish(ovt::fb::CreateUIntListDirect(fbb, &units));
    return ovt::api::make_buffer(fbb.GetBufferPointer(), fbb.GetSize(), out);
  } catch (...) {
    return ovt::api::record_current_exception("index");
  }
}
