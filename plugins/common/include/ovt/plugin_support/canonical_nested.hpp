// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: BSD-2-Clause
//
// Canonical nested buffers for analysis plugins (#1809). A plugin writes Block.ext, FrameInfo.ref_state and
// FrameAnalysis.filter_params as nested FlatBuffers whose bytes the host copies as they are (chapter 06 §6.3.3,
// §6.9 V-032; spec-question #1803), so the plugin owes their canonical form: children in field-id order, fields in
// 8/4/2/1-byte passes in reverse field-id order, no stored defaults, no empty optional vectors, no shared strings.
// A hand-written Builder sequence rarely meets that; the conformance harness (chapter 14 §14.6.1, WI-2.153)
// rejects the record when it does not. finish_canonical() re-serialises the finished table through the generated
// object API: Pack() emits exactly the layout ovt::model::canonicalize() reproduces (plugins/common/tests checks
// that), at about 0.2 µs for a 200-byte AvcMb (GCC 13, -O2), 1.5 ms for the 7 250 macroblocks of a 1080p H.264
// frame. Written for this project from the FlatBuffers object API alone; it shares no code with canonicalize().

#ifndef OVT_PLUGINS_COMMON_CANONICAL_NESTED_HPP
#define OVT_PLUGINS_COMMON_CANONICAL_NESTED_HPP

#include <flatbuffers/flatbuffers.h>

#include <cstdint>
#include <vector>

namespace ovt::plugin_support {

/// Finishes @p root in @p fbb and returns the buffer in canonical form, without a file identifier (§6.3.3).
/// A nested buffer inside the table (a `[ubyte]` palette) is copied as it is: build it with this function too.
/// @p fbb is cleared and may be reused; its ForceDefaults setting is switched off. Pass a builder dedicated to
/// the nested table, never the record's own FrameAnalysis builder: the clear would wipe the record.
/// @tparam Table the generated table type (ovt::fb::AvcMb, ovt::fb::HevcCu, ...).
template <class Table>
std::vector<std::uint8_t> finish_canonical(flatbuffers::FlatBufferBuilder& fbb, flatbuffers::Offset<Table> root) {
  fbb.Finish(root);
  typename Table::NativeTableType object;
  flatbuffers::GetRoot<Table>(fbb.GetBufferPointer())->UnPackTo(&object);
  fbb.Clear();
  fbb.ForceDefaults(false);
  fbb.Finish(Table::Pack(fbb, &object));
  const auto span = fbb.GetBufferSpan();
  std::vector<std::uint8_t> out(span.begin(), span.end());
  fbb.Clear();
  return out;
}

}  // namespace ovt::plugin_support

#endif  // OVT_PLUGINS_COMMON_CANONICAL_NESTED_HPP
