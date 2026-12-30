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
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/cxx/model/validator.hpp"
#include "ovt/cxx/syntax/unit_scan.hpp"
#include "ovt_model_generated.h"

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
    if (f->type() == fb::FrameType::I) {
      CHECK(type_of(*f).empty());  // an I picture has no list: no bytes spent
      CHECK(f->ref_state() == nullptr);
      continue;
    }
    REQUIRE(type_of(*f) == "HevcRps");
    const fb::HevcRps& rps = *nested<fb::HevcRps>(*f);
    CHECK(rps.PicOrderCntVal() == f->poc());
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
    if (f->type() == fb::FrameType::I) {
      CHECK(type_of(*f).empty());
      continue;
    }
    REQUIRE(type_of(*f) == "AvcRefMarking");
    const fb::AvcRefMarking& m = *nested<fb::AvcRefMarking>(*f);
    REQUIRE(m.dpb_after() != nullptr);
    // dpb_after starts with the frame stores of FrameInfo.dpb_after (is_reference), in order.
    REQUIRE(f->dpb_after() != nullptr);
    REQUIRE(m.dpb_after()->size() >= f->dpb_after()->size());
    for (uint32_t i = 0; i < m.dpb_after()->size(); ++i) {
      const fb::AvcRefPic& pic = *m.dpb_after()->Get(i);
      REQUIRE(pic.frame() != nullptr);
      CHECK(pic.is_reference() == (i < f->dpb_after()->size()));
      if (i < f->dpb_after()->size()) {
        CHECK(pic.frame()->decode_index() == f->dpb_after()->Get(i));
      }
      CHECK_FALSE(pic.is_long_term());
      if (pic.frame()->decode_index() != f->id()->decode_index()) {
        check_frame_id(si, *f, *pic.frame());
      }
      const fb::FrameInfo& store = *si.frames()->Get(static_cast<uint32_t>(pic.frame()->decode_index()));
      CHECK(pic.TopFieldOrderCnt() == store.poc());
      CHECK(pic.BottomFieldOrderCnt() == store.poc());
    }
    std::set<int32_t> named;
    for (const auto* list : {m.RefPicList0(), m.RefPicList1()}) {
      REQUIRE(list != nullptr);
      for (const int8_t e : *list) {
        REQUIRE(e >= 0);  // no non-existing frame in this stream
        REQUIRE(static_cast<uint32_t>(e) < m.dpb_after()->size());
        named.insert(m.dpb_after()->Get(static_cast<uint32_t>(e))->frame()->decode_index());
      }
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
