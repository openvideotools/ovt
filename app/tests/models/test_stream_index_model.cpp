// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the StreamIndex adapter for SelectionModel, the FrameTable and StreamIndexModel (WI-1.455a; chapter 11
// §11.3.1, §11.4.1). Acceptance test 2 of the WI names `syn_h264_gop60_1080p`, which the oracle image produces; until
// the fixture's index is available to the GUI tests, SPEC-ASSUMPTION(#240) the range-statistics test below builds an
// equivalent 60-frame-GOP index in memory (frame sizes, pts in the track time base) and checks the status line
// against an independent computation, exact to one tick.

#include <flatbuffers/flatbuffers.h>

#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "models/frame_table.h"
#include "models/selection_model.h"
#include "models/stream_index_adapter.h"
#include "models/stream_index_model.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"
#include "synthetic_index.h"

using namespace ovt::app;           // NOLINT(google-build-using-namespace): test file
using namespace ovt::app::testing;  // NOLINT(google-build-using-namespace): test file

TEST_CASE("StreamIndexHandle verifies the bytes", "[fast][gui][timeline][adapter]") {
  CHECK(StreamIndexHandle::adopt({}) == nullptr);
  CHECK(StreamIndexHandle::adopt(std::vector<std::uint8_t>(64, 0xFF)) == nullptr);
  std::vector<std::uint8_t> truncated = build_index(gop60(4, 1), 1, 60);
  truncated.resize(truncated.size() / 2);
  CHECK(StreamIndexHandle::adopt(truncated) == nullptr);
  CHECK(StreamIndexHandle::adopt(build_index(gop60(4, 1), 1, 60)) != nullptr);
}

// #1605: a long file's index has more tables than the FlatBuffers default verifier allows (1 000 000; every unit keeps
// its parsed header). Studio refused a 10-minute 1080p HEVC file with "the StreamIndex does not verify".
TEST_CASE("StreamIndexHandle opens an index of more than a million tables", "[fast][gui][timeline][adapter]") {
  flatbuffers::FlatBufferBuilder fbb;
  const auto name = fbb.CreateSharedString("entry_point_offset_minus1");
  std::vector<flatbuffers::Offset<ovt::fb::Unit>> units;
  std::vector<flatbuffers::Offset<ovt::fb::SyntaxNode>> kids(59);
  for (std::uint32_t u = 0; u < 20'000; ++u) {  // 20 000 units x 61 tables
    for (auto& kid : kids) {
      ovt::fb::SyntaxNodeBuilder node(fbb);
      node.add_name(name);
      kid = node.Finish();
    }
    const auto kids_vec = fbb.CreateVector(kids);
    ovt::fb::SyntaxNodeBuilder root(fbb);
    root.add_name(name);
    root.add_children(kids_vec);
    const auto header = root.Finish();
    ovt::fb::UnitBuilder unit(fbb);
    unit.add_index(u);
    unit.add_header(header);
    units.push_back(unit.Finish());
  }
  const auto units_vec = fbb.CreateVector(units);
  ovt::fb::StreamIndexBuilder idx(fbb);
  idx.add_codec(ovt::fb::Codec::H265);
  idx.add_schema_version(1);
  idx.add_units(units_vec);
  fbb.Finish(idx.Finish());
  const auto bytes = fbb.GetBufferSpan();
  const auto handle = StreamIndexHandle::adopt({bytes.begin(), bytes.end()});
  REQUIRE(handle != nullptr);
  CHECK(handle->index().units()->size() == 20'000);
}

TEST_CASE("the adapter answers the five SelectionIndex lookups from a StreamIndex", "[fast][gui][timeline][adapter]") {
  // Decode order I P B B with display order I B B P: pts 0, 3, 1, 2.
  const std::vector<SyntheticFrame> frames{
      {0, 5000, 20, true, 0}, {3, 800, 26, false, 0}, {1, 300, 30, false, 1}, {2, 310, 30, false, 1}};
  const SelectionIndex* index = nullptr;
  std::unique_ptr<StreamIndexAdapter> adapter;
  {
    auto handle = StreamIndexHandle::adopt(build_index(frames, 1, 30, /*with_samples=*/true));
    REQUIRE(handle != nullptr);
    adapter = std::make_unique<StreamIndexAdapter>(handle);
  }  // the adapter keeps the bytes alive on its own
  index = adapter.get();

  SECTION("unit") {
    const auto u = must(index->unit(1));  // slice of frame 0
    CHECK(u.file_span.offset == 100 + 4 + 2 + 4);
    CHECK(u.frame == FrameId{0, 0});
    CHECK(u.sample_index == 0);
    REQUIRE(u.epb_positions.size() == 2);
    CHECK(u.epb_positions[0] == 3);
    CHECK(u.epb_positions[1] == 9);
    const auto aud = must(index->unit(0));
    CHECK(aud.frame.decode_index == -1);
    CHECK(aud.epb_positions.empty());
    CHECK_FALSE(index->unit(-1).has_value());
    CHECK_FALSE(index->unit(8).has_value());
  }
  SECTION("resolve_frame fills both indices from either") {
    CHECK(index->resolve_frame(FrameId{1, -1}) == std::optional<FrameId>(FrameId{1, 3}));
    CHECK(index->resolve_frame(FrameId{-1, 1}) ==
          std::optional<FrameId>(FrameId{2, 1}));  // display slot 1 = pts 1 = frame 2
    CHECK(index->resolve_frame(FrameId{3, 99}) == std::optional<FrameId>(FrameId{3, 2}));
    CHECK_FALSE(index->resolve_frame(FrameId{4, -1}).has_value());
    CHECK_FALSE(index->resolve_frame(FrameId{-1, 4}).has_value());
    CHECK_FALSE(index->resolve_frame(FrameId{-1, -1}).has_value());
  }
  SECTION("first_vcl_unit skips the access unit delimiter") {
    CHECK(index->first_vcl_unit(FrameId{0, -1}) == 1);
    CHECK(index->first_vcl_unit(FrameId{-1, 3}) == 3);  // display slot 3 = frame 1
    CHECK(index->first_vcl_unit(FrameId{9, -1}) == -1);
  }
  SECTION("sample span is the union of its units including prefixes") {
    const auto s = must(index->sample(2));
    CHECK(s.frame == FrameId{2, 1});
    CHECK(s.first_unit == 4);
    CHECK(s.span.offset == must(index->unit(4)).file_span.offset - 4);
    CHECK(s.span.offset + s.span.length ==
          must(index->unit(5)).file_span.offset + must(index->unit(5)).file_span.length);
    CHECK_FALSE(index->sample(4).has_value());
    CHECK_FALSE(index->sample(-1).has_value());
  }
  SECTION("unit_at_byte finds the unit whose prefix or payload contains the offset") {
    const auto u = must(index->unit(3));
    CHECK(index->unit_at_byte(u.file_span.offset) == 3);
    CHECK(index->unit_at_byte(u.file_span.offset - 4) == 3);  // start code
    CHECK(index->unit_at_byte(u.file_span.offset + u.file_span.length - 1) == 3);
    CHECK(index->unit_at_byte(u.file_span.offset + u.file_span.length) == 4);  // next unit's start code
    CHECK(index->unit_at_byte(99) == -1);
    CHECK(index->unit_at_byte(1U << 30U) == -1);
  }
}

TEST_CASE("SelectionModel derives from a StreamIndex through the adapter", "[fast][gui][timeline][adapter]") {
  ovt::app::testing::qt_app();
  const std::vector<SyntheticFrame> frames{{0, 5000, 20, true, 0}, {1, 800, 26, false, 0}};
  StreamIndexModel model;
  model.setIndex(StreamIndexHandle::adopt(build_index(frames, 1, 30)));
  SelectionModel selection;
  selection.setIndex(model.selectionIndex());
  selection.setFrame(FrameId{1, -1}, QStringLiteral("test"));
  CHECK(selection.frame_display_index() == 1);
  CHECK(selection.unit_index() == 3);  // first VCL unit of frame 1
  CHECK(selection.byte_offset() == static_cast<qlonglong>(must(model.selectionIndex()->unit(3)).file_span.offset));
}

TEST_CASE("range statistics: bitrate is Σbytes×8 / Δpts from the time base, exact to one tick",
          "[fast][gui][timeline][stats]") {
  // 90 kHz track, 60 fps: 1500 ticks per frame. The drag covers frames 120–240.
  const auto frames = gop60(300, 1500);
  const FrameTable table{StreamIndexHandle::adopt(build_index(frames, 1, 90000))->index()};
  const auto stats = must(table.range_stats(120, 240));
  CHECK(stats.frames == 121);
  std::uint64_t bytes = 0;
  double qp = 0;
  for (std::size_t i = 120; i <= 240; ++i) {
    bytes += frames[i].bytes;
    qp += frames[i].qp;
  }
  CHECK(stats.bytes == bytes);
  CHECK(stats.ticks == std::int64_t{121} * 1500);  // (pts[240] − pts[120]) + one frame duration
  CHECK(stats.seconds == 121.0 * 1500.0 / 90000.0);
  CHECK(stats.bits_per_second == static_cast<double>(bytes) * 8.0 / stats.seconds);
  CHECK(stats.mean_qp == qp / 121.0);
  // Reversed bounds and out-of-range positions are normalised.
  CHECK(must(table.range_stats(240, 120)).bytes == bytes);
  CHECK(must(table.range_stats(299, 1000)).frames == 1);

  // The last frame of the stream takes the previous frame distance as its duration.
  CHECK(must(table.range_stats(299, 299)).ticks == 1500);
}

TEST_CASE("display order re-sorts the bars and keeps the selection on the same frame", "[fast][gui][timeline][order]") {
  // Decode order I P B B: pts 0 3 1 2.
  const std::vector<SyntheticFrame> frames{
      {0, 500, 20, true, 0}, {3, 80, 26, false, 0}, {1, 30, 30, false, 1}, {2, 31, 30, false, 1}};
  FrameTable table{StreamIndexHandle::adopt(build_index(frames, 1, 30))->index()};
  CHECK(table.order() == FrameOrder::Decode);
  CHECK(table.decode_index_at(1) == 1);
  const auto bits = [&](FrameOrder o) {
    table.set_order(o);
    return std::vector<double>(table.aggregator({Series::Bits, {}, 0}).values().begin(),
                               table.aggregator({Series::Bits, {}, 0}).values().end());
  };
  CHECK(bits(FrameOrder::Decode) == std::vector<double>{4000, 640, 240, 248});
  CHECK(bits(FrameOrder::Display) == std::vector<double>{4000, 240, 248, 640});

  // The frame at decode position 1 (the P frame) is at display position 3.
  table.set_order(FrameOrder::Decode);
  CHECK(table.set_order(FrameOrder::Display, 1) == std::optional<std::size_t>(3));
  CHECK(table.decode_index_at(3) == 1);
  CHECK(table.position_of(1) == std::optional<std::size_t>(3));
  CHECK(table.rap_positions() == std::vector<std::size_t>{0});
  // Range statistics are by frames of the positions in the current order: display 1..2 are the two B frames.
  CHECK(must(table.range_stats(1, 2)).bytes == 61);
}

TEST_CASE("series: qp, temporal id, bits and metrics with gaps", "[fast][gui][timeline][series]") {
  const std::vector<SyntheticFrame> frames{{0, 500, 20, true, 0}, {1, 80, 26, false, 2}, {2, 30, 30, false, 1}};
  FrameTable table{StreamIndexHandle::adopt(build_index(frames, 1, 30))->index()};
  CHECK(table.aggregator({Series::Qp, {}, 0}).max(0, 3) == 30.0);
  CHECK(table.aggregator({Series::TemporalId, {}, 0}).max(0, 3) == 2.0);
  CHECK(std::isnan(table.aggregator({Series::Metric, "psnr", 0}).max(0, 3)));  // never supplied
  table.set_metric("psnr", 0, {40.0, std::nan(""), 38.0});
  const auto& psnr = table.aggregator({Series::Metric, "psnr", 0});
  CHECK(psnr.max(0, 3) == 40.0);
  CHECK(psnr.mean(0, 3) == 39.0);
  CHECK(std::isnan(psnr.max(1, 2)));
  CHECK(std::isnan(table.aggregator({Series::Metric, "psnr", 1}).max(0, 3)));  // another plane
}

TEST_CASE("StreamIndexModel: range selection, order toggle and signals", "[fast][gui][timeline][model]") {
  ovt::app::testing::qt_app();
  const std::vector<SyntheticFrame> frames{
      {0, 500, 20, true, 0}, {3, 80, 26, false, 0}, {1, 30, 30, false, 1}, {2, 31, 30, false, 1}};
  StreamIndexModel model;
  CHECK(model.frame_count() == 0);
  CHECK(model.selectionIndex() == nullptr);
  model.setRange(0, 1);  // no index: ignored
  CHECK_FALSE(model.has_range());

  const QSignalSpy index_spy(&model, &StreamIndexModel::indexChanged);
  QSignalSpy range_spy(&model, &StreamIndexModel::rangeChanged);
  const QSignalSpy order_spy(&model, &StreamIndexModel::orderChanged);
  model.setIndex(StreamIndexHandle::adopt(build_index(frames, 1, 30)));
  CHECK(index_spy.count() == 1);
  CHECK(model.frame_count() == 4);

  model.setRange(3, 1);  // reversed
  REQUIRE(range_spy.count() == 1);
  CHECK(range_spy.at(0).at(0).toInt() == 1);
  CHECK(range_spy.at(0).at(1).toInt() == 3);
  model.setRange(1, 3);  // same range: no signal
  CHECK(range_spy.count() == 1);
  CHECK(model.range_stats_map().value(QStringLiteral("frames")).toInt() == 3);
  CHECK(model.range_stats_map().value(QStringLiteral("bytes")).toInt() == 141);

  // Decode positions 1..3 are frames P, B, B; in display order the P frame is last, so the range keeps the same first
  // and last frames (P and the second B): display positions 2..3.
  model.set_display_order(true);
  CHECK(order_spy.count() == 1);
  CHECK(model.display_order());
  CHECK(model.range_first() == 2);
  CHECK(model.range_last() == 3);

  model.setRange(100, 100);  // clamped
  CHECK(model.range_first() == 3);
  model.clearRange();
  CHECK_FALSE(model.has_range());
  CHECK(model.range_stats_map().isEmpty());
  CHECK(range_spy.back().at(0).toInt() == -1);

  model.setIndex(nullptr);
  CHECK(model.frame_count() == 0);
}

TEST_CASE("declared references and the display index come from the index", "[fast][gui][timeline][refs]") {
  // Decode order I P B B with pts 0 3 1 2; the synthetic index makes every inter frame refer to the frame before it.
  const std::vector<SyntheticFrame> frames{
      {0, 500, 20, true, 0}, {3, 80, 26, false, 0}, {1, 30, 30, false, 1}, {2, 31, 30, false, 1}};
  const FrameTable table{StreamIndexHandle::adopt(build_index(frames, 1, 30))->index()};
  CHECK(table.declared_refs(0).empty());
  REQUIRE(table.declared_refs(2).size() == 1);
  CHECK(table.declared_refs(2)[0] == 1);
  CHECK(table.declared_refs(3)[0] == 2);
  CHECK(table.declared_refs(-1).empty());
  CHECK(table.declared_refs(4).empty());
  CHECK(table.display_index_of(1) == 3);
  CHECK(table.display_index_of(9) == -1);
}

// WI-1.474: the status bar's frame summary, "#<display> disp / #<decode> dec · <type> · <bytes> B · QP · T · POC".
TEST_CASE("StreamIndexModel: frameSummary reads display and decode index, type, size, QP, tid and POC",
          "[fast][gui][timeline][model]") {
  ovt::app::testing::qt_app();
  const std::vector<SyntheticFrame> frames{
      {0, 48211, 27, true, 2}, {3, 80, 26, false, 0}, {1, 30, 30, false, 1}, {2, 31, 30, false, 1}};
  StreamIndexModel model;
  CHECK(model.frameSummary(0).isEmpty());  // no index
  model.setIndex(StreamIndexHandle::adopt(build_index(frames, 1, 30)));
  CHECK(model.frameSummary(0) ==
        QStringLiteral("#0 disp / #0 dec · I · 48,211 B · QP 27 · T2 · POC %1").arg(model.frames().poc(0)));
  // Decode order 1 has the last pts: it shows fourth.
  CHECK(model.frameSummary(1) ==
        QStringLiteral("#3 disp / #1 dec · P · 80 B · QP 26 · T0 · POC %1").arg(model.frames().poc(1)));
  CHECK(model.frameSummary(-1).isEmpty());
  CHECK(model.frameSummary(4).isEmpty());
}

// WI-A.461: the Android player's Info sheet reads one frame's row through frameDetails().
TEST_CASE("frameDetails gives one frame's row for the Info sheet", "[fast][gui][timeline]") {
  ovt::app::testing::qt_app();
  const std::vector<SyntheticFrame> frames{{0, 5000, 20, true, 0}, {1, 800, 26, false, 1}};
  StreamIndexModel model;
  CHECK(model.frameDetails(0).isEmpty());  // no index yet
  model.setIndex(StreamIndexHandle::adopt(build_index(frames, 1, 30)));
  const QVariantMap first = model.frameDetails(0);
  CHECK(first.value(QStringLiteral("type")).toString() == QStringLiteral("I"));
  CHECK(first.value(QStringLiteral("sizeBytes")).toULongLong() == 5000);
  CHECK(first.value(QStringLiteral("qp")).toInt() == 20);
  CHECK(first.value(QStringLiteral("key")).toBool());
  const QVariantMap second = model.frameDetails(1);
  CHECK(second.value(QStringLiteral("type")).toString() == QStringLiteral("P"));
  CHECK(second.value(QStringLiteral("decode")).toInt() == 1);
  CHECK(second.value(QStringLiteral("display")).toInt() == 1);
  CHECK(second.value(QStringLiteral("qp")).toInt() == 26);
  CHECK(second.value(QStringLiteral("temporalId")).toInt() == 1);
  CHECK(second.value(QStringLiteral("pts")).toLongLong() == 1);
  CHECK_FALSE(second.value(QStringLiteral("key")).toBool());
  CHECK(model.frameDetails(2).isEmpty());
  CHECK(model.frameDetails(-1).isEmpty());
}
