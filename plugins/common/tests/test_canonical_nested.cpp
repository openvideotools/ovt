// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// #1809: ovt::plugin_support::finish_canonical() returns the bytes ovt::model::canonicalize() returns (chapter 06
// §6.9 V-032), for the nested tables the in-tree plugins write, built the way a plugin builds them: a Builder fed
// in declaration order, children created in argument order, ForceDefaults on, empty optional vectors created.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "ovt/cxx/model/canonical.hpp"
#include "ovt/plugin_support/canonical_nested.hpp"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;
using Bytes = std::vector<std::uint8_t>;

Bytes canonical_of(const Bytes& raw, std::string_view table) {
  return ovt::model::canonicalize(std::span<const std::uint8_t>(raw), ovt::model::SchemaId::Model, table);
}

// The bytes a plugin's Builder sequence writes: Finish() as it is, nothing re-serialised.
template <class Table>
Bytes as_built(flatbuffers::FlatBufferBuilder& fbb, flatbuffers::Offset<Table> root) {
  fbb.Finish(root);
  const auto span = fbb.GetBufferSpan();
  return {span.begin(), span.end()};
}

flatbuffers::Offset<fb::AvcMb> avc_mb(flatbuffers::FlatBufferBuilder& fbb) {
  const std::vector<int8_t> ref0{0, 1, 0, 2};
  const std::vector<int16_t> mvd(16, 3);
  const std::vector<uint8_t> empty;
  // Children in argument order (the opposite of field-id order), an empty optional vector, defaults forced.
  const auto my = fbb.CreateVector(mvd);
  const auto mx = fbb.CreateVector(mvd);
  const auto r0 = fbb.CreateVector(ref0);
  const auto pf = fbb.CreateVector(empty);
  fb::AvcMbBuilder b(fbb);
  b.add_mb_addr(1234);
  b.add_mb_type_raw(255);  // the default, stored by ForceDefaults
  b.add_mb_type(static_cast<fb::AvcMbType>(1));
  b.add_QPY(26);
  b.add_coded_block_pattern(15);
  b.add_ref_idx_l0(r0);
  b.add_mvd_l0_x(mx);
  b.add_mvd_l0_y(my);
  b.add_pred_flag(pf);
  b.add_slice_index(1);
  return b.Finish();
}

}  // namespace

TEST_CASE("finish_canonical: an AvcMb built the plugin's way becomes canonical", "[plugins][fast]") {
  flatbuffers::FlatBufferBuilder fbb(256);
  fbb.ForceDefaults(true);
  const Bytes raw = as_built(fbb, avc_mb(fbb));
  const Bytes canonical = canonical_of(raw, "ovt.fb.AvcMb");
  REQUIRE(raw != canonical);  // the sequence above is not canonical (stored default, empty vector, child order)
  fbb.Clear();
  fbb.ForceDefaults(true);
  const Bytes fixed = ovt::plugin_support::finish_canonical(fbb, avc_mb(fbb));
  CHECK(fixed == canonical);
  CHECK(fixed == canonical_of(fixed, "ovt.fb.AvcMb"));
  // The content survives.
  const auto* mb = flatbuffers::GetRoot<fb::AvcMb>(fixed.data());
  CHECK(mb->mb_addr() == 1234);
  CHECK(mb->QPY() == 26);
  REQUIRE(mb->mvd_l0_x() != nullptr);
  CHECK(mb->mvd_l0_x()->size() == 16);
  CHECK(mb->pred_flag() == nullptr);  // the empty optional vector is left out
}

TEST_CASE("finish_canonical: HEVC tables with vectors and conditional fields", "[plugins][fast]") {
  flatbuffers::FlatBufferBuilder fbb(256);
  SECTION("HevcCu") {
    const auto mode_c = fbb.CreateVector(std::vector<uint8_t>{4});
    fb::HevcCuBuilder b(fbb);
    b.add_CtDepth(1);
    b.add_log2CbSize(4);
    b.add_cu_transquant_bypass_flag(0);
    b.add_CuPredMode(fb::HevcPredMode::MODE_INTRA);
    b.add_part_mode(static_cast<fb::HevcPartMode>(0));
    b.add_pcm_flag(0);
    b.add_QpY(30);
    b.add_QpY_prime(30);
    b.add_IntraPredModeC(mode_c);
    const Bytes fixed = ovt::plugin_support::finish_canonical(fbb, b.Finish());
    CHECK(fixed == canonical_of(fixed, "ovt.fb.HevcCu"));
    CHECK(flatbuffers::GetRoot<fb::HevcCu>(fixed.data())->QpY() == 30);
  }
  SECTION("HevcFilterParams, per-slice vectors") {
    const auto disabled = fbb.CreateVector(std::vector<uint8_t>{0, 1});
    const auto beta = fbb.CreateVector(std::vector<int8_t>{-2, 3});
    const auto tc = fbb.CreateVector(std::vector<int8_t>{1, 0});
    fb::HevcFilterParamsBuilder p(fbb);
    p.add_slice_deblocking_filter_disabled_flag(disabled);
    p.add_slice_beta_offset_div2(beta);
    p.add_slice_tc_offset_div2(tc);
    const Bytes fixed = ovt::plugin_support::finish_canonical(fbb, p.Finish());
    CHECK(fixed == canonical_of(fixed, "ovt.fb.HevcFilterParams"));
  }
}

TEST_CASE("finish_canonical: AV1 tables with nested tables and a nested palette", "[plugins][fast]") {
  flatbuffers::FlatBufferBuilder fbb(512);
  SECTION("Av1Palette through CreateDirect with empty chroma vectors") {
    const std::vector<uint16_t> y{10, 20, 30};
    const std::vector<uint16_t> none;
    const Bytes raw = as_built(fbb, fb::CreateAv1PaletteDirect(fbb, &y, &none, &none));
    const Bytes canonical = canonical_of(raw, "ovt.fb.Av1Palette");
    CHECK(raw != canonical);  // CreateDirect writes the empty vectors
    fbb.Clear();
    CHECK(ovt::plugin_support::finish_canonical(fbb, fb::CreateAv1PaletteDirect(fbb, &y, &none, &none)) == canonical);
  }
  SECTION("Av1Block with a canonical nested palette") {
    const std::vector<uint16_t> y{10, 20};
    flatbuffers::FlatBufferBuilder pal(128);
    const Bytes palette =
        ovt::plugin_support::finish_canonical(pal, fb::CreateAv1PaletteDirect(pal, &y, nullptr, nullptr));
    const auto ref_frame = fbb.CreateVector(std::vector<int8_t>{0, -1});
    const auto palette_v = fbb.CreateVector(palette);
    fb::Av1BlockBuilder b(fbb);
    b.add_MiRow(8);
    b.add_MiCol(16);
    b.add_bsize(static_cast<fb::Av1BlockSize>(3));
    b.add_skip(0);
    b.add_PaletteSizeY(2);
    b.add_RefFrame(ref_frame);
    b.add_palette(palette_v);
    const Bytes fixed = ovt::plugin_support::finish_canonical(fbb, b.Finish());
    CHECK(fixed == canonical_of(fixed, "ovt.fb.Av1Block"));
  }
  SECTION("Av1FilterParams with a vector of tables and a nested table") {
    const std::vector<int32_t> params{1, 2, 3, 4, 5, 6};
    std::vector<flatbuffers::Offset<fb::Av1GmParams>> gm;
    gm.push_back(
        fb::CreateAv1GmParamsDirect(fbb, static_cast<fb::Av1RefFrame>(1), static_cast<fb::Av1GmType>(2), &params));
    const auto gm_v = fbb.CreateVector(gm);
    const auto lf = fbb.CreateVector(std::vector<uint8_t>{3, 3, 0, 0});
    fb::Av1FilterParamsBuilder p(fbb);
    p.add_enable_cdef(1);
    p.add_FrameWidth(64);
    p.add_UpscaledWidth(64);
    p.add_base_q_idx(100);
    p.add_loop_filter_level(lf);
    p.add_gm(gm_v);
    const Bytes fixed = ovt::plugin_support::finish_canonical(fbb, p.Finish());
    CHECK(fixed == canonical_of(fixed, "ovt.fb.Av1FilterParams"));
    REQUIRE(flatbuffers::GetRoot<fb::Av1FilterParams>(fixed.data())->gm() != nullptr);
    CHECK(flatbuffers::GetRoot<fb::Av1FilterParams>(fixed.data())->gm()->size() == 1);
  }
}
