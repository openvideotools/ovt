// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-0.086: the §6.9 validator on the WI-0.093 golden fixtures. Acceptance test 1 (the fixtures are valid),
// 2 (each mutated fixture makes exactly its rule fire, table in mutate.hpp), 3 (truncated buffers report V-001
// and never crash; run under linux-x64-asan-ubsan in CI), plus the rule table, the per-rule cap, the
// partial-record downgrade and the size-prefixed form.

#include "ovt/cxx/model/validator.hpp"

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "mutate.hpp"
#include "ovt_model_generated.h"
#include "test_support/as_delivered.h"

namespace {

using ovt::model::Violation;
using ovt::test::Bytes;
using ovt::test::Fixture;
namespace fb = ovt::fb;

Bytes read_fixture(Fixture fixture) {
  const auto name = ovt::test::kFixtureFiles.at(static_cast<std::size_t>(fixture));
  std::ifstream in(std::filesystem::path(OVT_GOLDEN_DIR) / name, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::array<std::uint8_t, 32> fixture_hash() {
  std::array<std::uint8_t, 32> hash{};
  const auto hex = ovt::test::kFixtureSourceHash;
  const auto nibble = [](char ch) { return static_cast<std::uint8_t>(ch <= '9' ? ch - '0' : ch - 'a' + 10); };
  for (std::size_t i = 0; i < hash.size(); ++i) {
    hash.at(i) = static_cast<std::uint8_t>((nibble(hex[2 * i]) << 4U) | nibble(hex[(2 * i) + 1]));
  }
  return hash;
}

std::vector<Violation> validate(const Bytes& buffer) {
  return ovt::model::validate_frame_analysis(buffer, fixture_hash());
}

std::set<std::string> rule_ids(const std::vector<Violation>& violations) {
  std::set<std::string> ids;
  for (const auto& v : violations) {
    ids.insert(v.rule);
  }
  return ids;
}

std::string describe(const std::vector<Violation>& violations) {
  std::string out;
  for (const auto& v : violations) {
    out += v.rule + " " + v.path + ": " + v.message + "\n";
  }
  return out;
}

constexpr std::array<Fixture, 3> kAllFixtures{Fixture::Hevc16, Fixture::H264_32, Fixture::Av1_64};

}  // namespace

TEST_CASE("validator AT1: the golden fixtures have no violations", "[model][validator][fast]") {
  for (const auto fixture : kAllFixtures) {
    INFO(ovt::test::kFixtureFiles.at(static_cast<std::size_t>(fixture)));
    const auto violations = validate(read_fixture(fixture));
    INFO(describe(violations));
    CHECK(violations.empty());
    CHECK(ovt::model::validate_frame_analysis(read_fixture(fixture)).empty());  // no hash known
  }
}

TEST_CASE("validator AT2: each mutated fixture makes exactly its rule fire", "[model][validator][fast]") {
  for (const auto& row : ovt::test::rule_mutations()) {
    INFO(std::string(row.rule) + ": " + std::string(row.what));
    const auto violations = validate(ovt::test::mutate(read_fixture(row.fixture), row.mutate));
    INFO(describe(violations));
    CHECK(rule_ids(violations) == std::set<std::string>{std::string(row.rule)});
  }
}

TEST_CASE("validator AT3: truncated and corrupted buffers report V-001 and never crash", "[model][validator][fast]") {
  for (const auto fixture : kAllFixtures) {
    const Bytes full = read_fixture(fixture);
    for (std::size_t len = 0; len < full.size(); len += (len < 64 ? 1 : 7)) {
      const std::span<const std::uint8_t> truncated(full.data(), len);
      const auto violations = ovt::model::validate_frame_analysis(truncated, fixture_hash());
      INFO("length " << len << "\n" << describe(violations));
      REQUIRE(violations.size() == 1);
      CHECK(violations[0].rule == "V-001");
      CHECK(violations[0].severity == fb::Severity::Error);
    }
    // Single-byte corruption: any result is acceptable as long as nothing crashes (ASan/UBSan in CI).
    for (std::size_t pos = 0; pos < full.size(); ++pos) {
      Bytes corrupt = full;
      corrupt[pos] ^= 0xA5U;
      (void)ovt::model::validate_frame_analysis(corrupt, fixture_hash());
    }
  }
}

TEST_CASE("validator: the rule table lists V-001..V-032 in order", "[model][validator][fast]") {
  const auto rules = ovt::model::Validator::rules();
  REQUIRE(rules.size() == 32);
  for (std::size_t i = 0; i < rules.size(); ++i) {
    const std::string expected = std::string("V-0") + (i + 1 < 10 ? "0" : "") + std::to_string(i + 1);
    CHECK(rules[i].id == expected);
    CHECK_FALSE(rules[i].intent.empty());
  }
}

TEST_CASE("validator: violations beyond the per-rule cap are summarised", "[model][validator][fast]") {
  // Every one of the 256 AV1 cells points at the root: 256 V-010 violations, 64 listed plus one summary.
  const auto violations = validate(ovt::test::mutate(read_fixture(Fixture::Av1_64), [](fb::FrameAnalysisT& fa) {
    std::fill(fa.grid->block_id.begin(), fa.grid->block_id.end(), 0U);
  }));
  std::size_t v010 = 0;
  for (const auto& v : violations) {
    v010 += v.rule == "V-010" ? 1U : 0U;
  }
  CHECK(v010 == ovt::model::kMaxViolationsPerRule + 1);
  const auto summary =
      std::find_if(violations.rbegin(), violations.rend(), [](const Violation& v) { return v.rule == "V-010"; });
  REQUIRE(summary != violations.rend());
  CHECK(summary->message == "... and 192 more violations of this rule");
}

TEST_CASE("validator: a Fatal diagnostic downgrades the grid and tree rules to Warning", "[model][validator][fast]") {
  const auto violations = validate(ovt::test::mutate(read_fixture(Fixture::Hevc16), [](fb::FrameAnalysisT& fa) {
    auto fatal = std::make_unique<fb::DiagnosticT>();
    fatal->severity = fb::Severity::Fatal;
    fatal->code = "DEC-0001";
    fatal->message = "decoding stopped";
    fa.diagnostics.push_back(std::move(fatal));
    fa.grid->block_id[0] = 0;    // V-010: downgraded
    fa.grid->bits_x8.clear();    // (keeps V-020 quiet)
    fa.frame->timebase_den = 0;  // V-002: stays an Error
  }));
  INFO(describe(violations));
  REQUIRE(rule_ids(violations) == std::set<std::string>{"V-002", "V-010"});
  for (const auto& v : violations) {
    CHECK(v.severity == (v.rule == "V-010" ? fb::Severity::Warning : fb::Severity::Error));
  }
}

TEST_CASE("validator: size-prefixed buffers and the codec override", "[model][validator][fast]") {
  const Bytes plain = read_fixture(Fixture::Hevc16);
  fb::FrameAnalysisT native;
  fb::GetFrameAnalysis(plain.data())->UnPackTo(&native);
  flatbuffers::FlatBufferBuilder builder;
  fb::FinishSizePrefixedFrameAnalysisBuffer(builder, fb::FrameAnalysis::Pack(builder, &native));
  const Bytes prefixed(builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize());
  const auto prefixed_violations = validate(prefixed);  // V-032 compares the buffer without its prefix
  INFO(describe(prefixed_violations));
  CHECK(prefixed_violations.empty());

  // An HEVC tree checked as AV1 breaks the codec-dependent rules.
  const auto as_av1 = ovt::model::validate_frame_analysis(plain, fixture_hash(), fb::Codec::AV1);
  CHECK(rule_ids(as_av1).contains("V-008"));
}

namespace {

// UnPack @p bytes, apply @p edit, Pack again with ForceDefaults as given and the `OVTA` identifier.
Bytes repacked(const Bytes& bytes, bool force_defaults, const std::function<void(fb::FrameAnalysisT&)>& edit = {}) {
  fb::FrameAnalysisT native;
  fb::GetFrameAnalysis(bytes.data())->UnPackTo(&native);
  if (edit) {
    edit(native);
  }
  flatbuffers::FlatBufferBuilder builder;
  builder.ForceDefaults(force_defaults);
  fb::FinishFrameAnalysisBuffer(builder, fb::FrameAnalysis::Pack(builder, &native));
  return {builder.GetBufferPointer(), builder.GetBufferPointer() + builder.GetSize()};
}

}  // namespace

TEST_CASE("validator V-032: a stored default anywhere in the record reports exactly V-032",
          "[model][validator][fast]") {
  const Bytes plain = read_fixture(Fixture::Hevc16);
  REQUIRE(validate(plain).empty());  // the fixture is canonical (V-032 holds)
  REQUIRE(validate(repacked(plain, false)).empty());
  const Bytes forced = repacked(plain, true);
  REQUIRE(forced != plain);
  const auto violations = validate(forced);
  INFO(describe(violations));
  CHECK(rule_ids(violations) == std::set<std::string>{"V-032"});
  REQUIRE(violations.size() == 1);
  CHECK(violations.front().path.empty());
  CHECK(violations.front().message.find("canonicalize()") != std::string::npos);
}

TEST_CASE("validator V-032: a non-canonical nested ext buffer is attributed to its block", "[model][validator][fast]") {
  const Bytes plain = read_fixture(Fixture::Hevc16);
  // blocks[1] is the CTU; its HevcCtu ext re-packed with ForceDefaults is the same table in a non-canonical layout.
  const Bytes bad = repacked(plain, false, [](fb::FrameAnalysisT& fa) {
    auto& block = *fa.blocks.at(1);
    REQUIRE(block.ext_type == "HevcCtu");
    fb::HevcCtuT ctu;
    flatbuffers::GetRoot<fb::HevcCtu>(block.ext.data())->UnPackTo(&ctu);
    flatbuffers::FlatBufferBuilder b;
    b.ForceDefaults(true);
    b.Finish(fb::HevcCtu::Pack(b, &ctu));
    block.ext.assign(b.GetBufferPointer(), b.GetBufferPointer() + b.GetSize());
  });
  REQUIRE(bad != plain);
  const auto violations = validate(bad);
  INFO(describe(violations));
  CHECK(rule_ids(violations) == std::set<std::string>{"V-032"});
  REQUIRE(violations.size() == 1);
  CHECK(violations.front().path == "blocks[1].ext");
  CHECK(violations.front().message.find("nested HevcCtu buffer") != std::string::npos);
}

TEST_CASE("validator V-032: as_delivered() canonicalises the top level and keeps nested findings",
          "[model][validator][fast]") {
  // The plugin unit tests validate what the host would deliver (§7.5.3 A6): a canonical top level over the
  // plugin's own nested buffers. A record with a stored default at the top level passes after the step ...
  const Bytes plain = read_fixture(Fixture::Hevc16);
  CHECK(ovt::test::as_delivered(plain) == plain);  // canonical in, identical bytes out
  const Bytes forced = repacked(plain, true);
  REQUIRE(!validate(forced).empty());
  const Bytes delivered = ovt::test::as_delivered(forced);
  CHECK(delivered == plain);
  CHECK(validate(delivered).empty());
  // ... and one whose blocks[1].ext is non-canonical still reports V-032 there: the step never rebuilds a nested
  // buffer, so a plugin bug (#1809) stays visible.
  const Bytes bad_nested = repacked(plain, false, [](fb::FrameAnalysisT& fa) {
    auto& block = *fa.blocks.at(1);
    fb::HevcCtuT ctu;
    flatbuffers::GetRoot<fb::HevcCtu>(block.ext.data())->UnPackTo(&ctu);
    flatbuffers::FlatBufferBuilder b;
    b.ForceDefaults(true);
    b.Finish(fb::HevcCtu::Pack(b, &ctu));
    block.ext.assign(b.GetBufferPointer(), b.GetBufferPointer() + b.GetSize());
  });
  const auto violations = validate(ovt::test::as_delivered(bad_nested));
  INFO(describe(violations));
  CHECK(rule_ids(violations) == std::set<std::string>{"V-032"});
  REQUIRE(violations.size() == 1);
  CHECK(violations.front().path == "blocks[1].ext");
}

TEST_CASE("validator V-006 (#1824): blocks[0] may have an unaligned coded size", "[model][validator][fast]") {
  // A super-resolution AV1 frame can be 853 wide (syn_av1_tools_all): the root rect is the coded size (V-004) and
  // the rule exempts it from the multiple-of-4 requirement. 61 keeps the fixture's grid (ceil(61/4) = 16 cells);
  // the planes, sized for 64, are left out, and the tile shrinks with the picture (V-017). Every other block still
  // needs the alignment: AT2's V-006 row (a TU 6 wide) covers that.
  const Bytes plain = read_fixture(Fixture::Av1_64);
  const auto clean = validate(repacked(plain, false, [](fb::FrameAnalysisT& fa) {
    fa.frame->coded_size = std::make_unique<fb::Rect>(0, 0, 61, 64);
    fa.frame->crop = std::make_unique<fb::Rect>(0, 0, 61, 64);
    fa.blocks[0]->rect = std::make_unique<fb::Rect>(0, 0, 61, 64);
    fa.planes.clear();
    for (auto& p : fa.partitions) {
      if (p->kind == fb::PartitionKind::Tile) {
        p->rect = std::make_unique<fb::Rect>(0, 0, 61, 64);
      }
    }
  }));
  INFO(describe(clean));
  CHECK(clean.empty());
}

TEST_CASE("validator V-017 (#1840): a show_existing_frame record may name the hidden frame's units",
          "[model][validator][fast]") {
  // Chapter 07 §7.5.3 A0: such a record is the hidden frame's analysis re-identified, its tiles' bytes are in that
  // frame's units. The same unit_index in an ordinary record is a V-017 finding.
  const Bytes plain = read_fixture(Fixture::Av1_64);
  const auto set_unit = [](fb::FrameAnalysisT& fa, int32_t show_existing_of) {
    fa.frame->show_existing_of = show_existing_of;
    for (auto& p : fa.partitions) {
      p->unit_index = 9999;  // no frame of the fixture has it
    }
  };
  const auto ordinary = validate(repacked(plain, false, [&](fb::FrameAnalysisT& fa) { set_unit(fa, -1); }));
  INFO(describe(ordinary));
  REQUIRE_FALSE(ordinary.empty());
  for (const auto& v : ordinary) {
    CHECK(v.rule == "V-017");
    CHECK(v.message.find("is not one of frame.units") != std::string::npos);
  }
  const auto shown = validate(repacked(plain, false, [&](fb::FrameAnalysisT& fa) { set_unit(fa, 0); }));
  INFO(describe(shown));
  CHECK(shown.empty());
}

TEST_CASE("validator V-023 (#1965): a show_existing_frame record may carry the shown frame's blob ids",
          "[model][validator][fast]") {
  // Chapter 07 §7.5.3 A0: such a record is the shown frame's analysis re-identified, planes included, and its planes
  // stay resolvable under that frame's blob ids. The same blob ids in an ordinary record are a V-023 finding.
  const Bytes plain = read_fixture(Fixture::Av1_64);
  const auto reidentify = [](fb::FrameAnalysisT& fa, bool show_existing) {
    REQUIRE_FALSE(fa.planes.empty());  // the fixture has Reconstruction planes
    const int32_t d = fa.frame->id->decode_index();
    fa.frame->id = std::make_unique<fb::FrameId>(d + 1, fa.frame->id->display_index());
    fa.frame->show_existing_of = show_existing ? d : -1;
  };
  const auto v023 = [](const std::vector<Violation>& all) {
    std::vector<Violation> out;
    std::copy_if(all.begin(), all.end(), std::back_inserter(out), [](const Violation& v) { return v.rule == "V-023"; });
    return out;
  };
  const auto ordinary = v023(validate(repacked(plain, false, [&](fb::FrameAnalysisT& fa) { reidentify(fa, false); })));
  INFO(describe(ordinary));
  REQUIRE_FALSE(ordinary.empty());
  for (const auto& v : ordinary) {
    CHECK(v.message.find("decode-index differs from frame.id.decode_index") != std::string::npos);
  }
  const auto shown = v023(validate(repacked(plain, false, [&](fb::FrameAnalysisT& fa) { reidentify(fa, true); })));
  INFO(describe(shown));
  CHECK(shown.empty());
}

TEST_CASE("validator V-031: a consistent StreamIndex is clean, each mutation fires its rule",
          "[model][validator][fast]") {
  const auto clean = ovt::model::validate_stream_index(ovt::test::pack_index(ovt::test::tiny_stream_index()));
  INFO(describe(clean));
  CHECK(clean.empty());
  {
    // SPEC-ASSUMPTION(#733, #732): a frame is in its own dpb_after (chapter 7 §7.4.4).
    auto si = ovt::test::tiny_stream_index();
    si.frames[1]->dpb_after = {0, 1};
    const auto own = ovt::model::validate_stream_index(ovt::test::pack_index(si));
    INFO(describe(own));
    CHECK(own.empty());
    // An AV1 slot table has -1 for an empty slot and may repeat a frame; H.265 rejects the -1 (index_mutations()).
    si.codec = fb::Codec::AV1;
    si.frames[2]->dpb_after = {2, 2, -1, 0, -1, 1, 1, 2};
    const auto av1 = ovt::model::validate_stream_index(ovt::test::pack_index(si));
    INFO(describe(av1));
    CHECK(av1.empty());
  }
  for (const auto& row : ovt::test::index_mutations()) {
    INFO(std::string(row.rule) + ": " + std::string(row.what));
    auto si = ovt::test::tiny_stream_index();
    row.mutate(si);
    const auto violations = ovt::model::validate_stream_index(ovt::test::pack_index(si));
    INFO(describe(violations));
    CHECK(rule_ids(violations) == std::set<std::string>{std::string(row.rule)});
  }
  const Bytes full = ovt::test::pack_index(ovt::test::tiny_stream_index());
  for (std::size_t len = 0; len < full.size(); ++len) {
    const auto violations = ovt::model::validate_stream_index(std::span<const std::uint8_t>(full.data(), len));
    REQUIRE(violations.size() == 1);
    CHECK(violations[0].rule == "V-001");
  }
}
