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
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "hm_poc_expected.h"
#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/cxx/model/validator.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"
#include "test_support/golden_compare.h"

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

namespace {

// WI-4.113 AT1 against HM itself (follow-up #2042): tests/golden/h265/<id>.hm-rps.json.gz is the output of
// tests/oracles/hm_rps_dump.cpp (HM-18.0, no source patch): per picture in decode order the RPS as HM parsed it, its
// RefPicList POCs, the collocated fields, pic_output_flag and the sps_max_* values. The subsets are derived from HM's
// entries (8.3.2): a used short-term entry before the picture in POC order is StCurrBefore, after it StCurrAfter, an
// unused one StFoll; a long-term entry is LtCurr or LtFoll. A long-term entry is compared by its full POC and its
// delta_poc_msb_present_flag (HM's getCheckLTMSBPresent): the full POC when the flag is set, the LSB otherwise. HM does
// not decode RASL pictures associated with a BLA picture (in NUT_A_ericsson_5: the two after the BLA_W_LP at POC 54);
// the index keeps those frames (pic_output_flag 0) and the comparison skips them. dpb_fullness_after is compared with
// the golden's dpb_fullness, which hm_rps_dump takes after emulating TAppDecTop's output process (bumping by
// sps_max_num_reorder_pics and sps_max_dec_pic_buffering, flush at an IDR or BLA picture); see
// docs/acceptance/wi/WI-4.113.md.
using PocSet = std::vector<int>;

PocSet sorted(PocSet v) {
  std::ranges::sort(v);
  return v;
}

// Returns the number of pictures compared.
size_t check_rps_vs_hm_json(const fb::StreamIndex& si, const nlohmann::json& doc, size_t expected_skipped);

size_t check_rps_vs_hm_golden(const fb::StreamIndex& si, std::string_view id, size_t expected_skipped) {
  const std::filesystem::path path =
      std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests" / "golden" / "h265" / (std::string(id) + ".hm-rps.json.gz");
  std::string text;
  if (!ovt::test::read_golden_text(path, text)) {
    SKIP("no HM RPS golden yet: " << path.string());
  }
  return check_rps_vs_hm_json(si, nlohmann::json::parse(text), expected_skipped);
}

// HM clears the RPS of a BLA picture (nal_unit_type 16 to 18) in its dump (docs/spec CHANGELOG 1.0.0-rc34, #553: "HM
// resets the slice-header RPS and no HM patch is allowed"; chapter 7 §7.6.4 and the WI-4.106 notes exclude the Foll
// lists of BLA pictures from verify comparisons for the same reason). The index follows §7.4.4: an IRAP with
// NoRaslOutputFlag first marks every picture in the DPB unused, then the five lists are derived from the signalled RPS,
// so the entries are "no reference picture" (decode_index -1). Only the Curr subsets are compared at a BLA picture, and
// HM's Foll subsets must be empty there. (The ITU text of 8.3.2 itself was not checked; the project spec was.)
bool is_bla(const nlohmann::json& hm) {
  const int nut = hm.at("nal_unit_type").get<int>();
  return nut >= 16 && nut <= 18;
}

void check_st_subsets(const fb::HevcRps& rps, const nlohmann::json& hm) {
  const int poc = hm.at("poc").get<int>();
  const nlohmann::json& r = hm.at("rps");
  PocSet before;
  PocSet after;
  PocSet foll;
  for (const auto& e : r.at("negative")) {
    (e.at("used").get<int>() != 0 ? before : foll).push_back(poc + e.at("delta_poc").get<int>());
  }
  for (const auto& e : r.at("positive")) {
    (e.at("used").get<int>() != 0 ? after : foll).push_back(poc + e.at("delta_poc").get<int>());
  }
  CHECK(sorted(subset_pocs(rps.RefPicSetStCurrBefore())) == sorted(before));
  CHECK(sorted(subset_pocs(rps.RefPicSetStCurrAfter())) == sorted(after));
  if (is_bla(hm)) {
    CHECK(foll.empty());
  } else {
    CHECK(sorted(subset_pocs(rps.RefPicSetStFoll())) == sorted(foll));
  }
}

// Long-term entries. When delta_poc_msb_present_flag is 1, HM's "poc" is the full POC and must equal the index's
// PicOrderCntVal; when it is 0, HM's "poc" is the signalled LSB and the index's entry is the full POC of the picture it
// resolved to from the DPB (8.3.2), so it must have that LSB. The number of entries with the flag set must agree.
void check_lt_group(const fb::HevcRps& rps, const nlohmann::json& hm, bool curr) {
  const int mask = (1 << hm.at("log2_max_poc_lsb").get<int>()) - 1;
  PocSet want_lsb;
  PocSet got_lsb;
  PocSet want_full;
  PocSet got_full;
  for (const auto& e : hm.at("rps").at("long_term")) {
    if ((e.at("used").get<int>() != 0) != curr) {
      continue;
    }
    const int p = e.at("poc").get<int>();
    want_lsb.push_back(p & mask);
    if (e.at("msb_present").get<int>() != 0) {
      want_full.push_back(p);
    }
  }
  for (const fb::HevcRpsPic* pic : *(curr ? rps.RefPicSetLtCurr() : rps.RefPicSetLtFoll())) {
    got_lsb.push_back(pic->PicOrderCntVal() & mask);
    if (pic->delta_poc_msb_present_flag() == 1) {
      got_full.push_back(pic->PicOrderCntVal());
    }
  }
  CHECK(sorted(got_lsb) == sorted(want_lsb));
  CHECK(sorted(got_full) == sorted(want_full));
}

void check_hm_picture(const fb::HevcRps& rps, const nlohmann::json& hm) {
  check_st_subsets(rps, hm);
  check_lt_group(rps, hm, true);
  if (!is_bla(hm)) {
    check_lt_group(rps, hm, false);
  }
  CHECK(subset_pocs(rps.RefPicList0()) == hm.at("ref_pic_list0_poc").get<PocSet>());
  CHECK(subset_pocs(rps.RefPicList1()) == hm.at("ref_pic_list1_poc").get<PocSet>());
  const int col_l0 = hm.at("collocated_from_l0").get<int>();
  const int col_idx = hm.at("collocated_ref_idx").get<int>();
  CHECK(rps.collocated_from_l0_flag() == (col_l0 < 0 ? 255 : col_l0));
  CHECK(rps.collocated_ref_idx() == (col_idx < 0 ? 255 : col_idx));
  CHECK(rps.pic_output_flag() == hm.at("pic_output_flag").get<int>());
  // HM's DPB fullness after this picture's bumping (hm_rps_dump emulates TAppDecTop's output process): the pictures
  // waiting for output or still referenced, the current one included. Compared on every picture (AT1).
  CHECK(static_cast<int>(rps.dpb_fullness_after()) == hm.at("dpb_fullness").get<int>());
  CHECK(rps.sps_max_dec_pic_buffering_minus1() + 1 == hm.at("sps_max_dec_pic_buffering").get<int>());
  CHECK(rps.sps_max_num_reorder_pics() == hm.at("sps_max_num_reorder_pics").get<int>());
  CHECK(rps.sps_max_latency_increase_plus1() ==
        static_cast<uint32_t>(hm.at("sps_max_latency_increase_plus1").get<int>()));
}

size_t check_rps_vs_hm_json(const fb::StreamIndex& si, const nlohmann::json& doc, size_t expected_skipped) {
  const auto& pics = doc.at("pictures");
  // HM does not decode a RASL picture associated with a BLA picture or with a CRA that starts the stream or follows an
  // end of sequence (NoRaslOutputFlag = 1, 8.1.3); in the one stream here that has any (NUT_A) they follow a BLA_W_LP;
  // the index has a frame for it with pic_output_flag 0 (NoRaslOutputFlag, 8.1.3). Align by decode order and POC:
  // such a frame may be skipped, any other frame must be the next HM picture.
  size_t compared = 0;
  size_t next_hm = 0;
  size_t rasl_skipped = 0;
  for (uint32_t i = 0; i < si.frames()->size(); ++i) {
    const fb::FrameInfo& f = *si.frames()->Get(i);
    CAPTURE(i);
    if (next_hm >= pics.size() || pics[next_hm].at("poc").get<int>() != f.poc()) {
      REQUIRE(!f.shown());  // only a frame that is not output may be missing from HM's pictures
      REQUIRE(nested<fb::HevcRps>(f)->pic_output_flag() == 0);
      ++rasl_skipped;
      continue;
    }
    const nlohmann::json& hm = pics[next_hm++];
    CAPTURE(hm.at("poc").get<int>());
    check_hm_picture(*nested<fb::HevcRps>(f), hm);
    ++compared;
  }
  CHECK(next_hm == pics.size());  // every HM picture was matched to a frame
  // The frames HM did not decode are pinned per stream, so that a new gap cannot pass unnoticed.
  CHECK(rasl_skipped == expected_skipped);
  return compared;
}

}  // namespace

TEST_CASE("ref_state: RPS subsets, lists and sps_max_* equal HM's (WI-4.113 AT1, HM goldens)",
          "[index][h265][ref_state][fast][needs-corpus]") {
  // {stream, frames the index has that HM does not decode (RASL pictures of the BLA_W_LP in NUT_A)}
  const std::array<std::pair<const char*, size_t>, 9> streams{{{"jctvc_RPS_A_docomo_5", 0},
                                                               {"jctvc_RPS_B_qualcomm_5", 0},
                                                               {"jctvc_RPS_C_ericsson_5", 0},
                                                               {"jctvc_RPS_D_ericsson_6", 0},
                                                               {"jctvc_RPS_E_qualcomm_5", 0},
                                                               {"jctvc_RPS_F_docomo_2", 0},
                                                               {"jctvc_NUT_A_ericsson_5", 2},
                                                               {"jctvc_LTRPSPS_A_Qualcomm_1", 0},
                                                               {"jctvc_POC_A_Bossen_3", 0}}};
  for (const auto& [id, skipped] : streams) {
    DYNAMIC_SECTION(id) {
      const Bytes index = index_annexb(read_file(ovt::test::corpus_or_skip(id)), fb::Codec::H265);
      CHECK(check_rps_vs_hm_golden(root_of(index), id, skipped) > 0);
    }
  }
}

// The comparison itself against a document in hm_rps_dump's format that is written from the builder's own subsets
// (the fixture has no HM golden): keeps the derivation (before / after / foll by sign and used flag, long-term by
// MaxPicOrderCntLsb) honest without the corpus.
TEST_CASE("ref_state: the HM RPS comparison accepts a document written from the builder's own subsets",
          "[index][h265][ref_state][fast]") {
  const Bytes index = index_annexb(fixture("hevc.265"), fb::Codec::H265);
  const fb::StreamIndex& si = root_of(index);
  nlohmann::json pics = nlohmann::json::array();
  for (const fb::FrameInfo* f : *si.frames()) {
    const fb::HevcRps& rps = *nested<fb::HevcRps>(*f);
    nlohmann::json neg = nlohmann::json::array();
    nlohmann::json pos = nlohmann::json::array();
    nlohmann::json lt = nlohmann::json::array();
    const auto add_st = [&](const auto* list, bool used) {
      for (const fb::HevcRpsPic* p : *list) {
        const int delta = p->PicOrderCntVal() - static_cast<int>(f->poc());
        (delta < 0 ? neg : pos).push_back({{"delta_poc", delta}, {"used", used ? 1 : 0}});
      }
    };
    add_st(rps.RefPicSetStCurrBefore(), true);
    add_st(rps.RefPicSetStCurrAfter(), true);
    add_st(rps.RefPicSetStFoll(), false);
    for (const auto* list : {rps.RefPicSetLtCurr(), rps.RefPicSetLtFoll()}) {
      for (const fb::HevcRpsPic* p : *list) {
        lt.push_back(
            {{"poc", p->PicOrderCntVal()}, {"used", list == rps.RefPicSetLtCurr() ? 1 : 0}, {"msb_present", 1}});
      }
    }
    pics.push_back({{"decode_index", f->id()->decode_index()},
                    {"poc", static_cast<int>(f->poc())},
                    {"nal_unit_type", 1},
                    {"rps", {{"negative", neg}, {"positive", pos}, {"long_term", lt}}},
                    {"ref_pic_list0_poc", subset_pocs(rps.RefPicList0())},
                    {"ref_pic_list1_poc", subset_pocs(rps.RefPicList1())},
                    {"collocated_from_l0", rps.collocated_from_l0_flag() == 255 ? -1 : rps.collocated_from_l0_flag()},
                    {"collocated_ref_idx", rps.collocated_ref_idx() == 255 ? -1 : rps.collocated_ref_idx()},
                    {"pic_output_flag", rps.pic_output_flag()},
                    {"dpb_fullness", rps.dpb_fullness_after()},
                    {"sps_max_dec_pic_buffering", rps.sps_max_dec_pic_buffering_minus1() + 1},
                    {"sps_max_num_reorder_pics", rps.sps_max_num_reorder_pics()},
                    {"sps_max_latency_increase_plus1", rps.sps_max_latency_increase_plus1()},
                    {"log2_max_poc_lsb", 16}});
  }
  CHECK(check_rps_vs_hm_json(si, nlohmann::json{{"pictures", pics}}, 0) == si.frames()->size());
}

namespace {

// WI-4.113 AT2 against JM (follow-up #2042): tests/golden/h264/jvt_MR9_BT_B.jm-marking.txt.gz is the output of JM 19.0
// (ef2362d) ldecod with tests/oracles/patches/jm-reflist-print.patch and jm-marking-print (OVT_MARKING_OUT): per
// base-view picture in decoding order the MMCO operations JM parsed ("MMCO <pic> op= diff= ltpn= ltidx= maxidx1="),
// then "PIC <pic> <F|T|B> poc= frame_num= ... upd=" and one "S" line per frame store after marking.
// JM's per-field numbers of a store (its top_field / bottom_field StorablePicture): pic_num, long_term_pic_num and the
// field's own reference and long-term flags.
struct JmField {
  int pic_num = 0;
  int ltpn = 0;
  int lt = 0;
  int ref = 0;
};

struct JmStore {
  unsigned frame_num = 0;
  int frame_num_wrap = 0;
  int ref = 0;
  int lt = 0;
  int poc = 0;
  int frame_pic_num = 0;
  int frame_ltpn = 0;
  JmField top;
  JmField bottom;
};
struct JmMmco {
  int op = 0;
  int diff = 0;
  int ltpn = 0;
  int ltidx = 0;
  int maxidx1 = 0;
};
struct JmPic {
  char structure = 'F';
  int poc = 0;
  unsigned frame_num = 0;
  bool upd = false;
  std::vector<JmMmco> mmco;
  std::vector<JmStore> stores;
};

// The value of "key=" in a line, 0 when absent; `from` limits the search (to read the F[...] group of an S line).
int field_of(const std::string& line, const std::string& key, size_t from = 0) {
  const size_t at = line.find(" " + key + "=", from);
  if (at == std::string::npos) {
    return 0;
  }
  return static_cast<int>(std::strtol(line.c_str() + at + key.size() + 2, nullptr, 10));
}

int leading_int(const std::string& line, size_t from) {
  return static_cast<int>(std::strtol(line.c_str() + from, nullptr, 10));
}

std::vector<JmPic> parse_jm_marking(const std::string& text) {
  std::vector<JmPic> pics;
  std::map<int, std::vector<JmMmco>> mmco_of;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("MMCO ", 0) == 0) {
      const int pic = leading_int(line, 5);
      mmco_of[pic].push_back({field_of(line, "op"), field_of(line, "diff"), field_of(line, "ltpn"),
                              field_of(line, "ltidx"), field_of(line, "maxidx1")});
    } else if (line.rfind("PIC ", 0) == 0) {
      JmPic p;
      const int index = leading_int(line, 4);
      REQUIRE(index == static_cast<int>(pics.size()));
      p.structure = line.at(line.find(' ', 4) + 1);
      p.poc = field_of(line, "poc");
      p.frame_num = static_cast<unsigned>(field_of(line, "frame_num"));
      p.upd = field_of(line, "upd") != 0;
      p.mmco = mmco_of[index];
      pics.push_back(p);
    } else if (line.rfind(" S ", 0) == 0) {
      REQUIRE_FALSE(pics.empty());
      const size_t f = line.find(" F[");
      JmStore st;
      st.frame_num = static_cast<unsigned>(field_of(line, "fn"));
      st.frame_num_wrap = field_of(line, "fnw");
      st.ref = field_of(line, "ref");
      st.lt = field_of(line, "lt");
      st.poc = field_of(line, "poc");
      if (f != std::string::npos) {
        st.frame_pic_num = field_of(line, "pn", f);
        st.frame_ltpn = field_of(line, "ltpn", f);
      }
      for (const auto& [tag, field] : {std::pair{" T[", &st.top}, std::pair{" B[", &st.bottom}}) {
        const size_t g = line.find(tag);
        if (g != std::string::npos) {
          *field = {field_of(line, "pn", g), field_of(line, "ltpn", g), field_of(line, "lt", g),
                    field_of(line, "ref", g)};
        }
      }
      pics.back().stores.push_back(st);
    }
  }
  return pics;
}

// The store's POC as JM's FrameStore::poc: the frame's POC (the smaller order count) of a frame, the field's of a lone
// field.
int store_poc(const fb::AvcRefPic& s) {
  switch (s.structure()) {
    case fb::PictureStructure::TopField:
      return s.TopFieldOrderCnt();
    case fb::PictureStructure::BottomField:
      return s.BottomFieldOrderCnt();
    default:
      return std::min(s.TopFieldOrderCnt(), s.BottomFieldOrderCnt());
  }
}

// AT2: per picture, the MMCO operations, the set of reference stores after marking (frame_num and POC), their long-term
// marks, and, for a frame picture, FrameNumWrap / PicNum of the short-term stores (JM refreshes them in update_pic_num,
// "upd") and LongTermPicNum of the long-term ones. Returns the number of pictures with MMCO operations compared.
void check_mmco_ops(const fb::AvcRefMarking& m, const std::vector<JmMmco>& expected) {
  const size_t ours_count = m.mmco() == nullptr ? 0 : m.mmco()->size();
  REQUIRE(ours_count == expected.size());
  for (size_t k = 0; k < ours_count; ++k) {
    const fb::AvcMmco& op = *m.mmco()->Get(static_cast<uint32_t>(k));
    const JmMmco& want = expected[k];
    CAPTURE(k, want.op);
    REQUIRE(op.memory_management_control_operation() == want.op);
    if (want.op == 1 || want.op == 3) {
      CHECK(op.difference_of_pic_nums_minus1() == want.diff);
    }
    if (want.op == 2) {
      CHECK(op.long_term_pic_num() == want.ltpn);
    }
    if (want.op == 3 || want.op == 6) {
      CHECK(op.long_term_frame_idx() == want.ltidx);
    }
    if (want.op == 4) {
      CHECK(op.max_long_term_frame_idx_plus1() == want.maxidx1);
    }
  }
}

// Picture numbers of one reference store.
//
// Frame picture: FrameNumWrap and PicNum of a short-term store, LongTermPicNum of a long-term one (8.2.4.1).
//
// Field picture (the first or the second field of a frame): FrameNumWrap is the store's and is compared like for a
// frame. PicNum and LongTermPicNum depend on the field: the index writes the number of the field with the SAME parity
// as the current picture (2 * FrameNumWrap + 1, 2 * LongTermFrameIdx + 1, which is how 8.2.4.1 numbers the same-parity
// field when the current picture is a field), so it is compared with JM's field group (top_field for a top field
// picture, bottom_field for a bottom one) of that parity. JM numbers a field only when that field is marked as
// reference (update_pic_num tests is_reference & 1 / & 2), so a store whose same-parity field is not a reference has no
// JM number to compare. All three are compared only where update_pic_num ran for this picture ("upd"). The current
// picture's own store is not refreshed by JM and is skipped.
// Numbers compared for field pictures (a test pins that the field branch is not vacuous).
size_t g_field_numbers_compared = 0;
// Stores of a field picture whose same-parity field is not a reference: JM has no number for them (a test pins 0).
size_t g_field_numbers_skipped = 0;

void check_store_numbers(const fb::AvcRefPic& s, const JmStore& st, const JmPic& cur) {
  CHECK(s.is_long_term() == (st.lt != 0));
  const bool is_current = st.frame_num == cur.frame_num && st.poc == cur.poc;
  if (is_current) {
    return;
  }
  if (cur.structure == 'F') {
    if (st.lt != 0) {
      CHECK(s.LongTermPicNum() == st.frame_ltpn);
    } else if (cur.upd) {
      CHECK(s.FrameNumWrap() == st.frame_num_wrap);
      CHECK(s.PicNum() == st.frame_pic_num);
    }
    return;
  }
  if (!cur.upd) {
    return;
  }
  const JmField& same_parity = cur.structure == 'T' ? st.top : st.bottom;
  if (st.lt == 0) {
    CHECK(s.FrameNumWrap() == st.frame_num_wrap);
    ++g_field_numbers_compared;
  }
  if (same_parity.ref == 0) {
    ++g_field_numbers_skipped;  // JM does not number a field that is not a reference
    return;
  }
  ++g_field_numbers_compared;
  if (same_parity.lt != 0) {
    CHECK(s.LongTermPicNum() == same_parity.ltpn);
  } else {
    CHECK(s.PicNum() == same_parity.pic_num);
  }
}

size_t check_marking_vs_jm(const fb::StreamIndex& si, const std::vector<JmPic>& jm) {
  REQUIRE(si.frames()->size() == jm.size());
  size_t with_mmco = 0;
  for (uint32_t i = 0; i < si.frames()->size(); ++i) {
    const fb::FrameInfo& f = *si.frames()->Get(i);
    const JmPic& theirs = jm[i];
    CAPTURE(i, theirs.poc, theirs.frame_num);
    REQUIRE(type_of(f) == "AvcRefMarking");
    const fb::AvcRefMarking& m = *nested<fb::AvcRefMarking>(f);
    CHECK(m.frame_num() == theirs.frame_num);
    // The operations JM parsed, without the terminating operation 0 (our mmco[] does not carry it).
    std::vector<JmMmco> expected;
    std::ranges::copy_if(theirs.mmco, std::back_inserter(expected), [](const JmMmco& op) { return op.op != 0; });
    check_mmco_ops(m, expected);
    with_mmco += expected.empty() ? 0U : 1U;

    // Reference stores after marking: identified by (frame_num, POC), which JM's FrameStore carries.
    std::map<std::pair<unsigned, int>, const fb::AvcRefPic*> ours;
    for (const fb::AvcRefPic* s : *m.dpb_after()) {
      if (s->is_reference()) {
        ours[{static_cast<unsigned>(s->FrameNum()), store_poc(*s)}] = s;
      }
    }
    size_t jm_refs = 0;
    for (const JmStore& st : theirs.stores) {
      if (st.ref == 0) {
        continue;
      }
      ++jm_refs;
      CAPTURE(st.frame_num, st.poc);
      const auto it = ours.find({st.frame_num, st.poc});
      REQUIRE(it != ours.end());
      check_store_numbers(*it->second, st, theirs);
    }
    CHECK(ours.size() == jm_refs);
  }
  return with_mmco;
}

}  // namespace

TEST_CASE(
    "ref_state: MR9_BT_B marking equals JM's MMCO operations, reference stores and picture numbers "
    "(WI-4.113 AT2, JM goldens)",
    "[index][h264][ref_state][fast][needs-corpus]") {
  const std::filesystem::path path =
      std::filesystem::path(OVT_TEST_SOURCE_DIR) / "tests" / "golden" / "h264" / "jvt_MR9_BT_B.jm-marking.txt.gz";
  std::string text;
  if (!ovt::test::read_golden_text(path, text)) {
    SKIP("no JM marking golden yet: " << path.string());
  }
  const Bytes index = index_annexb(read_file(ovt::test::corpus_or_skip("jvt_MR9_BT_B")), fb::Codec::H264);
  // MR9_BT_B carries MMCO 3 (and 1, 4) on five of its 64 pictures (JM's own MMCO lines).
  g_field_numbers_compared = 0;
  g_field_numbers_skipped = 0;
  CHECK(check_marking_vs_jm(root_of(index), parse_jm_marking(text)) == 5);
  // The 12 field pictures of the stream (all with upd = 1) compare 118 numbers: FrameNumWrap of the short-term stores
  // and the same-parity PicNum / LongTermPicNum of every store whose same-parity field is a reference.
  CHECK(g_field_numbers_compared == 118);
  // The skip for a store whose same-parity field is not a reference never fires in this stream (0 of 68 stores), so
  // every store of a field picture is compared; a change that makes it fire shows up here.
  CHECK(g_field_numbers_skipped == 0);
}

TEST_CASE("ref_state: the JM marking parser reads its own format", "[index][h264][ref_state][fast]") {
  const std::vector<JmPic> pics = parse_jm_marking(
      "# header\nMMCO 0 op=4 diff=0 ltpn=0 ltidx=0 maxidx1=2\nMMCO 0 op=0 diff=0 ltpn=0 ltidx=0 maxidx1=0\n"
      "PIC 0 F poc=24 frame_num=4 idr=0 mmco5=0 upd=1 stores=1\n"
      " S 0 fn=3 fnw=3 used=3 ref=3 lt=3 ltidx=1 nonex=0 poc=18 F[poc=18 pn=3 ltpn=1 ltidx=1 lt=1 ref=1] T[poc=18 pn=0 "
      "ltpn=0 ltidx=0 lt=1 ref=1]\n");
  REQUIRE(pics.size() == 1);
  CHECK(pics[0].poc == 24);
  CHECK(pics[0].frame_num == 4);
  CHECK(pics[0].upd);
  REQUIRE(pics[0].mmco.size() == 2);
  CHECK(pics[0].mmco[0].maxidx1 == 2);
  REQUIRE(pics[0].stores.size() == 1);
  CHECK(pics[0].stores[0].lt == 3);
  CHECK(pics[0].stores[0].frame_pic_num == 3);
  CHECK(pics[0].stores[0].frame_ltpn == 1);
}

TEST_CASE("ref_state: a store dropped after MMCO 5 keeps the DPB's reset frame_num and order counts (#2060)",
          "[index][h264][ref_state][slow][needs-corpus]") {
  // jvt_sp1_bt_a picture 10 (decode index 10) carries memory_management_control_operation 5: its FrameInfo keeps the
  // decoded POC 11 and frame_num 10, while the DPB stores it with frame_num 0 and both order counts 0 (8.2.1,
  // tempPicOrderCnt). Picture 11 drops it by the sliding window; JM still holds it as frame_num 0, POC 0.
  const Bytes index = index_annexb(read_file(ovt::test::corpus_or_skip("jvt_sp1_bt_a")), fb::Codec::H264);
  const fb::StreamIndex& si = root_of(index);
  REQUIRE(si.frames()->size() > 12);
  CHECK(si.frames()->Get(10)->poc() == 11);
  for (const uint32_t i : {10U, 11U}) {
    const fb::AvcRefMarking& m = *nested<fb::AvcRefMarking>(*si.frames()->Get(i));
    const fb::AvcRefPic* mmco5_store = nullptr;
    for (const fb::AvcRefPic* s : *m.dpb_after()) {
      if (s->frame()->decode_index() == 10) {
        mmco5_store = s;
      }
    }
    REQUIRE(mmco5_store != nullptr);
    CAPTURE(i);
    CHECK(mmco5_store->FrameNum() == 0);
    CHECK(mmco5_store->TopFieldOrderCnt() == 0);
    CHECK(mmco5_store->BottomFieldOrderCnt() == 0);
    CHECK(mmco5_store->is_reference() == (i == 10));
  }
}
