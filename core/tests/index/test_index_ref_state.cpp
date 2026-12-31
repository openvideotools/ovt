// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2025 Open Video Tools contributors
//
// FrameInfo.ref_state written by the index builder (chapter 7 §7.5 A6, #1599): the first slice's RefPicList0/1 as
// HevcRps (H.265) or AvcRefMarking (H.264), so that the analysis host can resolve a plugin's "L0[i]" / "L1[i]"
// reference slots to frames. The committed container_stream fixtures cover the ordinary P/B cases; the
// conformance-corpus cases (long-term and missing references) live in test_index_h265_rps.cpp and
// test_index_h264_dpb.cpp next to the HM / JM comparisons.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hm_poc_expected.h"
#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/cxx/model/validator.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

namespace fb = ovt::fb;
namespace idx = ovt::index;
using Bytes = std::vector<uint8_t>;

Bytes read_file(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return Bytes(std::istreambuf_iterator<char>(in), {});
}

Bytes fixture(std::string_view name) {
  return read_file(std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/container_stream" / name);
}

Bytes index_annexb(std::span<const uint8_t> stream, fb::Codec codec) {
  idx::StreamIndexBuilder b(idx::BuilderOptions{codec});
  ovt::syntax::scan_annexb(stream, 0, ovt::syntax::kNoContainerSample, [&b](const ovt::syntax::ScannedUnit& u) {
    idx::UnitInput in;
    in.file_offset = u.file_offset;
    in.bytes = u.bytes;
    in.prefix_span = u.prefix_span;
    in.sample_index = u.container_sample_index;
    b.add_unit(in);
  });
  const flatbuffers::DetachedBuffer out = b.finish(std::array<uint8_t, 32>{});
  Bytes index(out.data(), out.data() + out.size());
  for (const auto& v : ovt::model::validate_stream_index(index)) {
    FAIL_CHECK(v.rule << ": " << v.message << " at " << v.path);
  }
  return index;
}

const fb::StreamIndex& root_of(const Bytes& index) {
  return *flatbuffers::GetRoot<fb::StreamIndex>(index.data());
}

std::string type_of(const fb::FrameInfo& f) {
  return f.ref_state_type() == nullptr ? std::string() : f.ref_state_type()->str();
}

// The nested ref_state table of `f`, verified as `Table` (V-022).
template <class Table>
const Table* nested(const fb::FrameInfo& f) {
  REQUIRE(f.ref_state() != nullptr);
  flatbuffers::Verifier v(f.ref_state()->data(), f.ref_state()->size());
  REQUIRE(v.VerifyBuffer<Table>(nullptr));
  return flatbuffers::GetRoot<Table>(f.ref_state()->data());
}

std::set<int32_t> declared_set(const fb::FrameInfo& f) {
  return f.declared_refs() == nullptr ? std::set<int32_t>{}
                                      : std::set<int32_t>(f.declared_refs()->begin(), f.declared_refs()->end());
}

// A list entry's FrameId names an earlier frame of the index, with that frame's display index.
void check_frame_id(const fb::StreamIndex& si, const fb::FrameInfo& f, const fb::FrameId& id) {
  REQUIRE(id.decode_index() >= 0);
  REQUIRE(static_cast<uint32_t>(id.decode_index()) < si.frames()->size());
  CHECK(id.decode_index() != f.id()->decode_index());
  const fb::FrameInfo& ref = *si.frames()->Get(static_cast<uint32_t>(id.decode_index()));
  CHECK(ref.id()->decode_index() == id.decode_index());
  CHECK(ref.id()->display_index() == id.display_index());
}

// WI-4.113: the five RPS subsets of one picture and the counters of HevcRps (chapter 6 §6.3).
void check_rps_subsets(const fb::StreamIndex& si, const fb::FrameInfo& f, const fb::HevcRps& rps) {
  const auto size_of = [](const auto* v) { return v == nullptr ? size_t{0} : static_cast<size_t>(v->size()); };
  CHECK(rps.NumPicTotalCurr() ==
        size_of(rps.RefPicSetStCurrBefore()) + size_of(rps.RefPicSetStCurrAfter()) + size_of(rps.RefPicSetLtCurr()));
  const std::array<std::pair<const flatbuffers::Vector<flatbuffers::Offset<fb::HevcRpsPic>>*, std::pair<bool, bool>>, 5>
      subsets{{{rps.RefPicSetStCurrBefore(), {true, false}},
               {rps.RefPicSetStCurrAfter(), {true, false}},
               {rps.RefPicSetStFoll(), {false, false}},
               {rps.RefPicSetLtCurr(), {true, true}},
               {rps.RefPicSetLtFoll(), {false, true}}}};
  for (const auto& [list, flags] : subsets) {
    if (list == nullptr) {
      continue;
    }
    for (const fb::HevcRpsPic* pic : *list) {
      CHECK(pic->used_by_curr_pic() == flags.first);
      CHECK(pic->is_long_term() == flags.second);
      if (pic->frame()->decode_index() >= 0) {
        check_frame_id(si, f, *pic->frame());
        CHECK(pic->PicOrderCntVal() == si.frames()->Get(static_cast<uint32_t>(pic->frame()->decode_index()))->poc());
      }
    }
  }
  CHECK(rps.dpb_fullness_after() >= 1);  // at least the current picture
  CHECK(rps.dpb_fullness_after() <= rps.sps_max_dec_pic_buffering_minus1() + 1U);
  CHECK(rps.pic_output_flag() == 1);
  if (f.is_rap()) {
    CHECK(rps.NoRaslOutputFlag() <= 1);
  } else {
    CHECK(rps.NoRaslOutputFlag() == 255);
  }
}

// The nodes called `name` below `n`, depth first (the order of the syntax table).
// NOLINTNEXTLINE(misc-no-recursion)
void collect_nodes(const fb::SyntaxNode& n, std::string_view name, std::vector<const fb::SyntaxNode*>& out) {
  if (n.name() != nullptr && n.name()->string_view() == name) {
    out.push_back(&n);
  }
  if (n.children() != nullptr) {
    for (const fb::SyntaxNode* c : *n.children()) {
      collect_nodes(*c, name, out);
    }
  }
}

// The nodes called `name` in the recorded header tree of the first base-layer slice (H.264: NAL 1..5) of `f`.
std::vector<const fb::SyntaxNode*> slice_nodes(const fb::StreamIndex& si, const fb::FrameInfo& f, std::string_view name,
                                               bool h265 = false) {
  std::vector<const fb::SyntaxNode*> out;
  for (const uint32_t u : *f.units()) {
    const fb::Unit& unit = *si.units()->Get(u);
    if (h265 ? unit.type() < 32 : (unit.type() >= 1 && unit.type() <= 5)) {
      REQUIRE(unit.header() != nullptr);
      collect_nodes(*unit.header(), name, out);
      break;
    }
  }
  return out;
}

// WI-4.113 acceptance test 2 without JM: `mmco[]` equals the memory_management_control_operation / operand elements
// that the first slice's recorded syntax tree holds, in order; the marking flags and the list-modification nodes
// follow the same tree.
size_t check_marking_vs_tree(const fb::StreamIndex& si, const fb::FrameInfo& f, const fb::AvcRefMarking& m) {
  CAPTURE(f.id()->decode_index());
  std::vector<uint64_t> ops;
  for (const fb::SyntaxNode* n : slice_nodes(si, f, "memory_management_control_operation")) {
    if (n->uvalue() != 0) {  // 0 ends the list
      ops.push_back(n->uvalue());
    }
  }
  REQUIRE(ops.size() == m.mmco()->size());
  std::vector<const fb::SyntaxNode*> diffs = slice_nodes(si, f, "difference_of_pic_nums_minus1");
  std::vector<const fb::SyntaxNode*> lt_nums = slice_nodes(si, f, "long_term_pic_num");
  std::vector<const fb::SyntaxNode*> lt_idxs = slice_nodes(si, f, "long_term_frame_idx");
  std::vector<const fb::SyntaxNode*> max_idxs = slice_nodes(si, f, "max_long_term_frame_idx_plus1");
  size_t diff_i = 0;
  size_t num_i = 0;
  size_t idx_i = 0;
  size_t max_i = 0;
  for (size_t i = 0; i < ops.size(); ++i) {
    const fb::AvcMmco& op = *m.mmco()->Get(static_cast<uint32_t>(i));
    CHECK(op.memory_management_control_operation() == ops[i]);
    if (ops[i] == 1 || ops[i] == 3) {
      REQUIRE(diff_i < diffs.size());
      CHECK(op.difference_of_pic_nums_minus1() == static_cast<int32_t>(diffs[diff_i++]->uvalue()));
    } else {
      CHECK(op.difference_of_pic_nums_minus1() == -1);
    }
    if (ops[i] == 2) {
      REQUIRE(num_i < lt_nums.size());
      CHECK(op.long_term_pic_num() == static_cast<int32_t>(lt_nums[num_i++]->uvalue()));
    }
    if (ops[i] == 3 || ops[i] == 6) {
      REQUIRE(idx_i < lt_idxs.size());
      CHECK(op.long_term_frame_idx() == static_cast<int32_t>(lt_idxs[idx_i++]->uvalue()));
    }
    if (ops[i] == 4) {
      REQUIRE(max_i < max_idxs.size());
      CHECK(op.max_long_term_frame_idx_plus1() == static_cast<int32_t>(max_idxs[max_i++]->uvalue()));
    }
  }
  // The list-modification nodes: present exactly for the lists whose flag the slice set.
  for (const auto& [flag_name, node] :
       {std::pair{"ref_pic_list_modification_flag_l0", m.ref_pic_list_modification_l0()},
        std::pair{"ref_pic_list_modification_flag_l1", m.ref_pic_list_modification_l1()}}) {
    const auto flags = slice_nodes(si, f, flag_name);
    const bool set = !flags.empty() && flags.front()->bvalue();
    CHECK((node != nullptr) == !flags.empty());
    if (node != nullptr) {
      std::vector<const fb::SyntaxNode*> idcs;
      collect_nodes(*node, "modification_of_pic_nums_idc", idcs);
      CHECK(idcs.empty() == !set);
    }
  }
  return ops.size();
}

// WI-4.113 acceptance test 1 without HM: the pictures that stay in the DPB after the marking of a picture are exactly
// the ones the five RPS subsets name (§8.3.2: everything else becomes "unused for reference").
void check_rps_vs_dpb(const fb::StreamIndex& si) {
  for (const fb::FrameInfo* f : *si.frames()) {
    if (type_of(*f) != "HevcRps") {
      continue;
    }
    CAPTURE(f->id()->decode_index());
    const fb::HevcRps& rps = *nested<fb::HevcRps>(*f);
    std::set<int32_t> named;
    for (const auto* list : {rps.RefPicSetStCurrBefore(), rps.RefPicSetStCurrAfter(), rps.RefPicSetStFoll(),
                             rps.RefPicSetLtCurr(), rps.RefPicSetLtFoll()}) {
      for (const fb::HevcRpsPic* pic : *list) {
        if (pic->frame()->decode_index() >= 0) {
          named.insert(pic->frame()->decode_index());
        }
      }
    }
    std::set<int32_t> kept(f->dpb_after()->begin(), f->dpb_after()->end());
    kept.erase(f->id()->decode_index());
    CHECK(named == kept);
  }
}

// WI-4.113: the marking syntax and the frame stores of one H.264 picture (frame decoding, x264 fixture).
void check_marking_stores(const fb::StreamIndex& si, const fb::FrameInfo& f, const fb::AvcRefMarking& m) {
  REQUIRE(m.dpb_after() != nullptr);
  // dpb_after starts with the frame stores of FrameInfo.dpb_after (is_reference), in order.
  REQUIRE(f.dpb_after() != nullptr);
  REQUIRE(m.dpb_after()->size() >= f.dpb_after()->size());
  for (uint32_t i = 0; i < m.dpb_after()->size(); ++i) {
    const fb::AvcRefPic& pic = *m.dpb_after()->Get(i);
    REQUIRE(pic.frame() != nullptr);
    CHECK(pic.is_reference() == (i < f.dpb_after()->size()));
    if (i < f.dpb_after()->size()) {
      CHECK(pic.frame()->decode_index() == f.dpb_after()->Get(i));
    }
    CHECK_FALSE(pic.is_long_term());
    if (pic.frame()->decode_index() != f.id()->decode_index()) {
      check_frame_id(si, f, *pic.frame());
    }
    const fb::FrameInfo& store = *si.frames()->Get(static_cast<uint32_t>(pic.frame()->decode_index()));
    // Both order counts of a frame store are its own; the frame's POC is the smaller one (§8.2.1).
    CHECK(std::min(pic.TopFieldOrderCnt(), pic.BottomFieldOrderCnt()) == store.poc());
    CHECK(pic.structure() == fb::PictureStructure::Frame);
    if (pic.is_reference()) {  // a store that survived the marking: frame decoding, short-term
      CHECK(pic.PicNum() == pic.FrameNumWrap());
      CHECK(pic.PicNum() <= f.frame_num());
      CHECK(pic.LongTermPicNum() == -1);
      CHECK(pic.FrameNum() == store.frame_num());
      CHECK_FALSE(pic.is_output_needed());  // H.264: not computed (always false), no C.4 output model (#2036 point 2)
    }
  }
}

void check_marking_basics(const fb::StreamIndex& si, const fb::FrameInfo& f, const fb::AvcRefMarking& m) {
  CHECK(m.frame_num() == static_cast<uint32_t>(f.frame_num()));
  CHECK(m.max_num_ref_frames() >= 1);
  CHECK_FALSE(m.gaps_in_frame_num_detected());
  // dec_ref_pic_marking(): operations only with adaptive_ref_pic_marking_mode_flag; a non-reference picture has none.
  CHECK(m.mmco()->empty() == (m.adaptive_ref_pic_marking_mode_flag() != 1));
  for (const fb::AvcMmco* op : *m.mmco()) {
    CHECK(op->memory_management_control_operation() >= 1);
    CHECK(op->memory_management_control_operation() <= 6);
  }
  if (f.is_rap()) {
    CHECK(m.idr_pic_id() >= 0);
    CHECK(m.long_term_reference_flag() == 0);
  } else {
    CHECK(m.idr_pic_id() == -1);
  }
  if (f.type() == fb::FrameType::I) {
    CHECK(m.RefPicList0()->empty());
    CHECK(m.RefPicList1()->empty());
  }
  check_marking_stores(si, f, m);
}

}  // namespace

TEST_CASE("ref_state: H.265 P/B pictures carry HevcRps RefPicList0/1 that name the index's frames",
          "[index][h265][ref_state][fast]") {
  const Bytes stream = fixture("hevc.265");
  const Bytes index = index_annexb(stream, fb::Codec::H265);
  CHECK(index == index_annexb(stream, fb::Codec::H265));  // §0.7.5 determinism
  const fb::StreamIndex& si = root_of(index);
  REQUIRE(si.frames()->size() == 12);
  size_t with_lists = 0;
  size_t entries = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    CAPTURE(f->id()->decode_index());
    REQUIRE(type_of(*f) == "HevcRps");  // every picture with a parsed first slice (WI-4.113)
    const fb::HevcRps& rps = *nested<fb::HevcRps>(*f);
    CHECK(rps.PicOrderCntVal() == f->poc());
    check_rps_subsets(si, *f, rps);
    if (f->type() == fb::FrameType::I) {
      CHECK(rps.RefPicList0()->empty());  // an I picture has no list
      CHECK(rps.RefPicList1()->empty());
      continue;
    }
    CHECK(rps.NumPicTotalCurr() >= declared_set(*f).size());  // the lists may use fewer pictures than the RPS holds
    std::set<int32_t> named;
    for (const auto* list : {rps.RefPicList0(), rps.RefPicList1()}) {
      REQUIRE(list != nullptr);
      for (const fb::HevcRpsPic* pic : *list) {
        REQUIRE(pic->frame() != nullptr);
        check_frame_id(si, *f, *pic->frame());
        CHECK(pic->PicOrderCntVal() == si.frames()->Get(static_cast<uint32_t>(pic->frame()->decode_index()))->poc());
        CHECK(pic->used_by_curr_pic());
        CHECK_FALSE(pic->is_long_term());
        named.insert(pic->frame()->decode_index());
        ++entries;
      }
    }
    CHECK_FALSE(rps.RefPicList0()->empty());
    CHECK((f->type() != fb::FrameType::B || !rps.RefPicList1()->empty()));
    CHECK(named == declared_set(*f));  // the lists name exactly the §7.4.4 declared references
    ++with_lists;
  }
  CHECK(with_lists == 11);
  CHECK(entries == 35);
}

TEST_CASE("ref_state: H.264 P/B pictures carry AvcRefMarking lists that index dpb_after",
          "[index][h264][ref_state][fast]") {
  const Bytes stream = fixture("h264_4gop.264");
  const Bytes index = index_annexb(stream, fb::Codec::H264);
  CHECK(index == index_annexb(stream, fb::Codec::H264));  // §0.7.5 determinism
  const fb::StreamIndex& si = root_of(index);
  REQUIRE(si.frames()->size() == 48);
  size_t with_lists = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    CAPTURE(f->id()->decode_index());
    REQUIRE(type_of(*f) == "AvcRefMarking");  // every picture with a parsed first slice (WI-4.113)
    const fb::AvcRefMarking& m = *nested<fb::AvcRefMarking>(*f);
    check_marking_basics(si, *f, m);
    std::set<int32_t> named;
    for (const auto* list : {m.RefPicList0(), m.RefPicList1()}) {
      REQUIRE(list != nullptr);
      for (const int8_t e : *list) {
        REQUIRE(e >= 0);  // no non-existing frame in this stream
        REQUIRE(static_cast<uint32_t>(e) < m.dpb_after()->size());
        named.insert(m.dpb_after()->Get(static_cast<uint32_t>(e))->frame()->decode_index());
      }
    }
    if (f->type() == fb::FrameType::I) {
      continue;
    }
    CHECK_FALSE(m.RefPicList0()->empty());
    CHECK(named == declared_set(*f));
    ++with_lists;
  }
  CHECK(with_lists == 44);
}

TEST_CASE("ref_state: reordered H.264 lists carry the display index of the referenced frame",
          "[index][h264][ref_state][fast]") {
  // h264_reorder2_novui.264 has B pictures whose references were decoded later than shown (#1599: a plugin that
  // gives the decode index only gets the display index from here).
  const Bytes index = index_annexb(fixture("h264_reorder2_novui.264"), fb::Codec::H264);
  const fb::StreamIndex& si = root_of(index);
  size_t reordered = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    if (type_of(*f) != "AvcRefMarking") {
      continue;
    }
    for (const fb::AvcRefPic* pic : *nested<fb::AvcRefMarking>(*f)->dpb_after()) {
      const fb::FrameInfo& ref = *si.frames()->Get(static_cast<uint32_t>(pic->frame()->decode_index()));
      CHECK(pic->frame()->display_index() == ref.id()->display_index());
      reordered += pic->frame()->display_index() != pic->frame()->decode_index() ? 1U : 0U;
    }
  }
  CHECK(reordered > 0);
}

TEST_CASE("ref_state: the HEVC RPS subsets name the pictures the DPB keeps (WI-4.113 AT1)",
          "[index][h265][ref_state][fast]") {
  const Bytes index = index_annexb(fixture("hevc.265"), fb::Codec::H265);
  const fb::StreamIndex& si = root_of(index);
  check_rps_vs_dpb(si);
  // The IDR picture has no RPS syntax and starts a coded video sequence; the ones after it select an RPS.
  const fb::HevcRps& idr = *nested<fb::HevcRps>(*si.frames()->Get(0));
  CHECK(idr.NoRaslOutputFlag() == 1);
  CHECK(idr.short_term_ref_pic_set_sps_flag() == 255);
  CHECK(idr.dpb_fullness_after() == 1);
  size_t sps_sets = 0;
  size_t own_sets = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    const fb::HevcRps& rps = *nested<fb::HevcRps>(*f);
    if (rps.short_term_ref_pic_set_sps_flag() == 1) {
      ++sps_sets;
      CHECK(rps.st_ref_pic_set() == nullptr);
    } else if (rps.short_term_ref_pic_set_sps_flag() == 0) {
      ++own_sets;
      REQUIRE(rps.st_ref_pic_set() != nullptr);  // the slice's own st_ref_pic_set(), copied from its recorded tree
      CHECK(std::string_view(rps.st_ref_pic_set()->name()->c_str()) == "st_ref_pic_set");
    }
  }
  CHECK(sps_sets + own_sets == si.frames()->size() - 1);
}

TEST_CASE("ref_state: AvcRefMarking carries the MMCO operations, flags and stores of the first slice (WI-4.113 AT2)",
          "[index][h264][ref_state][fast]") {
  // x264 B-pyramid: the reference B pictures use adaptive marking (MMCO 1).
  const Bytes index = index_annexb(fixture("h264_4gop.264"), fb::Codec::H264);
  const fb::StreamIndex& si = root_of(index);
  size_t operations = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    const fb::AvcRefMarking& m = *nested<fb::AvcRefMarking>(*f);
    operations += check_marking_vs_tree(si, *f, m);
  }
  CHECK(operations > 0);
}

TEST_CASE("ref_state: RPS_A_docomo_5 subsets equal the DPB the marking keeps",
          "[index][h265][ref_state][fast][needs-corpus]") {
  const Bytes index = index_annexb(read_file(ovt::test::corpus_or_skip("jctvc_RPS_A_docomo_5")), fb::Codec::H265);
  check_rps_vs_dpb(root_of(index));
}

TEST_CASE("ref_state: MR9_BT_B mmco[] equals the parsed dec_ref_pic_marking() operations",
          "[index][h264][ref_state][fast][needs-corpus]") {
  const Bytes index = index_annexb(read_file(ovt::test::corpus_or_skip("jvt_MR9_BT_B")), fb::Codec::H264);
  const fb::StreamIndex& si = root_of(index);
  size_t operations = 0;
  for (const fb::FrameInfo* f : *si.frames()) {
    if (type_of(*f) == "AvcRefMarking") {
      operations += check_marking_vs_tree(si, *f, *nested<fb::AvcRefMarking>(*f));
    }
  }
  CHECK(operations > 0);
}

namespace {

// Records of hm_poc_expected.h: "poc nut tid slice_type | l0 | l1;" as {l0, l1} POC lists.
std::vector<std::array<std::vector<int>, 2>> hm_lists(std::string_view text) {
  const auto ints = [](std::string_view v) {
    std::vector<int> out;
    size_t i = 0;
    while (i < v.size()) {
      while (i < v.size() && v[i] == ' ') {
        ++i;
      }
      size_t j = i;
      while (j < v.size() && v[j] != ' ') {
        ++j;
      }
      if (j > i) {
        out.push_back(std::stoi(std::string(v.substr(i, j - i))));
      }
      i = j;
    }
    return out;
  };
  std::vector<std::array<std::vector<int>, 2>> out;
  size_t pos = 0;
  while (pos < text.size()) {
    const size_t end = text.find(';', pos);
    if (end == std::string_view::npos) {
      break;
    }
    const std::string_view rec = text.substr(pos, end - pos);
    pos = end + 1;
    const size_t bar1 = rec.find('|');
    const size_t bar2 = rec.find('|', bar1 + 1);
    out.push_back({ints(rec.substr(bar1 + 1, bar2 - bar1 - 1)), ints(rec.substr(bar2 + 1))});
  }
  return out;
}

std::vector<int> subset_pocs(const flatbuffers::Vector<flatbuffers::Offset<fb::HevcRpsPic>>* v) {
  std::vector<int> out;
  for (const fb::HevcRpsPic* p : *v) {
    out.push_back(p->PicOrderCntVal());
  }
  return out;
}

// WI-4.113 AT1, interim oracle (#2036 point 6): HM's own RefPicList0/1 POCs (recorded in hm_poc_expected.h) follow
// from the serialised Curr subsets by 8.3.4 (eqs. 8-8 to 8-10): RefPicList0 is StCurrBefore, StCurrAfter, LtCurr
// repeated up to the list size, RefPicList1 StCurrAfter, StCurrBefore, LtCurr. A slice with a list modification is
// left out. Returns the number of pictures compared.
size_t check_subsets_vs_lists(const fb::StreamIndex& si, const std::vector<std::array<std::vector<int>, 2>>& hm) {
  REQUIRE(si.frames()->size() == hm.size());
  size_t compared = 0;
  for (uint32_t i = 0; i < si.frames()->size(); ++i) {
    const fb::FrameInfo& f = *si.frames()->Get(i);
    CAPTURE(i);
    const fb::HevcRps& rps = *nested<fb::HevcRps>(f);
    const auto mod = slice_nodes(si, f, "ref_pic_list_modification_flag_l0", true);
    const auto mod1 = slice_nodes(si, f, "ref_pic_list_modification_flag_l1", true);
    if ((!mod.empty() && mod.front()->bvalue()) || (!mod1.empty() && mod1.front()->bvalue())) {
      continue;
    }
    const std::vector<int> before = subset_pocs(rps.RefPicSetStCurrBefore());
    const std::vector<int> after = subset_pocs(rps.RefPicSetStCurrAfter());
    const std::vector<int> lt = subset_pocs(rps.RefPicSetLtCurr());
    for (size_t x = 0; x < 2; ++x) {
      std::vector<int> base = x == 0 ? before : after;
      base.insert(base.end(), (x == 0 ? after : before).begin(), (x == 0 ? after : before).end());
      base.insert(base.end(), lt.begin(), lt.end());
      std::vector<int> expected;
      for (size_t r = 0; r < hm[i][x].size() && !base.empty(); ++r) {
        expected.push_back(base[r % base.size()]);
      }
      CHECK(expected == hm[i][x]);
    }
    ++compared;
  }
  return compared;
}

size_t check_subsets_vs_hm(const Bytes& stream, std::string_view hm_text) {
  const Bytes index = index_annexb(stream, fb::Codec::H265);
  return check_subsets_vs_lists(root_of(index), hm_lists(hm_text));
}

}  // namespace

TEST_CASE("ref_state: the list derivation of the HM cross-check holds on the hevc.265 fixture",
          "[index][h265][ref_state][fast]") {
  // The cross-check helper against the builder's own lists (the fixture has no HM trace), to keep it honest.
  const Bytes index = index_annexb(fixture("hevc.265"), fb::Codec::H265);
  const fb::StreamIndex& si = root_of(index);
  std::vector<std::array<std::vector<int>, 2>> own;
  for (const fb::FrameInfo* f : *si.frames()) {
    const fb::HevcRps& rps = *nested<fb::HevcRps>(*f);
    own.push_back({subset_pocs(rps.RefPicList0()), subset_pocs(rps.RefPicList1())});
  }
  CHECK(check_subsets_vs_lists(si, own) == si.frames()->size());
}

TEST_CASE("ref_state: HevcRps Curr subsets give HM's RefPicList0/1 (WI-4.113 AT1, interim oracle)",
          "[index][h265][ref_state][fast][needs-corpus]") {
  namespace e = ovt::test::h265;
  SECTION("RPS_A_docomo_5") {
    const Bytes stream = read_file(ovt::test::corpus_or_skip("jctvc_RPS_A_docomo_5"));
    CHECK(check_subsets_vs_hm(stream, e::kHm_RPS_A_docomo_5) > 0);
  }
  SECTION("RPS_B_qualcomm_5") {
    const Bytes stream = read_file(ovt::test::corpus_or_skip("jctvc_RPS_B_qualcomm_5"));
    CHECK(check_subsets_vs_hm(stream, e::kHm_RPS_B_qualcomm_5) > 0);
  }
}
