// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.106 tests: the verify-mode comparator (chapter 7 §7.6.4) and the D.3.19
// picture hashes over synthetic FrameAnalysis buffers and planes. Step 5 of the
// WI: identical inputs give an empty report; a deliberately corrupted plane
// gives VER-0001 with the position (acceptance test 3: one flipped sample names
// its coordinate). The JSON of the report is covered by
// test_analysis_verify_report_json.cpp.

#include <flatbuffers/flatbuffers.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/syntax/h265/sei.hpp"
#include "ovt_model_generated.h"
#include "picture_hash.hpp"
#include "verify_mode.hpp"

namespace verify = ovt::analysis::verify;
using ovt::model::PlaneView;
using ovt::model::SampleFormat;

namespace {

// ---- synthetic planes
// -------------------------------------------------------------------------------------

struct Plane {
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t bit_depth = 8;
  std::vector<uint8_t> bytes;  // stride = width * sample_bytes (+ 3 bytes of
                               // padding per row to test strides)

  [[nodiscard]] uint8_t sample_bytes() const { return bit_depth > 8 ? 2 : 1; }
  [[nodiscard]] uint32_t stride() const { return width * sample_bytes() + 3; }

  static Plane filled(uint32_t w, uint32_t h, uint8_t depth, uint32_t seed) {
    Plane p;
    p.width = w;
    p.height = h;
    p.bit_depth = depth;
    p.bytes.assign(static_cast<std::size_t>(p.stride()) * h, 0xEE);
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        p.set(x, y, (seed + 7 * x + 13 * y) % (1U << depth));
      }
    }
    return p;
  }
  [[nodiscard]] std::size_t at(uint32_t x, uint32_t y) const {
    return static_cast<std::size_t>(y) * stride() + static_cast<std::size_t>(x) * sample_bytes();
  }
  void set(uint32_t x, uint32_t y, uint32_t v) {
    if (sample_bytes() == 1) {
      bytes[at(x, y)] = static_cast<uint8_t>(v);
    } else {
      bytes[at(x, y)] = static_cast<uint8_t>(v & 0xFFU);
      bytes[at(x, y) + 1] = static_cast<uint8_t>(v >> 8U);
    }
  }
  [[nodiscard]] uint32_t get(uint32_t x, uint32_t y) const {
    return sample_bytes() == 1 ? bytes[at(x, y)] : static_cast<uint32_t>(bytes[at(x, y)] | (bytes[at(x, y) + 1] << 8U));
  }
  [[nodiscard]] PlaneView view(uint8_t plane) const {
    PlaneView v;
    v.data = bytes.data();
    v.width = width;
    v.height = height;
    v.stride_bytes = stride();
    v.bit_depth = bit_depth;
    v.sample_bytes = sample_bytes();
    v.format = sample_bytes() == 1 ? SampleFormat::U8 : SampleFormat::U16LE;
    v.plane = plane;
    v.stage = 0;
    return v;
  }
};

// Planes of one plugin, keyed by blob id.
struct PlaneSet {
  std::map<std::string, Plane> planes;

  [[nodiscard]] verify::PlaneLookup lookup() const {
    return [this](std::string_view id) -> std::optional<PlaneView> {
      const auto it = planes.find(std::string(id));
      if (it == planes.end()) {
        return std::nullopt;
      }
      return it->second.view(0);
    };
  }
};

// ---- synthetic FrameAnalysis
// ------------------------------------------------------------------------------

struct Leaf {
  ovt::fb::BlockKind kind;
  int32_t x, y, w, h;
};

struct Spec {
  std::string plugin_id = "de265";
  int32_t decode_index = 7;
  int32_t coded_w = 16;
  int32_t coded_h = 8;
  uint8_t chroma_format = 1;
  // planes: blob id per plane, "" = not exported
  std::array<std::string, 3> blob_ids{"recon-y", "recon-u", "recon-v"};
  std::array<uint32_t, 3> plane_w{16, 8, 8};
  std::array<uint32_t, 3> plane_h{8, 4, 4};
  uint8_t bit_depth = 8;
  // grid (4 x 2 cells for 16 x 8)
  bool grid = true;
  std::vector<int16_t> qp = {26, 26, 27, 27, 28, 28, 29, 29};
  std::vector<uint8_t> pred = {1, 1, 2, 2, 2, 2, 3, 3};
  std::vector<int16_t> mv0_x = {0, 0, 4, 4, -8, -8, 0, 0};
  std::vector<int8_t> ref0 = {-1, -1, 0, 0, 1, 1, -1, -1};
  std::vector<uint8_t> filter_idx;  // empty = not announced
  // refs: index -> decode_index
  std::vector<std::pair<uint8_t, int32_t>> refs = {{0, 5}, {1, 6}};
  // blocks: root 0 with leaves
  std::vector<Leaf> leaves = {{ovt::fb::BlockKind::CU, 0, 0, 8, 8}, {ovt::fb::BlockKind::CU, 8, 0, 8, 8}};
};

std::vector<uint8_t> build(const Spec& s) {
  flatbuffers::FlatBufferBuilder fbb(2048);
  const auto plugin_id = fbb.CreateString(s.plugin_id);
  const auto plugin_version = fbb.CreateString("1.0");

  // planes
  std::vector<flatbuffers::Offset<ovt::fb::PlaneRef>> plane_refs;
  for (uint8_t p = 0; p < 3; ++p) {
    if (s.blob_ids[p].empty()) {
      continue;
    }
    const auto blob = fbb.CreateString(s.blob_ids[p]);
    ovt::fb::PlaneRefBuilder b(fbb);
    b.add_stage(ovt::fb::PlaneStage::Reconstruction);
    b.add_plane(p);
    b.add_width(s.plane_w[p]);
    b.add_height(s.plane_h[p]);
    b.add_stride_bytes(s.plane_w[p] * (s.bit_depth > 8 ? 2U : 1U) + 3);
    b.add_bit_depth(s.bit_depth);
    b.add_sample_bytes(s.bit_depth > 8 ? 2 : 1);
    b.add_blob_id(blob);
    plane_refs.push_back(b.Finish());
  }
  const auto planes = fbb.CreateVector(plane_refs);

  // refs
  std::vector<flatbuffers::Offset<ovt::fb::RefSlot>> ref_slots;
  for (const auto& [index, decode_index] : s.refs) {
    const auto name = fbb.CreateString("L0[" + std::to_string(index) + "]");
    const ovt::fb::FrameId id(decode_index, decode_index);
    ovt::fb::RefSlotBuilder b(fbb);
    b.add_index(index);
    b.add_frame(&id);
    b.add_name(name);
    ref_slots.push_back(b.Finish());
  }
  const auto refs = fbb.CreateVector(ref_slots);

  // grid
  flatbuffers::Offset<ovt::fb::CellGrid> grid;
  if (s.grid) {
    const auto qp = fbb.CreateVector(s.qp);
    const auto pred = fbb.CreateVector(s.pred);
    const auto mv0_x = fbb.CreateVector(s.mv0_x);
    const auto ref0 = fbb.CreateVector(s.ref0);
    const auto filter_idx =
        s.filter_idx.empty() ? flatbuffers::Offset<flatbuffers::Vector<uint8_t>>() : fbb.CreateVector(s.filter_idx);
    ovt::fb::CellGridBuilder b(fbb);
    b.add_cells_w(static_cast<uint32_t>((s.coded_w + 3) / 4));
    b.add_cells_h(static_cast<uint32_t>((s.coded_h + 3) / 4));
    b.add_qp(qp);
    b.add_pred(pred);
    b.add_mv0_x(mv0_x);
    b.add_ref0(ref0);
    if (!s.filter_idx.empty()) {
      b.add_filter_idx(filter_idx);
    }
    grid = b.Finish();
  }

  // blocks: 0 = root with children 1..n
  std::vector<flatbuffers::Offset<ovt::fb::Block>> blocks;
  {
    std::vector<uint32_t> child_ids;
    child_ids.reserve(s.leaves.size());
    for (uint32_t i = 0; i < s.leaves.size(); ++i) {
      child_ids.push_back(i + 1);
    }
    const auto children = fbb.CreateVector(child_ids);
    const ovt::fb::Rect rect(0, 0, s.coded_w, s.coded_h);
    ovt::fb::BlockBuilder b(fbb);
    b.add_id(0);
    b.add_children(children);
    b.add_kind(ovt::fb::BlockKind::Other);
    b.add_rect(&rect);
    blocks.push_back(b.Finish());
  }
  for (uint32_t i = 0; i < s.leaves.size(); ++i) {
    const Leaf& l = s.leaves[i];
    const ovt::fb::Rect rect(l.x, l.y, l.w, l.h);
    ovt::fb::BlockBuilder b(fbb);
    b.add_id(i + 1);
    b.add_parent(0);
    b.add_kind(l.kind);
    b.add_rect(&rect);
    blocks.push_back(b.Finish());
  }
  const auto blocks_vec = fbb.CreateVector(blocks);

  // frame
  const ovt::fb::FrameId id(s.decode_index, s.decode_index);
  const ovt::fb::Rect coded(0, 0, s.coded_w, s.coded_h);
  ovt::fb::FrameInfoBuilder fi(fbb);
  fi.add_id(&id);
  fi.add_coded_size(&coded);
  fi.add_crop(&coded);
  fi.add_chroma_format(s.chroma_format);
  fi.add_bit_depth_luma(s.bit_depth);
  fi.add_bit_depth_chroma(s.bit_depth);
  const auto frame = fi.Finish();

  ovt::fb::FrameAnalysisBuilder fa(fbb);
  fa.add_schema_version(1);
  fa.add_plugin_id(plugin_id);
  fa.add_plugin_version(plugin_version);
  fa.add_frame(frame);
  if (s.grid) {
    fa.add_grid(grid);
  }
  fa.add_blocks(blocks_vec);
  fa.add_refs(refs);
  fa.add_planes(planes);
  ovt::fb::FinishFrameAnalysisBuffer(fbb, fa.Finish());
  return {fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize()};
}

PlaneSet planes_for(const Spec& s, uint32_t seed) {
  PlaneSet set;
  for (uint8_t p = 0; p < 3; ++p) {
    if (!s.blob_ids[p].empty()) {
      set.planes[s.blob_ids[p]] = Plane::filled(s.plane_w[p], s.plane_h[p], s.bit_depth, seed + p);
    }
  }
  return set;
}

struct Side {
  Spec spec;
  std::vector<uint8_t> fb;
  PlaneSet planes;
  [[nodiscard]] verify::FrameInput input() const { return verify::FrameInput{fb, planes.lookup(), spec.plugin_id}; }
};

Side make(const Spec& spec, uint32_t seed = 100) {
  Side s;
  s.spec = spec;
  s.fb = build(spec);
  s.planes = planes_for(spec, seed);
  return s;
}

std::vector<std::string> codes(const verify::FrameResult& r) {
  std::vector<std::string> out;
  out.reserve(r.diagnostics.size());
  for (const auto& d : r.diagnostics) {
    out.push_back(d.code);
  }
  return out;
}

// Null-safe FlatBuffers accessors: an absent field reads as empty, so GCC's
// -Wnull-dereference (which the CI flags enable at -O2) has nothing to warn
// about and a missing field fails the comparison rather than the process.
std::string_view sv(const flatbuffers::String* s) {
  return s == nullptr ? std::string_view{} : s->string_view();
}

template <class T>
const T& at(const flatbuffers::Vector<flatbuffers::Offset<T>>* v, flatbuffers::uoffset_t i) {
  REQUIRE(v != nullptr);
  REQUIRE(i < v->size());
  const T* e = v->Get(i);
  REQUIRE(e != nullptr);
  return *e;
}

template <class T>
flatbuffers::uoffset_t count(const flatbuffers::Vector<T>* v) {
  return v == nullptr ? 0 : v->size();
}

const ovt::fb::VerifyReport& report_of(const std::vector<uint8_t>& buf) {
  flatbuffers::Verifier v(buf.data(), buf.size());
  REQUIRE(v.VerifyBuffer<ovt::fb::VerifyReport>(nullptr));
  const auto* r = flatbuffers::GetRoot<ovt::fb::VerifyReport>(buf.data());
  REQUIRE(r != nullptr);
  return *r;
}

std::string hex(std::span<const uint8_t> bytes) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string out;
  for (const uint8_t b : bytes) {
    out.push_back(kHex[b >> 4U]);
    out.push_back(kHex[b & 0xFU]);
  }
  return out;
}

}  // namespace

// ---- comparator
// -------------------------------------------------------------------------------------------

TEST_CASE("verify_mode: identical inputs give an empty, passing result and report", "[fast][unit][analysis][verify]") {
  Spec oracle_spec;
  oracle_spec.plugin_id = "hm";
  const Side a = make(Spec{});
  const Side b = make(oracle_spec);  // same seed: identical planes
  const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), verify::Options{});
  CHECK(r.ok);
  CHECK(r.diagnostics.empty());
  CHECK(r.frame.decode_index() == 7);
  CHECK(r.planes_compared_mask == 0x7);
  CHECK(r.plane_mismatch_mask == 0);
  CHECK(r.max_abs_diff == 0);
  CHECK(r.first_mismatch_x == -1);
  CHECK(r.mismatch_map.empty());
  CHECK(r.against == verify::CheckStatus::Pass);
  CHECK(r.hash == verify::CheckStatus::Skipped);

  verify::ReportBuilder rb("against", "de265", "hm", 0);
  rb.add_frame(r);
  CHECK(rb.all_passed());
  const std::vector<uint8_t> buf = rb.finish();
  const ovt::fb::VerifyReport& report = report_of(buf);
  CHECK(sv(report.mode()) == "against");
  CHECK(sv(report.plugin()) == "de265");
  CHECK(sv(report.oracle()) == "hm");
  CHECK(report.frames_ok() == 1);
  CHECK(report.frames_failed() == 0);
  REQUIRE(count(report.frames()) == 1);
  CHECK(at(report.frames(), 0).ok());
  CHECK(count(at(report.frames(), 0).diagnostics()) == 0);
  REQUIRE(count(report.checks()) == 3);
  CHECK(sv(at(report.checks(), 0).name()) == "hash");
  CHECK(sv(at(report.checks(), 0).status()) == "skipped");
  CHECK(sv(at(report.checks(), 1).name()) == "levels");
  CHECK(sv(at(report.checks(), 1).status()) == "skipped");
  CHECK(sv(at(report.checks(), 2).name()) == "against");
  CHECK(sv(at(report.checks(), 2).status()) == "pass");
  CHECK(count(report.diagnostics()) == 0);
  // Determinism (§0.7.5): the same inputs give the same bytes.
  CHECK(rb.finish() == buf);
}

TEST_CASE(
    "verify_mode: one flipped sample is a VER-0001 that names its "
    "coordinate (AT3)",
    "[fast][unit][analysis][verify]") {
  const Side a = make(Spec{});
  Side b = make(Spec{});
  Plane& y = b.planes.planes["recon-y"];
  y.set(5, 3, y.get(5, 3) ^ 0x10U);  // one sample of the oracle's luma plane
  const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), verify::Options{});
  CHECK_FALSE(r.ok);
  CHECK(r.against == verify::CheckStatus::Fail);
  REQUIRE(r.diagnostics.size() == 1);
  CHECK(r.diagnostics[0].code == "VER-0001");
  CHECK(r.diagnostics[0].severity == ovt::fb::Severity::Error);
  CHECK(r.diagnostics[0].message.starts_with("reconstruction mismatch at (5,3) plane 0: "));
  CHECK(r.plane_mismatch_mask == 0x1);
  CHECK(r.max_abs_diff == 0x10);
  CHECK(r.first_mismatch_x == 5);
  CHECK(r.first_mismatch_y == 3);
  REQUIRE(r.positions.size() == 1);
  CHECK(r.positions[0].plane == 0);
  CHECK(r.positions[0].x == 5);
  CHECK(r.positions[0].y == 3);
  CHECK(r.positions[0].a == a.planes.planes.at("recon-y").get(5, 3));
  CHECK(r.positions[0].b == y.get(5, 3));
  // Heat map: 4 x 2 cells of a 16 x 8 picture; (5,3) is cell (1,0), bit 0.
  CHECK(r.mismatch_cells_w == 4);
  CHECK(r.mismatch_cells_h == 2);
  REQUIRE(r.mismatch_map.size() == 8);
  CHECK(r.mismatch_map[1] == 0x1);
  for (std::size_t i = 0; i < 8; ++i) {
    if (i != 1) {
      CHECK(r.mismatch_map[i] == 0);
    }
  }

  verify::ReportBuilder rb("against", "de265", "hm", 0);
  rb.add_frame(r, "map-7");
  CHECK_FALSE(rb.all_passed());
  const std::vector<uint8_t> buf = rb.finish();
  const ovt::fb::VerifyReport& report = report_of(buf);
  CHECK(report.frames_failed() == 1);
  const ovt::fb::VerifyFrame& f = at(report.frames(), 0);
  CHECK_FALSE(f.ok());
  CHECK(f.first_mismatch_x() == 5);
  CHECK(f.first_mismatch_y() == 3);
  CHECK(f.plane_mismatch_mask() == 1);
  CHECK(f.max_abs_diff() == 0x10);
  CHECK(sv(f.mismatch_map_blob()) == "map-7");
  CHECK(f.mismatch_cells_w() == 4);
  CHECK(f.mismatch_cells_h() == 2);
  REQUIRE(count(f.diagnostics()) == 1);
  CHECK(sv(at(f.diagnostics(), 0).code()) == "VER-0001");
  CHECK(sv(at(report.checks(), 2).status()) == "fail");
}

TEST_CASE("verify_mode: an oversized coded_size does not size the heat map (fuzz finding)",
          "[fast][unit][analysis][verify]") {
  // FrameInfo.coded_size comes from a plugin or a cache file. A 65 535 x 65 535 claim over 16 x 8 planes once
  // allocated a 268 MB map on the first mismatch (ovt_fuzz_verify_mode, out of memory); the map follows the luma
  // plane actually compared instead, and never more than 16 896 samples per side.
  Spec big;
  big.coded_w = 65535;
  big.coded_h = 65535;
  big.grid = false;
  const Side a = make(big);
  Side b = make(big);
  Plane& y = b.planes.planes["recon-y"];
  y.set(5, 3, y.get(5, 3) ^ 0x10U);
  Plane& u = b.planes.planes["recon-u"];
  u.set(7, 3, u.get(7, 3) ^ 0x01U);  // chroma (7,3) of 8 x 4 scales to luma (14,6): cell (3,1)
  const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), verify::Options{});
  CHECK_FALSE(r.ok);
  CHECK(r.mismatch_cells_w == 4);
  CHECK(r.mismatch_cells_h == 2);
  REQUIRE(r.mismatch_map.size() == 8);
  CHECK(r.mismatch_map[1] == 0x1);
  CHECK(r.mismatch_map[7] == 0x2);

  // Without a luma plane the absolute bound holds: 16 896 / 4 = 4 224 cells per side at most.
  Spec chroma_only = big;
  chroma_only.blob_ids[0] = "";
  const Side c = make(chroma_only);
  Side d = make(chroma_only);
  Plane& du = d.planes.planes["recon-u"];
  du.set(0, 0, du.get(0, 0) ^ 0x01U);
  const verify::FrameResult rc = verify::compare_frame(c.input(), d.input(), verify::Options{});
  CHECK_FALSE(rc.ok);
  CHECK(rc.mismatch_cells_w == 4224);
  CHECK(rc.mismatch_cells_h == 4224);
  CHECK(rc.mismatch_map.size() == static_cast<std::size_t>(4224) * 4224);
  CHECK(rc.mismatch_map[0] == 0x2);
}

TEST_CASE("verify_mode: chroma mismatch, tolerance and the 100-position cap", "[fast][unit][analysis][verify]") {
  const Side a = make(Spec{});
  SECTION("a chroma difference sets bit 1 and lands in the luma-scaled cell") {
    Side b = make(Spec{});
    Plane& u = b.planes.planes["recon-u"];
    u.set(7, 3, u.get(7, 3) + 1);  // chroma (7,3) of a 4:2:0 8x4 plane = luma (14,6) = cell (3,1)
    const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), verify::Options{});
    CHECK(r.plane_mismatch_mask == 0x2);
    CHECK(r.first_mismatch_x == 7);
    CHECK(r.first_mismatch_y == 3);
    REQUIRE(r.mismatch_map.size() == 8);
    CHECK(r.mismatch_map[1 * 4 + 3] == 0x2);
    CHECK(r.diagnostics[0].message.starts_with("reconstruction mismatch at (7,3) plane 1: "));
  }
  SECTION("differences within --tolerance are accepted") {
    Side b = make(Spec{});
    Plane& y = b.planes.planes["recon-y"];
    y.set(0, 0, y.get(0, 0) ^ 0x1U);
    verify::Options opt;
    opt.tolerance = 1;
    const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), opt);
    CHECK(r.ok);
    CHECK(r.diagnostics.empty());
    CHECK(r.plane_mismatch_mask == 0);
    const verify::FrameResult strict = verify::compare_frame(a.input(), b.input(), verify::Options{});
    CHECK_FALSE(strict.ok);
  }
  SECTION(
      "at most max_positions VER-0001 are kept but the mask, max and map "
      "cover every sample") {
    const Side big_a = make(Spec{}, 1);
    const Side big_b = make(Spec{}, 2);  // every sample differs
    const verify::FrameResult r = verify::compare_frame(big_a.input(), big_b.input(), verify::Options{});
    CHECK(r.positions.size() == 100);
    CHECK(r.diagnostics.size() == 100);
    CHECK(r.plane_mismatch_mask == 0x7);
    for (const uint8_t cell : r.mismatch_map) {
      CHECK(cell == 0x7);
    }
    verify::Options few;
    few.max_positions = 3;
    CHECK(verify::compare_frame(big_a.input(), big_b.input(), few).positions.size() == 3);
  }
  SECTION("a plane missing on one side is not compared") {
    Spec no_v;
    no_v.blob_ids[2] = "";
    const Side b = make(no_v);
    const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), verify::Options{});
    CHECK(r.ok);
    CHECK(r.planes_compared_mask == 0x3);
  }
  SECTION("planes of different geometry are one VER-0001 with the geometry") {
    Spec other;
    other.plane_w[0] = 12;
    const Side b = make(other);
    const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), verify::Options{});
    CHECK_FALSE(r.ok);
    REQUIRE(r.diagnostics.size() == 1);
    CHECK(r.diagnostics[0].message == "reconstruction mismatch at (0,0) plane 0: geometry 16x8x8 != 12x8x8");
    CHECK(r.max_abs_diff == 255);
    CHECK(r.plane_mismatch_mask == 0x1);
  }
  SECTION("10-bit planes compare their 16-bit samples") {
    Spec ten;
    ten.bit_depth = 10;
    const Side a10 = make(ten);
    Side b10 = make(ten);
    Plane& y = b10.planes.planes["recon-y"];
    y.set(2, 1, y.get(2, 1) ^ 0x200U);
    const verify::FrameResult r = verify::compare_frame(a10.input(), b10.input(), verify::Options{});
    CHECK(r.max_abs_diff == 0x200);
    CHECK(r.first_mismatch_x == 2);
  }
}

TEST_CASE(
    "verify_mode: CellGrid fields both plugins fill are compared per "
    "cell (VER-0002)",
    "[fast][unit][analysis][verify]") {
  const Side a = make(Spec{});
  SECTION("qp differing in three cells") {
    Spec s;
    s.qp[1] = 30;
    s.qp[4] = 30;
    s.qp[7] = 30;
    const Side b = make(s);
    const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), verify::Options{});
    REQUIRE(r.diagnostics.size() == 1);
    CHECK(r.diagnostics[0].code == "VER-0002");
    CHECK(r.diagnostics[0].message == "qp differs in 3 cells");
    CHECK_FALSE(r.ok);
  }
  SECTION("ref0 is compared through the resolved frame, not the slot index") {
    Spec renumbered;  // the oracle numbers its slots the other way round but
                      // points at the same frames
    renumbered.refs = {{0, 6}, {1, 5}};
    for (auto& v : renumbered.ref0) {
      if (v >= 0) {
        v = static_cast<int8_t>(1 - v);
      }
    }
    const Side b = make(renumbered);
    CHECK(verify::compare_frame(a.input(), b.input(), verify::Options{}).ok);

    Spec other_frame;  // same indices, slot 1 now names decode index 4
    other_frame.refs = {{0, 5}, {1, 4}};
    const Side c = make(other_frame);
    const verify::FrameResult r = verify::compare_frame(a.input(), c.input(), verify::Options{});
    REQUIRE(r.diagnostics.size() == 1);
    CHECK(r.diagnostics[0].message == "ref0 differs in 2 cells");
  }
  SECTION("a field announced by one plugin only is not compared") {
    Spec s;
    s.filter_idx = {1, 1, 1, 1, 1, 1, 1, 1};
    const Side b = make(s);
    CHECK(verify::compare_frame(a.input(), b.input(), verify::Options{}).ok);
  }
  SECTION("grids of different dimensions are one VER-0002") {
    Spec s;
    s.coded_w = 20;
    s.plane_w[0] = 20;
    s.plane_w[1] = 10;
    s.plane_w[2] = 10;
    s.qp.resize(10, 26);
    s.pred.resize(10, 1);
    s.mv0_x.resize(10, 0);
    s.ref0.resize(10, -1);
    const Side b = make(s);
    verify::Options grids_only;
    grids_only.compare_planes = false;
    grids_only.compare_trees = false;
    const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), grids_only);
    REQUIRE(r.diagnostics.size() == 1);
    CHECK(r.diagnostics[0].message == "cells_w/cells_h differs in 10 cells");
  }
  SECTION("compare_grids off") {
    Spec s;
    s.qp[0] = 1;
    const Side b = make(s);
    verify::Options opt;
    opt.compare_grids = false;
    CHECK(verify::compare_frame(a.input(), b.input(), opt).ok);
  }
}

TEST_CASE(
    "verify_mode: block trees are compared as leaf (kind, rect) "
    "multisets (VER-0003)",
    "[fast][unit][analysis][verify]") {
  const Side a = make(Spec{});
  Spec s;
  s.plugin_id = "hm";
  s.leaves = {{ovt::fb::BlockKind::CU, 0, 0, 8, 8},
              {ovt::fb::BlockKind::CU, 8, 0, 4, 8},
              {ovt::fb::BlockKind::CU, 12, 0, 4, 8}};
  const Side b = make(s);
  const verify::FrameResult r = verify::compare_frame(a.input(), b.input(), verify::Options{});
  const std::vector<std::string> c = codes(r);
  REQUIRE(c.size() == 2);
  CHECK(r.diagnostics[0].message == "block tree differs (1 leaves only in de265)");
  CHECK(r.diagnostics[1].message == "block tree differs (2 leaves only in hm)");
  // The same leaves with a different kind differ too.
  Spec kinds;
  kinds.leaves[0].kind = ovt::fb::BlockKind::PU;
  const Side k = make(kinds);
  CHECK(codes(verify::compare_frame(a.input(), k.input(), verify::Options{})) ==
        std::vector<std::string>{"VER-0003", "VER-0003"});
  verify::Options opt;
  opt.compare_trees = false;
  CHECK(verify::compare_frame(a.input(), b.input(), opt).ok);
}

TEST_CASE(
    "verify_mode: decoded_picture_hash SEI against a plugin's "
    "reconstruction (VER-0004)",
    "[fast][unit][analysis][verify]") {
  const Side a = make(Spec{});
  const std::array<PlaneView, 3> views = {a.planes.planes.at("recon-y").view(0), a.planes.planes.at("recon-u").view(1),
                                          a.planes.planes.at("recon-v").view(2)};
  ovt::syntax::h265::DecodedPictureHash sei;
  sei.num_components = 3;
  SECTION("MD5 pass and fail") {
    sei.hash_type = 0;
    for (std::size_t c = 0; c < 3; ++c) {
      sei.picture_md5[c] = ovt::decode::plane_md5(views[c]);
    }
    verify::FrameResult r;
    verify::check_picture_hash(a.input(), sei, r);
    CHECK(r.hash == verify::CheckStatus::Pass);
    CHECK(r.ok);
    CHECK(r.declared_hash == r.computed_hash);
    CHECK(r.declared_hash.starts_with("md5:"));
    CHECK(r.frame.decode_index() == 7);

    sei.picture_md5[2][0] ^= 1U;
    verify::FrameResult bad;
    verify::check_picture_hash(a.input(), sei, bad);
    CHECK(bad.hash == verify::CheckStatus::Fail);
    CHECK_FALSE(bad.ok);
    REQUIRE(bad.diagnostics.size() == 1);
    CHECK(bad.diagnostics[0].code == "VER-0004");
    CHECK(bad.diagnostics[0].message == "decoded picture hash mismatch (plugin de265)");
    CHECK(bad.declared_hash != bad.computed_hash);
  }
  SECTION("CRC and checksum kinds") {
    sei.hash_type = 1;
    for (std::size_t c = 0; c < 3; ++c) {
      sei.picture_crc[c] = ovt::decode::plane_crc(views[c]);
    }
    verify::FrameResult r;
    verify::check_picture_hash(a.input(), sei, r);
    CHECK(r.hash == verify::CheckStatus::Pass);
    CHECK(r.computed_hash.starts_with("crc:"));
    sei.hash_type = 2;
    for (std::size_t c = 0; c < 3; ++c) {
      sei.picture_checksum[c] = ovt::decode::plane_checksum(views[c]);
    }
    verify::FrameResult r2;
    verify::check_picture_hash(a.input(), sei, r2);
    CHECK(r2.hash == verify::CheckStatus::Pass);
    CHECK(r2.computed_hash.starts_with("checksum:"));
  }
  SECTION("4:0:0 hashes one component only") {
    sei.hash_type = 0;
    sei.num_components = 1;
    sei.picture_md5[0] = ovt::decode::plane_md5(views[0]);
    Spec mono;
    mono.chroma_format = 0;
    mono.blob_ids[1] = "";
    mono.blob_ids[2] = "";
    const Side m = make(mono);
    verify::FrameResult r;
    verify::check_picture_hash(m.input(), sei, r);
    CHECK(r.hash == verify::CheckStatus::Pass);
    CHECK(r.computed_hash == "md5:" + hex(sei.picture_md5[0]));
  }
  SECTION("reserved hash_type or missing planes leave the check Skipped") {
    sei.hash_type = 5;
    verify::FrameResult r;
    verify::check_picture_hash(a.input(), sei, r);
    CHECK(r.hash == verify::CheckStatus::Skipped);
    CHECK(r.ok);
    sei.hash_type = 0;
    Spec no_planes;
    no_planes.blob_ids = {"", "", ""};
    const Side n = make(no_planes);
    verify::FrameResult r2;
    verify::check_picture_hash(n.input(), sei, r2);
    CHECK(r2.hash == verify::CheckStatus::Skipped);
    CHECK(r2.declared_hash.empty());
  }
  SECTION(
      "the report derives the hash check from the frames and keeps the "
      "hash strings") {
    sei.hash_type = 0;
    for (std::size_t c = 0; c < 3; ++c) {
      sei.picture_md5[c] = ovt::decode::plane_md5(views[c]);
    }
    verify::FrameResult good;
    verify::check_picture_hash(a.input(), sei, good);
    sei.picture_md5[0][5] ^= 0x80U;
    verify::FrameResult bad;
    verify::check_picture_hash(a.input(), sei, bad);
    verify::ReportBuilder rb("hash_sei", "de265", "", 0);
    rb.add_frame(good);
    rb.add_frame(bad);
    rb.add_diagnostic(verify::Diag{ovt::fb::Severity::Warning, "VER-0004", "stream-level note", ""});
    CHECK_FALSE(rb.all_passed());
    CHECK(rb.frames_ok() == 1);
    CHECK(rb.frames_failed() == 1);
    const std::vector<uint8_t> buf = rb.finish();
    const ovt::fb::VerifyReport& report = report_of(buf);
    CHECK(sv(at(report.checks(), 0).status()) == "fail");
    CHECK(sv(at(report.checks(), 0).detail()) == "1 of 2 frames differ");
    CHECK(sv(at(report.checks(), 2).status()) == "skipped");
    CHECK(sv(at(report.frames(), 1).declared_hash()) != sv(at(report.frames(), 1).computed_hash()));
    CHECK(sv(at(report.frames(), 0).declared_hash()) == sv(at(report.frames(), 0).computed_hash()));
    REQUIRE(count(report.diagnostics()) == 1);
    CHECK(sv(at(report.diagnostics(), 0).message()) == "stream-level note");
    CHECK(at(report.diagnostics(), 0).severity() == ovt::fb::Severity::Warning);
    // An explicit override wins over the derived status.
    verify::ReportBuilder rb2("hash_sei", "de265", "", 0);
    rb2.add_frame(bad);
    rb2.set_check("hash", verify::CheckStatus::Skipped, "manual");
    rb2.set_check("levels", verify::CheckStatus::Pass);
    CHECK(rb2.all_passed());
    const std::vector<uint8_t> buf2 = rb2.finish();
    const ovt::fb::VerifyReport& r2 = report_of(buf2);
    CHECK(sv(at(r2.checks(), 0).detail()) == "manual");
    CHECK(sv(at(r2.checks(), 1).status()) == "pass");
    CHECK_THROWS_AS(rb2.set_check("bogus", verify::CheckStatus::Pass), std::invalid_argument);
  }
}

TEST_CASE("verify_mode: an invalid FrameAnalysis buffer is rejected", "[fast][unit][analysis][verify]") {
  const Side a = make(Spec{});
  const std::vector<uint8_t> junk = {1, 2, 3, 4, 5, 6, 7, 8};
  const verify::FrameInput bad{junk, {}, "x"};
  CHECK_THROWS_AS(verify::compare_frame(a.input(), bad, verify::Options{}), std::invalid_argument);
  CHECK_THROWS_AS(verify::compare_frame(bad, a.input(), verify::Options{}), std::invalid_argument);
  const verify::FrameInput empty{{}, {}, ""};
  CHECK_THROWS_AS(verify::compare_frame(empty, a.input(), verify::Options{}), std::invalid_argument);
  std::vector<uint8_t> shifted(1, 0);
  shifted.insert(shifted.end(), a.fb.begin(), a.fb.end());
  const verify::FrameInput misaligned{std::span<const uint8_t>(shifted).subspan(1), {}, ""};
  CHECK_THROWS_AS(verify::compare_frame(misaligned, a.input(), verify::Options{}), std::invalid_argument);
  ovt::syntax::h265::DecodedPictureHash sei;
  verify::FrameResult r;
  CHECK_THROWS_AS(verify::check_picture_hash(bad, sei, r), std::invalid_argument);
  // A plugin without a lookup compares grids and trees only.
  const verify::FrameInput no_lookup{a.fb, {}, ""};
  const verify::FrameResult r2 = verify::compare_frame(no_lookup, a.input(), verify::Options{});
  CHECK(r2.ok);
  CHECK(r2.planes_compared_mask == 0);
}
