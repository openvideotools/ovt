// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-0.082: core/schema/ovt_metrics.fbs compiles and matches chapter 06 §6.5.
//
// Step 2 / acceptance test 2: a MetricsReport with one MetricsResult (two FrameScores, one MapBlob, one
// PoolingResult) and one BdRateResult with Interpolator::Pchip finishes with "OVTR", passes
// VerifyMetricsReportBuffer and reads back unchanged; Interpolator::Akima == 2.
//
// WI-3.323 (#1394): FrameScore.ref_frame and MetricsResult.sequence round trip; a report written with the
// pre-#1394 schema (evolution/ovt_metrics_pre1394.fbs, namespace ovt.fb.pre1394) reads with both fields absent, and
// a pre-#1394 reader reads today's buffers.
//
// WI-3.321d (#1435): ScaleFilter.Area = 5 and BitDepthPolicy.Fixed = 4 are appended; a NormalizationConfig written by
// the pre-#1435 schema (the same frozen file) reads unchanged, and an older reader of a new buffer verifies it and
// sees the unknown value as a plain number.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "ovt_metrics_generated.h"
#include "ovt_metrics_pre1394_generated.h"

namespace {

constexpr std::string_view kMapBlobId = "3b7f0000000000000000000000000000000000000000000000000000000000e1/1/map-psnr/y";

flatbuffers::DetachedBuffer build_metrics_report() {
  flatbuffers::FlatBufferBuilder fbb;

  // MetricDescriptor
  const auto metric_id = fbb.CreateString("psnr");
  const auto display_name = fbb.CreateString("PSNR");
  const auto descriptor = ovt::fb::CreateMetricDescriptor(
      fbb, metric_id, display_name, ovt::fb::MetricKind::FullReference, ovt::fb::WorkingDomain::CodeValue,
      /*per_plane=*/true, /*higher_is_better=*/true, /*range_min=*/0.0, /*range_max=*/100.0,
      /*temporal_unit_frames=*/1);

  // Two FrameScores; the second references the MapBlob.
  const ovt::fb::FrameId frame0(0, 0);
  const ovt::fb::FrameId frame1(1, 2);
  const auto values0 = fbb.CreateVector(std::vector<double>{38.25, 41.5, 42.0});
  const auto values1 = fbb.CreateVector(std::vector<double>{36.125, 40.0, 40.75});
  const auto score_map_id = fbb.CreateString(kMapBlobId.data(), kMapBlobId.size());
  const std::vector<flatbuffers::Offset<ovt::fb::FrameScore>> frames{
      ovt::fb::CreateFrameScore(fbb, &frame0, values0),
      ovt::fb::CreateFrameScore(fbb, &frame1, values1, score_map_id, /*map_block_size=*/4),
  };
  const auto frames_vec = fbb.CreateVector(frames);

  // One MapBlob
  const auto blob_id = fbb.CreateString(kMapBlobId.data(), kMapBlobId.size());
  const auto blob_metric = fbb.CreateString("psnr");
  ovt::fb::MapBlobBuilder map(fbb);
  map.add_blob_id(blob_id);
  map.add_frame(&frame1);
  map.add_metric_id(blob_metric);
  map.add_plane(0);
  map.add_width(480);
  map.add_height(270);
  map.add_block_size(4);
  map.add_sample_type(ovt::fb::MapSampleType::F32);
  map.add_stride_bytes(1920);
  const std::vector<flatbuffers::Offset<ovt::fb::MapBlob>> maps{map.Finish()};
  const auto maps_vec = fbb.CreateVector(maps);

  // One PoolingResult
  const auto pooled = fbb.CreateVector(std::vector<double>{37.1875, 40.75, 41.375});
  ovt::fb::PoolingResultBuilder pooling(fbb);
  pooling.add_method(ovt::fb::PoolingMethod::Median);
  pooling.add_values(pooled);
  pooling.add_frames_used(2);
  const std::vector<flatbuffers::Offset<ovt::fb::PoolingResult>> poolings{pooling.Finish()};
  const auto pooling_vec = fbb.CreateVector(poolings);

  const auto engine = fbb.CreateString("ovt-kernels 1.0");
  ovt::fb::MetricsResultBuilder result(fbb);
  result.add_descriptor(descriptor);
  result.add_frames(frames_vec);
  result.add_engine(engine);
  result.add_maps(maps_vec);
  result.add_pooling(pooling_vec);
  result.add_schema_version(1);
  result.add_frames_total(2);
  result.add_frames_scored(2);
  const std::vector<flatbuffers::Offset<ovt::fb::MetricsResult>> results{result.Finish()};
  const auto results_vec = fbb.CreateVector(results);

  // One BdRateResult with Pchip (written explicitly although it is the schema default).
  const auto bd_metric = fbb.CreateString("psnr");
  ovt::fb::BdRateResultBuilder bd(fbb);
  bd.add_metric_id(bd_metric);
  bd.add_interpolator(ovt::fb::Interpolator::Pchip);
  bd.add_bd_rate_percent(-12.5);
  const std::vector<flatbuffers::Offset<ovt::fb::BdRateResult>> bd_rates{bd.Finish()};
  const auto bd_vec = fbb.CreateVector(bd_rates);

  ovt::fb::MetricsReportBuilder report(fbb);
  report.add_schema_version(1);
  report.add_results(results_vec);
  report.add_bd_rates(bd_vec);
  ovt::fb::FinishMetricsReportBuffer(fbb, report.Finish());
  return fbb.Release();
}

}  // namespace

TEST_CASE("test_metrics_schema: MetricsReport finishes as OVTR, verifies and reads back", "[schema][fast]") {
  CHECK(std::string_view(ovt::fb::MetricsReportIdentifier()) == "OVTR");
  CHECK(std::string_view(ovt::fb::MetricsReportExtension()) == "fm");

  const auto buf = build_metrics_report();
  CHECK(flatbuffers::BufferHasIdentifier(buf.data(), "OVTR"));
  CHECK(ovt::fb::MetricsReportBufferHasIdentifier(buf.data()));
  flatbuffers::Verifier verifier(buf.data(), buf.size());
  REQUIRE(ovt::fb::VerifyMetricsReportBuffer(verifier));
  // The root_type/file_identifier of the including file win over those of ovt_model.fbs (cf. WI-0.081 notes).
  flatbuffers::Verifier as_fa(buf.data(), buf.size());
  CHECK_FALSE(as_fa.VerifyBuffer<ovt::fb::FrameAnalysis>("OVTA"));

  const auto* report = ovt::fb::GetMetricsReport(buf.data());
  CHECK(report->schema_version() == 1U);
  CHECK(report->groups() == nullptr);  // absent vector = not requested

  REQUIRE(report->results() != nullptr);
  REQUIRE(report->results()->size() == 1);
  const auto* result = report->results()->Get(0);
  REQUIRE(result->descriptor() != nullptr);
  CHECK(result->descriptor()->id()->str() == "psnr");
  CHECK(result->descriptor()->kind() == ovt::fb::MetricKind::FullReference);
  CHECK(result->engine()->str() == "ovt-kernels 1.0");
  CHECK(result->frames_scored() == 2U);

  // Both FrameScore values.
  REQUIRE(result->frames() != nullptr);
  REQUIRE(result->frames()->size() == 2);
  const auto* score0 = result->frames()->Get(0);
  const auto* score1 = result->frames()->Get(1);
  CHECK(score0->frame()->decode_index() == 0);
  CHECK(score1->frame()->decode_index() == 1);
  CHECK(score1->frame()->display_index() == 2);
  REQUIRE(score0->values()->size() == 3);
  REQUIRE(score1->values()->size() == 3);
  // Values are dyadic fractions, so exact comparison is the round-trip check.
  CHECK(score0->values()->Get(0) == 38.25);
  CHECK(score0->values()->Get(1) == 41.5);
  CHECK(score0->values()->Get(2) == 42.0);
  CHECK(score1->values()->Get(0) == 36.125);
  CHECK(score1->values()->Get(1) == 40.0);
  CHECK(score1->values()->Get(2) == 40.75);
  CHECK(score0->map_blob_id() == nullptr);
  CHECK(score1->map_blob_id()->string_view() == kMapBlobId);
  CHECK(score1->map_block_size() == 4U);

  // The MapBlob id.
  REQUIRE(result->maps() != nullptr);
  REQUIRE(result->maps()->size() == 1);
  const auto* map = result->maps()->Get(0);
  CHECK(map->blob_id()->string_view() == kMapBlobId);
  CHECK(map->blob_id()->string_view() == score1->map_blob_id()->string_view());
  CHECK(map->frame()->decode_index() == 1);
  CHECK(map->metric_id()->str() == "psnr");
  CHECK(map->width() == 480U);
  CHECK(map->height() == 270U);
  CHECK(map->block_size() == 4U);
  CHECK(map->sample_type() == ovt::fb::MapSampleType::F32);

  // The PoolingResult.
  REQUIRE(result->pooling() != nullptr);
  REQUIRE(result->pooling()->size() == 1);
  const auto* pooling = result->pooling()->Get(0);
  CHECK(pooling->method() == ovt::fb::PoolingMethod::Median);
  CHECK(pooling->frames_used() == 2U);
  CHECK(pooling->scene_index() == -1);  // schema default
  REQUIRE(pooling->values()->size() == 3);
  CHECK(pooling->values()->Get(0) == 37.1875);

  // The BdRateResult.
  REQUIRE(report->bd_rates() != nullptr);
  REQUIRE(report->bd_rates()->size() == 1);
  const auto* bd = report->bd_rates()->Get(0);
  CHECK(bd->metric_id()->str() == "psnr");
  CHECK(bd->interpolator() == ovt::fb::Interpolator::Pchip);
  CHECK(bd->bd_rate_percent() == -12.5);
  CHECK(bd->plane() == 255U);     // schema default: combined
  CHECK(bd->log_base_bitrate());  // schema default
  CHECK(bd->anchor() == nullptr);
}

TEST_CASE("test_metrics_schema: enum numbering of §6.5", "[schema][fast]") {
  using ovt::fb::Interpolator;
  CHECK(static_cast<int>(Interpolator::Cubic) == 0);
  CHECK(static_cast<int>(Interpolator::Pchip) == 1);
  CHECK(static_cast<int>(Interpolator::Akima) == 2);

  using ovt::fb::PoolingMethod;
  CHECK(static_cast<int>(PoolingMethod::Mean) == 0);
  CHECK(static_cast<int>(PoolingMethod::LogMean) == 7);
  CHECK(static_cast<int>(PoolingMethod::PerScene) == 9);

  CHECK(static_cast<int>(ovt::fb::MapSampleType::F32) == 2);
  CHECK(static_cast<int>(ovt::fb::ScaleFilter::Point) == 4);
  CHECK(static_cast<int>(ovt::fb::ScaleFilter::Area) == 5);      // #1435, appended
  CHECK(static_cast<int>(ovt::fb::BitDepthPolicy::Fixed) == 4);  // #1435, appended
  CHECK(std::string_view(ovt::fb::EnumNameScaleFilter(ovt::fb::ScaleFilter::Area)) == "Area");
  CHECK(std::string_view(ovt::fb::EnumNameBitDepthPolicy(ovt::fb::BitDepthPolicy::Fixed)) == "Fixed");
  CHECK(static_cast<int>(ovt::fb::AlignmentMode::AutoHashSearch) == 3);
  CHECK(static_cast<int>(ovt::fb::BitDepthPolicy::KeepIfEqualElseError) == 3);
  CHECK(static_cast<int>(ovt::fb::MetricKind::Bitstream) == 3);
  CHECK(static_cast<int>(ovt::fb::WorkingDomain::ModelRGB) == 4);
}

namespace {

// A MetricsResult of a 3-frame display-order run with B-frames: distorted decode order 0,2,1 shows as display
// 0,1,2; pair k = (reference display k, distorted display k). The third pair repeats the distorted frame, as
// resample_to_reference does (§9.3.4), so `frame` repeats while `ref_frame` does not.
flatbuffers::DetachedBuffer build_report_with_sequence() {
  flatbuffers::FlatBufferBuilder fbb;
  const auto metric_id = fbb.CreateString("psnr");
  const auto descriptor = ovt::fb::CreateMetricDescriptor(fbb, metric_id);

  const ovt::fb::FrameId dist0(0, 0);
  const ovt::fb::FrameId dist1(2, 1);  // a B-frame: decoded third, shown second
  const ovt::fb::FrameId ref0(0, 0);
  const ovt::fb::FrameId ref1(1, 1);
  const ovt::fb::FrameId ref2(2, 2);
  const auto v0 = fbb.CreateVector(std::vector<double>{40.0});
  const auto v1 = fbb.CreateVector(std::vector<double>{38.5});
  const auto v2 = fbb.CreateVector(std::vector<double>{38.5});
  const std::vector<flatbuffers::Offset<ovt::fb::FrameScore>> frames{
      ovt::fb::CreateFrameScore(fbb, &dist0, v0, /*map_blob_id=*/0, /*map_block_size=*/0, &ref0),
      ovt::fb::CreateFrameScore(fbb, &dist1, v1, 0, 0, &ref1),
      ovt::fb::CreateFrameScore(fbb, &dist1, v2, 0, 0, &ref2),  // duplicated distorted frame
  };
  const auto frames_vec = fbb.CreateVector(frames);

  // The sequence-level score: APSNR, `frame` and `ref_frame` absent (§9.2.2 rule 3).
  const auto seq_values = fbb.CreateVector(std::vector<double>{39.125});
  const auto sequence = ovt::fb::CreateFrameScore(fbb, /*frame=*/nullptr, seq_values);

  ovt::fb::MetricsResultBuilder result(fbb);
  result.add_descriptor(descriptor);
  result.add_frames(frames_vec);
  result.add_schema_version(1);
  result.add_frames_total(3);
  result.add_frames_scored(3);
  result.add_sequence(sequence);
  const std::vector<flatbuffers::Offset<ovt::fb::MetricsResult>> results{result.Finish()};
  const auto results_vec = fbb.CreateVector(results);
  ovt::fb::MetricsReportBuilder report(fbb);
  report.add_schema_version(1);
  report.add_results(results_vec);
  ovt::fb::FinishMetricsReportBuffer(fbb, report.Finish());
  return fbb.Release();
}

// The same report as build_metrics_report()'s MetricsResult, written by the pre-#1394 schema: what a report on
// disk from before the two fields looks like.
flatbuffers::DetachedBuffer build_pre1394_report() {
  namespace pre = ovt::fb::pre1394;
  flatbuffers::FlatBufferBuilder fbb;
  const auto metric_id = fbb.CreateString("psnr");
  const auto descriptor = pre::CreateMetricDescriptor(fbb, metric_id, 0, pre::MetricKind::FullReference);
  const ovt::fb::FrameId frame0(0, 0);
  const ovt::fb::FrameId frame1(1, 2);
  const auto values0 = fbb.CreateVector(std::vector<double>{38.25, 41.5, 42.0});
  const auto values1 = fbb.CreateVector(std::vector<double>{36.125, 40.0, 40.75});
  const std::vector<flatbuffers::Offset<pre::FrameScore>> frames{
      pre::CreateFrameScore(fbb, &frame0, values0),
      pre::CreateFrameScore(fbb, &frame1, values1, 0, /*map_block_size=*/4),
  };
  const auto frames_vec = fbb.CreateVector(frames);
  const auto engine = fbb.CreateString("ovt-kernels 1.0");
  pre::MetricsResultBuilder result(fbb);
  result.add_descriptor(descriptor);
  result.add_frames(frames_vec);
  result.add_engine(engine);
  result.add_schema_version(1);
  result.add_frames_total(2);
  result.add_frames_scored(2);
  const std::vector<flatbuffers::Offset<pre::MetricsResult>> results{result.Finish()};
  const auto results_vec = fbb.CreateVector(results);
  pre::MetricsReportBuilder report(fbb);
  report.add_schema_version(1);
  report.add_results(results_vec);
  pre::FinishMetricsReportBuffer(fbb, report.Finish());
  return fbb.Release();
}

}  // namespace

TEST_CASE("test_metrics_schema: FrameScore.ref_frame and MetricsResult.sequence round trip (#1394)", "[schema][fast]") {
  // Appended, so every older field keeps its id (chapter 06 §6.1 P7).
  STATIC_CHECK(ovt::fb::FrameScore::VT_REF_FRAME > ovt::fb::FrameScore::VT_MAP_BLOCK_SIZE);
  STATIC_CHECK(ovt::fb::MetricsResult::VT_SEQUENCE > ovt::fb::MetricsResult::VT_DIAGNOSTICS);

  const auto buf = build_report_with_sequence();
  flatbuffers::Verifier verifier(buf.data(), buf.size());
  REQUIRE(ovt::fb::VerifyMetricsReportBuffer(verifier));
  const auto* result = ovt::fb::GetMetricsReport(buf.data())->results()->Get(0);

  REQUIRE(result->frames() != nullptr);
  REQUIRE(result->frames()->size() == 3);
  const auto* pair0 = result->frames()->Get(0);
  const auto* pair1 = result->frames()->Get(1);
  const auto* pair2 = result->frames()->Get(2);
  REQUIRE(pair0->ref_frame() != nullptr);
  REQUIRE(pair1->ref_frame() != nullptr);
  REQUIRE(pair2->ref_frame() != nullptr);
  // frames[] runs in increasing reference display index ...
  CHECK(pair0->ref_frame()->display_index() == 0);
  CHECK(pair1->ref_frame()->display_index() == 1);
  CHECK(pair2->ref_frame()->display_index() == 2);
  // ... while `frame` is the distorted picture: decode order differs and a duplicate repeats.
  CHECK(pair1->frame()->decode_index() == 2);
  CHECK(pair1->frame()->display_index() == 1);
  CHECK(pair2->frame()->decode_index() == pair1->frame()->decode_index());
  CHECK(pair2->frame()->display_index() == pair1->frame()->display_index());
  CHECK(pair2->values()->Get(0) == 38.5);

  REQUIRE(result->sequence() != nullptr);
  CHECK(result->sequence()->frame() == nullptr);
  CHECK(result->sequence()->ref_frame() == nullptr);
  REQUIRE(result->sequence()->values() != nullptr);
  REQUIRE(result->sequence()->values()->size() == 1);
  CHECK(result->sequence()->values()->Get(0) == 39.125);

  // The object API carries both fields through UnPack/Pack unchanged.
  ovt::fb::MetricsReportT obj;
  ovt::fb::GetMetricsReport(buf.data())->UnPackTo(&obj);
  REQUIRE(obj.results.size() == 1);
  REQUIRE(obj.results[0]->sequence != nullptr);
  CHECK(obj.results[0]->sequence->frame == nullptr);
  CHECK(obj.results[0]->sequence->values == std::vector<double>{39.125});
  REQUIRE(obj.results[0]->frames[2]->ref_frame != nullptr);
  CHECK(obj.results[0]->frames[2]->ref_frame->display_index() == 2);
  flatbuffers::FlatBufferBuilder again;
  again.Finish(ovt::fb::MetricsReport::Pack(again, &obj), ovt::fb::MetricsReportIdentifier());
  flatbuffers::Verifier again_verifier(again.GetBufferPointer(), again.GetSize());
  REQUIRE(ovt::fb::VerifyMetricsReportBuffer(again_verifier));
  const auto* repacked = ovt::fb::GetMetricsReport(again.GetBufferPointer())->results()->Get(0);
  REQUIRE(repacked->sequence() != nullptr);
  CHECK(repacked->sequence()->values()->Get(0) == 39.125);
  CHECK(repacked->frames()->Get(2)->ref_frame()->display_index() == 2);
}

TEST_CASE("test_metrics_schema: a report written before #1394 reads with ref_frame and sequence absent",
          "[schema][fast]") {
  const auto buf = build_pre1394_report();
  CHECK(ovt::fb::MetricsReportBufferHasIdentifier(buf.data()));
  flatbuffers::Verifier verifier(buf.data(), buf.size());
  REQUIRE(ovt::fb::VerifyMetricsReportBuffer(verifier));
  const auto* report = ovt::fb::GetMetricsReport(buf.data());
  REQUIRE(report->results() != nullptr);
  REQUIRE(report->results()->size() == 1);
  const auto* result = report->results()->Get(0);

  CHECK(result->sequence() == nullptr);  // the metric had none, or the writer predates the field: same reading
  REQUIRE(result->frames() != nullptr);
  REQUIRE(result->frames()->size() == 2);
  for (const ovt::fb::FrameScore* score : *result->frames()) {
    CHECK(score->ref_frame() == nullptr);
  }
  // Every pre-existing field reads as written.
  CHECK(result->descriptor()->id()->str() == "psnr");
  CHECK(result->descriptor()->kind() == ovt::fb::MetricKind::FullReference);
  CHECK(result->engine()->str() == "ovt-kernels 1.0");
  CHECK(result->frames_total() == 2U);
  CHECK(result->frames_scored() == 2U);
  CHECK(result->frames()->Get(1)->frame()->display_index() == 2);
  CHECK(result->frames()->Get(1)->values()->Get(2) == 40.75);
  CHECK(result->frames()->Get(1)->map_block_size() == 4U);

  // The object API reads it too, with the new members empty.
  ovt::fb::MetricsReportT obj;
  report->UnPackTo(&obj);
  REQUIRE(obj.results.size() == 1);
  CHECK(obj.results[0]->sequence == nullptr);
  CHECK(obj.results[0]->frames[0]->ref_frame == nullptr);
}

TEST_CASE("test_metrics_schema: a pre-#1394 reader reads a buffer that carries ref_frame and sequence",
          "[schema][fast]") {
  namespace pre = ovt::fb::pre1394;
  const auto buf = build_report_with_sequence();
  flatbuffers::Verifier verifier(buf.data(), buf.size());
  REQUIRE(pre::VerifyMetricsReportBuffer(verifier));
  const auto* result = pre::GetMetricsReport(buf.data())->results()->Get(0);
  REQUIRE(result->frames() != nullptr);
  REQUIRE(result->frames()->size() == 3);
  CHECK(result->frames()->Get(1)->frame()->decode_index() == 2);
  CHECK(result->frames()->Get(2)->values()->Get(0) == 38.5);
  CHECK(result->frames_total() == 3U);

  // Re-emitted by the older reader, the two fields are gone (why the cache keeps the writer's bytes, §6.7).
  pre::MetricsReportT obj;
  pre::GetMetricsReport(buf.data())->UnPackTo(&obj);
  flatbuffers::FlatBufferBuilder again;
  again.Finish(pre::MetricsReport::Pack(again, &obj), pre::MetricsReportIdentifier());
  flatbuffers::Verifier again_verifier(again.GetBufferPointer(), again.GetSize());
  REQUIRE(ovt::fb::VerifyMetricsReportBuffer(again_verifier));
  const auto* dropped = ovt::fb::GetMetricsReport(again.GetBufferPointer())->results()->Get(0);
  CHECK(dropped->sequence() == nullptr);
  CHECK(dropped->frames()->Get(2)->ref_frame() == nullptr);
  CHECK(dropped->frames()->Get(2)->values()->Get(0) == 38.5);
}

namespace {

// A report with one MetricsResult whose normalization_config carries the given enum values, as raw bytes, written by
// either schema (the table layout is the same; only the enums grew).
template <typename Fb>
flatbuffers::DetachedBuffer build_normalization_report(uint8_t scale_filter, uint8_t bit_depth_policy) {
  flatbuffers::FlatBufferBuilder fbb;
  typename Fb::NormalizationConfigBuilder nc(fbb);
  nc.add_scale_filter(
      static_cast<decltype(std::declval<typename Fb::NormalizationConfigT>().scale_filter)>(scale_filter));
  nc.add_bit_depth_policy(
      static_cast<decltype(std::declval<typename Fb::NormalizationConfigT>().bit_depth_policy)>(bit_depth_policy));
  nc.add_bit_depth_out(10);
  const auto config = nc.Finish();
  typename Fb::MetricsResultBuilder result(fbb);
  result.add_normalization_config(config);
  result.add_schema_version(1);
  const std::vector<flatbuffers::Offset<typename Fb::MetricsResult>> results{result.Finish()};
  const auto results_vec = fbb.CreateVector(results);
  typename Fb::MetricsReportBuilder report(fbb);
  report.add_schema_version(1);
  report.add_results(results_vec);
  fbb.Finish(report.Finish(), ovt::fb::MetricsReportIdentifier());
  return fbb.Release();
}

struct NewSchema {
  using NormalizationConfigBuilder = ovt::fb::NormalizationConfigBuilder;
  using NormalizationConfigT = ovt::fb::NormalizationConfigT;
  using MetricsResultBuilder = ovt::fb::MetricsResultBuilder;
  using MetricsResult = ovt::fb::MetricsResult;
  using MetricsReportBuilder = ovt::fb::MetricsReportBuilder;
};

struct OldSchema {
  using NormalizationConfigBuilder = ovt::fb::pre1394::NormalizationConfigBuilder;
  using NormalizationConfigT = ovt::fb::pre1394::NormalizationConfigT;
  using MetricsResultBuilder = ovt::fb::pre1394::MetricsResultBuilder;
  using MetricsResult = ovt::fb::pre1394::MetricsResult;
  using MetricsReportBuilder = ovt::fb::pre1394::MetricsReportBuilder;
};

}  // namespace

TEST_CASE("test_metrics_schema: a NormalizationConfig written before #1435 reads unchanged", "[schema][fast]") {
  // Every value the old enums had keeps its number (Point = 4, KeepIfEqualElseError = 3).
  const auto buf = build_normalization_report<OldSchema>(4, 3);
  flatbuffers::Verifier verifier(buf.data(), buf.size());
  REQUIRE(ovt::fb::VerifyMetricsReportBuffer(verifier));
  const auto* nc = ovt::fb::GetMetricsReport(buf.data())->results()->Get(0)->normalization_config();
  REQUIRE(nc != nullptr);
  CHECK(nc->scale_filter() == ovt::fb::ScaleFilter::Point);
  CHECK(nc->bit_depth_policy() == ovt::fb::BitDepthPolicy::KeepIfEqualElseError);
  CHECK(nc->bit_depth_out() == 10);
}

TEST_CASE("test_metrics_schema: a pre-#1435 reader accepts Area and Fixed as unknown values", "[schema][fast]") {
  namespace pre = ovt::fb::pre1394;
  const auto buf = build_normalization_report<NewSchema>(static_cast<uint8_t>(ovt::fb::ScaleFilter::Area),
                                                         static_cast<uint8_t>(ovt::fb::BitDepthPolicy::Fixed));
  flatbuffers::Verifier verifier(buf.data(), buf.size());
  REQUIRE(pre::VerifyMetricsReportBuffer(verifier));  // the reader rule of §6.5: never reject the buffer
  const auto* nc = pre::GetMetricsReport(buf.data())->results()->Get(0)->normalization_config();
  REQUIRE(nc != nullptr);
  CHECK(static_cast<int>(nc->scale_filter()) == 5);
  CHECK(static_cast<int>(nc->bit_depth_policy()) == 4);
  CHECK(std::string_view(pre::EnumNameScaleFilter(nc->scale_filter())).empty());  // "other": read the JSON instead
  CHECK(std::string_view(pre::EnumNameBitDepthPolicy(nc->bit_depth_policy())).empty());
  CHECK(nc->bit_depth_out() == 10);
}
