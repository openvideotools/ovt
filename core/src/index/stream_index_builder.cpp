// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The StreamIndex builder state machine (chapter 7 §7.4.2, WI-1.121): unit records (S2, S3), the frame
// bookkeeping shared by every codec (S5 open / extend, S7 size accounting, S8), the fallback time base of
// chapter 6 §6.2.6 and the serialisation of the result (S10). Per-codec dispatch (S4, S6) is behind
// CodecDispatch; the display order (S9) is display_order.cpp. WI-1.125 adds the lazy-tree policy of §7.4.5 (the
// dispatch asks BuilderCore::record_full_tree) and the partial index of §7.4.6 (finish_partial); its memory rule
// ("the memory of the index is its bytes, not its trees") puts every recorded tree into the index buffer as its
// unit arrives (BuilderCore::store_tree), so that S10 only appends the records.

#include "ovt/cxx/index/stream_index_builder.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "index/builder_internal.h"
#include "ovt/cxx/model/frame_rate.hpp"

namespace ovt::index {

namespace {

using syntax::Severity;

constexpr std::string_view kDiagNoUnits = "SYN-GEN-0101";  // Error, §7.4.7
// SYN-GEN-0104 (Info, chapter 6 §6.2.6) is ovt::model::kFrameCountBaseCode, shared with its consumers (#1539).
// §7.9 rows of the two codes below (#1539 points 1 and 3, rc126).
constexpr std::string_view kDiagImplausibleTiming = "SYN-GEN-0106";  // Warning, chapter 6 §6.2.6
constexpr std::string_view kDiagNominalRate = "SYN-H264-0108";       // Info, chapter 6 §6.2.6
constexpr std::string_view kDiagTruncated = "SYN-GEN-0103";          // Warning, §7.4.6 partial index

// Registry severity (§7.9) of a unit scanner finding: BR-0009 and SYN-GEN-0004 are Warnings, the rest Errors.
Severity scan_severity(std::string_view code) noexcept {
  return code == "BR-0009" || code == "SYN-GEN-0004" ? Severity::Warning : Severity::Error;
}

flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<fb::Diagnostic>>> write_diagnostics(
    flatbuffers::FlatBufferBuilder& fbb, const std::vector<DiagRec>& diags) {
  if (diags.empty()) {
    return 0;
  }
  std::vector<flatbuffers::Offset<fb::Diagnostic>> out;
  out.reserve(diags.size());
  for (const DiagRec& d : diags) {
    const auto code = fbb.CreateSharedString(d.code);
    const auto message = fbb.CreateString(d.message);
    const fb::BitSpan span(d.span.bit_offset, d.span.bit_length);
    out.push_back(fb::CreateDiagnostic(fbb, static_cast<fb::Severity>(d.severity), code, message, &span));
  }
  return fbb.CreateVector(out);
}

// `header` is the unit's recorded tree in `fbb` (0 for none): UnitRec::header when `fbb` is the core's index,
// a copy otherwise.
flatbuffers::Offset<fb::Unit> write_unit(flatbuffers::FlatBufferBuilder& fbb, const UnitRec& u, uint32_t index,
                                         int32_t display_index, flatbuffers::Offset<fb::SyntaxNode> header) {
  const auto type_name = fbb.CreateSharedString(u.type_name.data(), u.type_name.size());
  const auto epb = u.epb_positions.empty() ? 0 : fbb.CreateVector(u.epb_positions);
  const auto diags = write_diagnostics(fbb, u.diagnostics);
  const fb::ByteSpan file_span(u.file_offset, u.length);
  const fb::ByteSpan prefix_span(u.prefix_span.offset, u.prefix_span.length);
  const fb::FrameId frame(u.frame, display_index);
  fb::UnitBuilder b(fbb);
  b.add_index(index);
  b.add_file_span(&file_span);
  b.add_prefix_span(&prefix_span);
  b.add_type(u.type);
  b.add_type_name(type_name);
  b.add_layer_id(u.layer_id);
  b.add_temporal_id(u.temporal_id);
  b.add_epb_positions(epb);
  b.add_frame(&frame);
  b.add_header(header);
  b.add_sample_index(u.sample_index);
  b.add_diagnostics(diags);
  return b.Finish();
}

// FrameId of the frame `decode_index` of `frames`, with display_index -1 when the frame is unknown (a missing or
// H.264 non-existing reference keeps decode_index -1, which the host leaves unresolved).
fb::FrameId frame_id_of(std::span<const FrameRec> frames, int32_t decode_index) {
  const auto d = static_cast<size_t>(decode_index);
  if (decode_index < 0 || d >= frames.size() || frames[d].decode_index != decode_index) {
    return {decode_index, -1};
  }
  return {decode_index, frames[d].display_index};
}

// The node `name` in `n` or below it (at most `depth` levels down), null if there is none.
// NOLINTNEXTLINE(misc-no-recursion)
const fb::SyntaxNode* find_node(const fb::SyntaxNode& n, std::string_view name, int depth) {
  if (n.name() != nullptr && n.name()->string_view() == name) {
    return &n;
  }
  if (depth <= 0 || n.children() == nullptr) {
    return nullptr;
  }
  for (const fb::SyntaxNode* c : *n.children()) {
    if (const fb::SyntaxNode* r = find_node(*c, name, depth - 1); r != nullptr) {
      return r;
    }
  }
  return nullptr;
}

// The recorded header tree of the first slice (base-layer VCL unit) of `f`, null where the lazy policy of §7.4.5 left
// it out (WI-4.113: the syntax-node fields of ref_state are null then). The pointer holds until the next write to the
// core's index.
const fb::SyntaxNode* first_slice_tree(const BuilderCore& core, const FrameRec& f, fb::Codec codec) {
  for (const uint32_t u : f.units) {
    const UnitRec& rec = core.units[u];
    const bool vcl = codec == fb::Codec::H265 ? rec.type < 32 : (rec.type >= 1 && rec.type <= 5);
    if (vcl) {
      return core.recorded_tree(u);
    }
  }
  return nullptr;
}

// FrameInfo.ref_state for H.265 (§7.5 A6, #1599; WI-4.113, #1610): HevcRps with the five RPS subsets, the
// st_ref_pic_set node of the first slice segment (when the slice signals its own set and its tree is recorded),
// RefPicList0/1 of the first slice segment, and the counters of RefStateRec.
std::vector<uint8_t> hevc_ref_state(const BuilderCore& core, const FrameRec& f, std::span<const FrameRec> frames) {
  const RefArena& refs = core.refs;
  const RefStateRec& st = refs.states[static_cast<size_t>(f.ref_state)];
  flatbuffers::FlatBufferBuilder nb(512);
  flatbuffers::Offset<fb::SyntaxNode> st_node = 0;
  if (const fb::SyntaxNode* tree = first_slice_tree(core, f, fb::Codec::H265); tree != nullptr) {
    if (const fb::SyntaxNode* n = find_node(*tree, "st_ref_pic_set", 3); n != nullptr) {
      st_node = syntax::copy_syntax_node(nb, *n);
    }
  }
  const std::span<const RpsPicRec> all(refs.rps);
  std::array<flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<fb::HevcRpsPic>>>, 5> subsets{};
  for (size_t k = 0; k < subsets.size(); ++k) {
    std::vector<flatbuffers::Offset<fb::HevcRpsPic>> pics;
    for (const RpsPicRec& r : all.subspan(st.rps[k].begin, st.rps[k].size)) {
      const fb::FrameId id = frame_id_of(frames, r.decode_index);
      pics.push_back(fb::CreateHevcRpsPic(nb, &id, r.poc, r.used_by_curr, r.long_term, r.msb));
    }
    subsets[k] = nb.CreateVector(pics);
  }
  const std::span<const RpsPicRec> lt_curr = all.subspan(st.rps[3].begin, st.rps[3].size);
  std::array<flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<fb::HevcRpsPic>>>, 2> lists{};
  for (size_t x = 0; x < lists.size(); ++x) {
    std::vector<flatbuffers::Offset<fb::HevcRpsPic>> pics;
    for (const RefSlotRec& r : refs.get_slots(f.ref_lists[x])) {
      const fb::FrameId id = frame_id_of(frames, r.decode_index);
      uint8_t msb = 255;
      if (r.long_term) {
        for (const RpsPicRec& e : lt_curr) {
          if (e.decode_index == r.decode_index && e.poc == static_cast<int32_t>(r.poc)) {
            msb = e.msb;
          }
        }
      }
      pics.push_back(fb::CreateHevcRpsPic(nb, &id, static_cast<int32_t>(r.poc), true, r.long_term, msb));
    }
    lists[x] = nb.CreateVector(pics);
  }
  nb.Finish(fb::CreateHevcRps(nb, static_cast<int32_t>(f.poc), st.st_rps_sps_flag, st.st_rps_idx, st_node,
                              f.num_pic_total_curr, subsets[0], subsets[1], subsets[2], subsets[3], subsets[4],
                              lists[0], lists[1], st.collocated_from_l0, st.collocated_ref_idx, st.no_rasl_output,
                              st.pic_output, st.dpb_fullness, st.max_dec_pic_buffering_minus1, st.max_num_reorder,
                              st.max_latency_increase_plus1));
  const std::span<const uint8_t> bytes(nb.GetBufferPointer(), nb.GetSize());
  return {bytes.begin(), bytes.end()};
}

// The parsed ref_pic_list_modification() node split into the two schema nodes: the children before
// ref_pic_list_modification_flag_l1 (flag and operations of list 0) and from it on (list 1), each under a node named
// like its list. A P slice has no list 1 (null); a slice without the node (I) has neither.
// Ruled in #2036 (folded into the spec by rc153): chapter 6 has one node per list, the syntax table one structure for
// both.
std::pair<flatbuffers::Offset<fb::SyntaxNode>, flatbuffers::Offset<fb::SyntaxNode>> modification_nodes(
    flatbuffers::FlatBufferBuilder& nb, const BuilderCore& core, const FrameRec& f) {
  const fb::SyntaxNode* tree = first_slice_tree(core, f, fb::Codec::H264);
  const fb::SyntaxNode* node = tree == nullptr ? nullptr : find_node(*tree, "ref_pic_list_modification", 3);
  if (node == nullptr || node->children() == nullptr) {
    return {0, 0};
  }
  std::array<std::vector<flatbuffers::Offset<fb::SyntaxNode>>, 2> kids;
  size_t list = 0;
  for (const fb::SyntaxNode* c : *node->children()) {
    if (c->name() != nullptr && c->name()->string_view() == "ref_pic_list_modification_flag_l1") {
      list = 1;
    }
    kids[list].push_back(syntax::copy_syntax_node(nb, *c));
  }
  std::array<flatbuffers::Offset<fb::SyntaxNode>, 2> out{};
  for (size_t x = 0; x < out.size(); ++x) {
    if (kids[x].empty()) {
      continue;
    }
    const auto name = nb.CreateString(x == 0 ? "ref_pic_list_modification_l0" : "ref_pic_list_modification_l1");
    const auto spec_ref = nb.CreateString("H.264 7.3.3.1");
    const auto children = nb.CreateVector(kids[x]);
    fb::SyntaxNodeBuilder b(nb);
    b.add_name(name);
    b.add_spec_ref(spec_ref);
    b.add_children(children);
    out[x] = b.Finish();
  }
  return {out[0], out[1]};
}

// FrameInfo.ref_state for H.264 (§7.5 A6, #1599; WI-4.113, #1610): AvcRefMarking whose RefPicList0/1 index dpb_after.
// dpb_after holds the frame stores after marking (is_reference) and, after them, any referenced store the marking
// dropped (is_reference = false). A non-existing frame (frame_num gap) is the byte -1 (0xFF): no reference picture,
// and so is a store beyond the 127 a byte can index (never reached by a conforming stream, whose DPB holds at most
// 16). A store that survives the marking carries the DPB's own state (FrameNum, FrameNumWrap, PicNum,
// LongTermPicNum, long-term mark, decoded fields and both order counts); a dropped store only what the index
// keeps of its frame (frame_num, POC, the long-term flag of the lists that named it).
// Ruled in #2036 (folded into the spec by rc153): the order counts of a surviving store are the DPB's own (#1599 wrote
// FrameInfo.poc into both). Ruled in #2036 (folded into the spec by rc153): is_output_needed is "not computed" (always
// false) for H.264 until an output model for C.4 exists; H.265 follows C.5.2 (ruling on #2036 point 2). The
// RefPicList0/1 bytes of `f`: indices into `stores`, which gains the referenced stores that the marking dropped.
std::array<std::vector<int8_t>, 2> avc_list_bytes(const RefArena& refs, const FrameRec& f,
                                                  std::vector<int32_t>& stores) {
  constexpr int8_t kNoPic = -1;
  constexpr ptrdiff_t kMaxStore = 127;
  std::array<std::vector<int8_t>, 2> lists{};
  for (size_t x = 0; x < lists.size(); ++x) {
    for (const RefSlotRec& r : refs.get_slots(f.ref_lists[x])) {
      if (r.decode_index < 0) {
        lists[x].push_back(kNoPic);
        continue;
      }
      auto it = std::ranges::find(stores, r.decode_index);
      if (it == stores.end()) {
        it = stores.insert(stores.end(), r.decode_index);
      }
      const ptrdiff_t pos = it - stores.begin();
      lists[x].push_back(pos < kMaxStore ? static_cast<int8_t>(pos) : kNoPic);
    }
  }
  return lists;
}

// The first slice's memory_management_control_operations; an operand an operation does not have is -1.
flatbuffers::Offset<flatbuffers::Vector<flatbuffers::Offset<fb::AvcMmco>>> avc_mmco_vector(
    flatbuffers::FlatBufferBuilder& nb, const RefArena& refs, const RefStateRec& st) {
  std::vector<flatbuffers::Offset<fb::AvcMmco>> mmco;
  for (const MmcoRec& m : std::span<const MmcoRec>(refs.mmcos).subspan(st.mmco.begin, st.mmco.size)) {
    const auto signed_of = [&](bool has, uint32_t v) { return has ? static_cast<int32_t>(v) : -1; };
    mmco.push_back(fb::CreateAvcMmco(
        nb, static_cast<uint8_t>(m.op), signed_of(m.op == 1 || m.op == 3, m.difference_of_pic_nums_minus1),
        signed_of(m.op == 2, m.long_term_pic_num), signed_of(m.op == 3 || m.op == 6, m.long_term_frame_idx),
        signed_of(m.op == 4, m.max_long_term_frame_idx_plus1)));
  }
  return nb.CreateVector(mmco);
}

// The snapshot of store `decode_index` in the closest earlier picture (at most 16 back) whose marking held it, or null.
const StoreRec* last_snapshot_of(const RefArena& refs, std::span<const FrameRec> frames, const FrameRec& f,
                                 int32_t decode_index) {
  constexpr int32_t kLookBack = 16;
  for (int32_t back = 1; back <= kLookBack && f.decode_index - back >= 0; ++back) {
    const auto k = static_cast<size_t>(f.decode_index - back);
    if (k >= frames.size() || frames[k].ref_state < 0) {
      continue;
    }
    const RefStateRec& st = refs.states[static_cast<size_t>(frames[k].ref_state)];
    const std::span<const StoreRec> snap =
        std::span<const StoreRec>(refs.stores).subspan(st.stores.begin, st.stores.size);
    const auto it = std::ranges::find(snap, decode_index, &StoreRec::decode_index);
    if (it != snap.end()) {
      return &*it;
    }
  }
  return nullptr;
}

// One AvcRefPic of `stores[i]`: the DPB's own state for a store that survived the marking (the first `kept` ones),
// else what the index keeps of its frame.
flatbuffers::Offset<fb::AvcRefPic> avc_ref_pic(flatbuffers::FlatBufferBuilder& nb, const RefArena& refs,
                                               const FrameRec& f, std::span<const StoreRec> snapshot,
                                               std::span<const FrameRec> frames, std::span<const int32_t> stores,
                                               size_t i, size_t kept) {
  const fb::FrameId id = frame_id_of(frames, stores[i]);
  const auto snap = std::ranges::find(snapshot, stores[i], &StoreRec::decode_index);
  if (i < kept && snap != snapshot.end()) {
    return fb::CreateAvcRefPic(nb, &id, snap->frame_num, snap->frame_num_wrap, snap->pic_num, snap->long_term_pic_num,
                               snap->long_term, true, false, snap->structure, snap->top_poc, snap->bottom_poc);
  }
  bool long_term = false;
  for (const auto& list : f.ref_lists) {
    for (const RefSlotRec& r : refs.get_slots(list)) {
      long_term = long_term || (r.decode_index == stores[i] && r.long_term);
    }
  }
  const auto d = static_cast<size_t>(stores[i]);
  const bool known = stores[i] >= 0 && d < frames.size();
  // The dropped store's own state is the DPB's last record of it: the snapshot of the closest earlier picture that held
  // it. That record has the values the DPB stored, which differ from the frame's own FrameInfo.poc / frame_num after a
  // memory_management_control_operation 5 (8.2.1: the picture's order counts become tempPicOrderCnt-relative and its
  // frame_num 0, and later pictures see it that way; #2060). Without one, the frame's own values.
  if (const StoreRec* last = last_snapshot_of(refs, frames, f, stores[i]); last != nullptr) {
    return fb::CreateAvcRefPic(nb, &id, last->frame_num, 0, -1, -1, long_term, i < kept, false, last->structure,
                               last->top_poc, last->bottom_poc);
  }
  const int32_t poc = known ? static_cast<int32_t>(frames[d].poc) : 0;
  const int32_t frame_num = known ? std::max(0, frames[d].frame_num) : 0;
  return fb::CreateAvcRefPic(nb, &id, frame_num, 0, -1, -1, long_term, i < kept, false, fb::PictureStructure::Frame,
                             poc, poc);
}

std::vector<uint8_t> avc_ref_state(const BuilderCore& core, const FrameRec& f, std::span<const FrameRec> frames) {
  const RefArena& refs = core.refs;
  const RefStateRec& st = refs.states[static_cast<size_t>(f.ref_state)];
  const std::span<const StoreRec> snapshot =
      std::span<const StoreRec>(refs.stores).subspan(st.stores.begin, st.stores.size);
  const std::span<const int32_t> after = refs.get(f.dpb_after);
  std::vector<int32_t> stores(after.begin(), after.end());
  const size_t kept = stores.size();
  const std::array<std::vector<int8_t>, 2> lists = avc_list_bytes(refs, f, stores);
  flatbuffers::FlatBufferBuilder nb(512);
  const auto [mod_l0, mod_l1] = modification_nodes(nb, core, f);
  const auto mmco_vec = avc_mmco_vector(nb, refs, st);
  std::vector<flatbuffers::Offset<fb::AvcRefPic>> pics;
  pics.reserve(stores.size());
  for (size_t i = 0; i < stores.size(); ++i) {
    pics.push_back(avc_ref_pic(nb, refs, f, snapshot, frames, stores, i, kept));
  }
  const auto dpb = nb.CreateVector(pics);
  const auto l0 = nb.CreateVector(lists[0]);
  const auto l1 = nb.CreateVector(lists[1]);
  nb.Finish(fb::CreateAvcRefMarking(nb, static_cast<uint32_t>(std::max(0, f.frame_num)), st.idr_pic_id,
                                    st.no_output_of_prior_pics, st.long_term_reference, st.adaptive_marking, mmco_vec,
                                    l0, l1, mod_l0, mod_l1, dpb, st.max_num_ref_frames, st.gaps_in_frame_num));
  const std::span<const uint8_t> bytes(nb.GetBufferPointer(), nb.GetSize());
  return {bytes.begin(), bytes.end()};
}

flatbuffers::Offset<fb::FrameInfo> write_frame(flatbuffers::FlatBufferBuilder& fbb, const FrameRec& f,
                                               const BuilderCore& core, const SampleTiming& t, fb::Codec codec,
                                               std::span<const FrameRec> frames) {
  const RefArena& refs = core.refs;
  const auto units = fbb.CreateVector(f.units);
  const std::span<const int32_t> declared = refs.get(f.declared_refs);
  const std::span<const int32_t> after = refs.get(f.dpb_after);
  const auto declared_refs = declared.empty() ? 0 : fbb.CreateVector(declared.data(), declared.size());
  const auto dpb_after = after.empty() ? 0 : fbb.CreateVector(after.data(), after.size());
  // ref_state for every picture whose first slice was parsed, I pictures included (WI-4.113: the RPS and the
  // marking operations are there too); a picture without one (an unparsed or other-layer slice) carries none.
  // Ruled in #2036 (folded into the spec by rc153): §7.4.4 (#1599) wrote it only for a first slice with a non-empty
  // list.
  flatbuffers::Offset<flatbuffers::Vector<uint8_t>> ref_state;
  flatbuffers::Offset<flatbuffers::String> ref_state_type;
  if (f.ref_state >= 0 && (codec == fb::Codec::H264 || codec == fb::Codec::H265)) {
    const std::vector<uint8_t> nested =
        codec == fb::Codec::H265 ? hevc_ref_state(core, f, frames) : avc_ref_state(core, f, frames);
    ref_state = fbb.CreateVector(nested);
    ref_state_type = fbb.CreateString(codec == fb::Codec::H265 ? "HevcRps" : "AvcRefMarking");
  }
  const fb::FrameId id(f.decode_index, f.display_index);
  fb::FrameInfoBuilder b(fbb);
  if (!ref_state.IsNull()) {
    b.add_ref_state(ref_state);
    b.add_ref_state_type(ref_state_type);
  }
  b.add_id(&id);
  b.add_type(f.type);
  b.add_shown(f.shown);
  b.add_show_existing_of(f.show_existing_of);
  b.add_structure(f.structure);
  b.add_temporal_id(f.temporal_id);
  b.add_layer_id(f.layer_id);
  b.add_is_rap(f.is_rap);
  b.add_poc(f.poc);
  b.add_pts(t.pts);
  b.add_dts(t.dts);
  b.add_timebase_num(t.timebase_num);
  b.add_timebase_den(t.timebase_den);
  b.add_size_bytes(f.size_bytes);
  b.add_units(units);
  b.add_coded_size(&f.coded_size);
  b.add_crop(&f.crop);
  b.add_chroma_format(f.chroma_format);
  b.add_bit_depth_luma(f.bit_depth_luma);
  b.add_bit_depth_chroma(f.bit_depth_chroma);
  b.add_qp_base(f.qp_base);
  b.add_declared_refs(declared_refs);
  b.add_dpb_after(dpb_after);
  b.add_frame_num(f.frame_num);
  b.add_slice_count(f.slice_count);
  return b.Finish();
}

// Chapter 6 §6.2.6: a frame keeps the container timing of its sample; without one, pts counts display slots and
// dts decode slots in the stream's own time base (VUI / timing_info), or in 1/1 with Info SYN-GEN-0104. `untimed`
// comes back true when some frame has no container timing; the caller then appends the timing diagnostics (this
// function does not touch the core).
std::vector<SampleTiming> frame_timing(const BuilderCore& core, bool& untimed) {
  std::vector<SampleTiming> out(core.frames.size());
  untimed =
      std::any_of(core.frames.begin(), core.frames.end(), [](const FrameRec& f) { return !f.timing.has_value(); });
  const StreamTiming st = core.timing.value_or(StreamTiming{});
  // A frame that is never output (display_index -1) takes the pts of the next output frame in decode order.
  // SPEC-ASSUMPTION(#641): §6.2.6 gives no pts for such a frame.
  int64_t shown = 0;
  for (const FrameRec& f : core.frames) {
    shown = std::max<int64_t>(shown, int64_t{f.display_index} + 1);
  }
  int64_t next_pts = shown * st.ticks_per_frame;
  for (size_t i = core.frames.size(); i-- > 0;) {
    const FrameRec& f = core.frames[i];
    if (f.timing) {
      out[i] = *f.timing;
      continue;
    }
    if (f.display_index >= 0) {
      next_pts = int64_t{f.display_index} * st.ticks_per_frame;
    }
    out[i] = SampleTiming{next_pts, int64_t{f.decode_index} * st.ticks_per_frame, st.timebase_num, st.timebase_den};
  }
  return out;
}

}  // namespace

DiagRec diag_from(const ParseError& e) {
  return DiagRec{Severity::Error, e.code, e.what(), BitSpan{e.bit_offset, 0}};
}

// ---- BuilderCore ---------------------------------------------------------------------------------------------

FrameRec& BuilderCore::start_frame(uint32_t unit) {
  finish_frame();
  FrameRec f;
  f.decode_index = next_decode_index_++;
  f.units = std::move(pending_);
  pending_.clear();
  f.units.push_back(unit);
  for (const uint32_t v : f.units) {
    units[v].frame = f.decode_index;
  }
  // "pts/dts/timebase from the container (the first unit's sample)" (S6): the sample of the unit that starts the
  // frame, which for every container is also the sample of the non-VCL units collected before it.
  f.timing = units[unit].timing;
  open_ = std::move(f);
  return *open_;
}

void BuilderCore::store_tree(uint32_t unit, syntax::SyntaxNodeBuffer tree, std::string_view root_name) {
  if (tree.empty()) {
    return;
  }
  tree.set_root_name(root_name);
  units[unit].header = tree.to_flatbuffer(index_);
}

flatbuffers::Offset<fb::SyntaxNode> BuilderCore::copy_tree(flatbuffers::FlatBufferBuilder& dst, uint32_t unit) const {
  const flatbuffers::Offset<fb::SyntaxNode> header = units[unit].header;
  if (header.IsNull()) {
    return 0;
  }
  // The tree is complete in the unfinished index (a FlatBuffer table is self-contained, read relative to its own
  // position); the pointer holds until the next write to index_.
  return syntax::copy_syntax_node(dst, *flatbuffers::GetTemporaryPointer(index_, header));
}

const fb::SyntaxNode* BuilderCore::recorded_tree(uint32_t unit) const {
  if (unit >= units.size() || units[unit].header.IsNull()) {
    return nullptr;
  }
  return flatbuffers::GetTemporaryPointer(index_, units[unit].header);
}

std::vector<uint8_t> BuilderCore::tree_bytes(uint32_t unit) const {
  if (unit >= units.size() || units[unit].header.IsNull()) {
    return {};
  }
  flatbuffers::FlatBufferBuilder fbb(4096);
  fbb.Finish(copy_tree(fbb, unit));
  const std::span<const uint8_t> out(fbb.GetBufferPointer(), fbb.GetSize());
  return {out.begin(), out.end()};
}

void BuilderCore::extend_frame(uint32_t unit) {
  if (!open_) {
    return;
  }
  for (const uint32_t v : pending_) {
    open_->units.push_back(v);
    units[v].frame = open_->decode_index;
  }
  pending_.clear();
  open_->units.push_back(unit);
  units[unit].frame = open_->decode_index;
}

void BuilderCore::finish_frame() {
  if (!open_) {
    return;
  }
  uint64_t size = 0;
  for (const uint32_t v : open_->units) {
    size += units[v].length + units[v].prefix_span.length;  // S7: prefix bytes are the AU's bytes in the file
  }
  open_->size_bytes = size;
  frames.push_back(std::move(*open_));
  open_.reset();
}

uint32_t BuilderCore::first_open_unit() const noexcept {
  if (!pending_.empty()) {
    return pending_.front();
  }
  if (open_ && !open_->units.empty()) {
    return open_->units.front();
  }
  return static_cast<uint32_t>(units.size());
}

void BuilderCore::unit_diagnostic(uint32_t unit, DiagRec d) {
  diagnostics.push_back(DiagRec{d.severity, d.code, fmt::format("unit {}: {}", unit, d.message), d.span});
  units[unit].diagnostics.push_back(std::move(d));
}

void BuilderCore::index_diagnostic(Severity severity, std::string_view code, std::string message) {
  diagnostics.push_back(DiagRec{severity, std::string(code), std::move(message), BitSpan{0, 0}});
}

bool plausible_timing(uint32_t num_units_in_tick, uint32_t time_scale, int64_t ticks_per_frame) noexcept {
  constexpr auto kMax = static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
  if (num_units_in_tick == 0 || time_scale == 0 || num_units_in_tick > kMax || time_scale > kMax ||
      ticks_per_frame <= 0) {
    return false;
  }
  const double fps =
      static_cast<double>(time_scale) / (static_cast<double>(num_units_in_tick) * static_cast<double>(ticks_per_frame));
  return fps >= kMinFrameRate && fps <= kMaxFrameRate;
}

// ---- StreamIndexBuilder --------------------------------------------------------------------------------------

struct StreamIndexBuilder::Impl {
  explicit Impl(const BuilderOptions& o) : options(o), core(index_reserve(o)) {}

  BuilderOptions options;
  BuilderCore core;
  std::unique_ptr<CodecDispatch> dispatch;

  // S9 and S10 over units[0, unit_count) and every finished frame. `extra` diagnostics follow the core's. A
  // `complete` index is the core's own buffer, released as it is (its trees are already there; the core is spent
  // afterwards). A partial index is a separate buffer with copies of the trees, and leaves the core as it is
  // apart from FrameRec.display_index (S9), so more units can follow.
  [[nodiscard]] flatbuffers::DetachedBuffer serialise(std::span<const uint8_t, 32> source_hash, uint32_t unit_count,
                                                      std::vector<DiagRec> extra, bool complete);
  // A size for the buffer of a partial index: the trees so far plus the records, a little over the real size.
  [[nodiscard]] size_t estimate_size(uint32_t unit_count, size_t diagnostics) const noexcept;
  // The index memory reserved up front (§7.4.6): about the recorded bytes of `expected_units` units, between
  // the default and a cap, untouched until written.
  [[nodiscard]] static size_t index_reserve(const BuilderOptions& o) noexcept {
    constexpr size_t kBytesPerUnit = 1024;
    constexpr size_t kCap = size_t{256} << 20U;
    return std::clamp(o.expected_units * kBytesPerUnit, BuilderCore::kDefaultIndexReserve, kCap);
  }
};

StreamIndexBuilder::StreamIndexBuilder(const BuilderOptions& options) : impl_(std::make_unique<Impl>(options)) {
  impl_->core.lazy_after_frames = options.lazy_after_frames;
  impl_->core.record_only_unit = options.record_only_unit;
  impl_->core.lazy_strip_chunk = options.lazy_strip_chunk;
  impl_->core.units.reserve(options.expected_units);
  impl_->core.frames.reserve(options.expected_units);
  switch (options.codec) {
    case fb::Codec::AV1:
      impl_->dispatch = make_av1_dispatch(options.av1_operating_point, options.av1_annexb);
      break;
    case fb::Codec::H264:
      impl_->dispatch = make_h264_dispatch();
      break;
    case fb::Codec::H265:
      impl_->dispatch = make_h265_dispatch();
      break;
    default:
      throw UnsupportedCodec(
          fmt::format("StreamIndexBuilder: no dispatch for codec {}", static_cast<unsigned>(options.codec)));
  }
}

StreamIndexBuilder::~StreamIndexBuilder() = default;

void StreamIndexBuilder::add_unit(const UnitInput& u) {
  BuilderCore& core = impl_->core;
  if (core.units.size() >= std::numeric_limits<uint32_t>::max()) {
    throw std::length_error("StreamIndexBuilder: more than 2^32 - 1 units");  // Unit.index is 32-bit
  }
  const auto index = static_cast<uint32_t>(core.units.size());
  UnitRec rec;
  rec.file_offset = u.file_offset;
  rec.length = u.bytes.size();
  rec.prefix_span = u.prefix_span;
  rec.sample_index = u.sample_index >= 0 && u.sample_index <= std::numeric_limits<int32_t>::max()
                         ? static_cast<int32_t>(u.sample_index)
                         : -1;
  if (u.timing != nullptr) {
    rec.timing = *u.timing;
  }
  rec.temporal_unit_start = u.temporal_unit_start;
  core.units.push_back(std::move(rec));
  impl_->dispatch->on_unit(core, index, u.bytes);
}

void StreamIndexBuilder::add_scan_diagnostic(const syntax::ScanDiagnostic& d) {
  impl_->core.index_diagnostic(scan_severity(d.code), d.code,
                               fmt::format("{} (file offset {})", d.message, d.file_offset));
}

void StreamIndexBuilder::add_source_diagnostic(fb::Severity severity, std::string_view code, std::string message) {
  impl_->core.index_diagnostic(static_cast<Severity>(severity), code, std::move(message));
}

flatbuffers::DetachedBuffer StreamIndexBuilder::finish(std::span<const uint8_t, 32> source_hash) {
  BuilderCore& core = impl_->core;
  impl_->dispatch->end_of_stream(core);  // S8
  core.finish_frame();
  if (core.units.empty()) {
    core.index_diagnostic(Severity::Error, kDiagNoUnits, "no video units found");
  }
  return impl_->serialise(source_hash, static_cast<uint32_t>(core.units.size()), {}, /*complete=*/true);
}

flatbuffers::DetachedBuffer StreamIndexBuilder::finish_partial(std::span<const uint8_t, 32> source_hash) {
  const uint32_t cut = impl_->core.first_open_unit();
  std::vector<DiagRec> extra;
  extra.push_back(DiagRec{Severity::Warning, std::string(kDiagTruncated),
                          fmt::format("index truncated at unit {}", cut), BitSpan{0, 0}});
  return impl_->serialise(source_hash, cut, std::move(extra), /*complete=*/false);
}

uint32_t StreamIndexBuilder::unit_count() const noexcept {
  return static_cast<uint32_t>(impl_->core.units.size());
}

std::vector<uint8_t> StreamIndexBuilder::unit_syntax(uint32_t unit) const {
  return impl_->core.tree_bytes(unit);
}

flatbuffers::DetachedBuffer StreamIndexBuilder::Impl::serialise(std::span<const uint8_t, 32> source_hash,
                                                                uint32_t unit_count, std::vector<DiagRec> extra,
                                                                bool complete) {
  const std::vector<int32_t> display_order = assign_display_order(options.codec, core.frames);  // S9
  bool untimed = false;
  const std::vector<SampleTiming> timing = frame_timing(core, untimed);
  std::vector<DiagRec> diagnostics = core.diagnostics;
  if (untimed && core.timing && core.timing->nominal) {
    diagnostics.push_back(DiagRec{Severity::Info, std::string(kDiagNominalRate),
                                  "VUI timing without fixed_frame_rate_flag; nominal frame rate assumed",
                                  BitSpan{0, 0}});
  }
  if (untimed && !core.timing) {
    diagnostics.push_back(DiagRec{Severity::Info, std::string(model::kFrameCountBaseCode),
                                  std::string(model::kFrameCountBaseMessage), BitSpan{0, 0}});
    if (core.implausible_timing) {
      diagnostics.push_back(
          DiagRec{Severity::Warning, std::string(kDiagImplausibleTiming),
                  fmt::format("implausible stream timing ({}/{}); frame-count time base",
                              core.implausible_timing->num_units_in_tick, core.implausible_timing->time_scale),
                  BitSpan{0, 0}});
    }
  }
  diagnostics.insert(diagnostics.end(), std::make_move_iterator(extra.begin()), std::make_move_iterator(extra.end()));

  // S10. Units are written once; parameter_sets and sei refer to the same tables.
  flatbuffers::FlatBufferBuilder partial(complete ? 64 : estimate_size(unit_count, diagnostics.size()));
  flatbuffers::FlatBufferBuilder& fbb = complete ? core.index() : partial;
  std::vector<flatbuffers::Offset<fb::Unit>> units;
  std::vector<flatbuffers::Offset<fb::Unit>> parameter_sets;
  std::vector<flatbuffers::Offset<fb::Unit>> sei;
  units.reserve(unit_count);
  for (uint32_t i = 0; i < unit_count; ++i) {
    const UnitRec& u = core.units[i];
    const int32_t display_index = u.frame >= 0 ? core.frames[static_cast<size_t>(u.frame)].display_index : -1;
    units.push_back(write_unit(fbb, u, i, display_index, complete ? u.header : core.copy_tree(fbb, i)));
    if (u.parameter_set) {
      parameter_sets.push_back(units.back());
    }
    if (u.sei) {
      sei.push_back(units.back());
    }
  }
  std::vector<flatbuffers::Offset<fb::FrameInfo>> frames;
  frames.reserve(core.frames.size());
  for (size_t i = 0; i < core.frames.size(); ++i) {
    frames.push_back(write_frame(fbb, core.frames[i], core, timing[i], options.codec, core.frames));
  }
  const auto hash_off = fbb.CreateVector(source_hash.data(), source_hash.size());
  const auto units_off = fbb.CreateVector(units);
  const auto frames_off = fbb.CreateVector(frames);
  const auto order_off = fbb.CreateVector(display_order);
  const auto ps_off = fbb.CreateVector(parameter_sets);
  const auto sei_off = fbb.CreateVector(sei);
  const auto diags_off = write_diagnostics(fbb, diagnostics);
  fb::StreamIndexBuilder b(fbb);
  b.add_codec(options.codec);
  b.add_schema_version(1);
  b.add_source_hash(hash_off);
  b.add_units(units_off);
  b.add_frames(frames_off);
  b.add_display_order(order_off);
  b.add_parameter_sets(ps_off);
  b.add_sei(sei_off);
  b.add_diagnostics(diags_off);
  fbb.Finish(b.Finish());
  if (complete) {
    // The core is spent: the records go, and the buffer leaves with its allocator (no copy, §7.4.6).
    std::vector<UnitRec>().swap(core.units);
    std::vector<FrameRec>().swap(core.frames);
  }
  return fbb.Release();
}

// The trees copied so far plus the Unit / FrameInfo tables, their vectors and the diagnostics at a few dozen
// bytes each. An estimate below the real size costs a reallocation, never a wrong index.
size_t StreamIndexBuilder::Impl::estimate_size(uint32_t unit_count, size_t diagnostics) const noexcept {
  constexpr size_t kUnit = 128;
  constexpr size_t kFrame = 144;
  constexpr size_t kDiagnostic = 112;
  size_t epb = 0;
  size_t unit_diags = 0;
  for (uint32_t i = 0; i < unit_count; ++i) {
    epb += core.units[i].epb_positions.size() * sizeof(uint32_t);
    unit_diags += core.units[i].diagnostics.size();
  }
  size_t frame_units = 0;
  for (const FrameRec& f : core.frames) {
    frame_units += f.units.size() * sizeof(uint32_t);
  }
  const size_t records = (size_t{unit_count} * kUnit) + (core.frames.size() * kFrame) + epb + frame_units +
                         ((diagnostics + unit_diags) * kDiagnostic);
  return core.index_bytes() + records + (size_t{64} << 10U);
}

}  // namespace ovt::index
