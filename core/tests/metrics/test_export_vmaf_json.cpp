// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.310a: ovt_metrics_export_vmaf_json, the libvmaf-compatible JSON exporter of chapter 9 §9.5.8 (spec-question
// #2107 ruling). A synthetic report with a libvmaf model result, a libvmaf feature result and an ovt-kernels result
// exports only the first two, numbers as `%.6f`, non-finite values as null, `frameNum` = display index under
// subsampling; a report without a libvmaf result is OVT_E_UNSUPPORTED, a damaged buffer OVT_E_CORRUPT; two runs
// are byte-identical (§0.7.5). The golden case rebuilds a report from the committed `vmaf --json` golden of the
// Netflix pair and checks that the export reads back to the same scores through the rules of the §14.4.11
// normaliser (tests/oracles/normalize/vmaf_json.py), the pooled `max` included.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "metrics/export/export.h"
#include "metrics_golden_suite.hpp"
#include "ovt/metrics.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::unique_ptr<ovt::fb::FrameScoreT> score(int32_t display, std::vector<double> values) {
  auto f = std::make_unique<ovt::fb::FrameScoreT>();
  f->frame = std::make_unique<ovt::fb::FrameId>(display, display);
  f->ref_frame = std::make_unique<ovt::fb::FrameId>(display, display);
  f->values = std::move(values);
  return f;
}

// A result of `engine` with the given outputs and frames; the pooled vectors hold recognisable values per column.
std::unique_ptr<ovt::fb::MetricsResultT> result(const char* id, std::vector<std::string> outputs, const char* engine,
                                                std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> frames) {
  auto r = std::make_unique<ovt::fb::MetricsResultT>();
  r->descriptor = std::make_unique<ovt::fb::MetricDescriptorT>();
  r->descriptor->id = id;
  r->descriptor->outputs = std::move(outputs);
  r->normalization =
      R"({"applied":{"ref":{"fps":24.0,"width":576},"dist":{"fps":24.0}},"alignment":{"offset_frames":0}})";
  r->engine = engine;
  r->schema_version = 1;
  r->frames_total = static_cast<uint32_t>(frames.size());
  r->frames_scored = static_cast<uint32_t>(frames.size());
  r->frames = std::move(frames);
  for (size_t c = 0; c < r->descriptor->outputs.size(); ++c) {
    r->pooled_mean.push_back(50.0 + static_cast<double>(c));
    r->pooled_harmonic.push_back(40.0 + static_cast<double>(c));
    r->pooled_min.push_back(10.0 + static_cast<double>(c));
    r->pooled_p1.push_back(1.0);
    r->pooled_p5.push_back(1.0);
    r->pooled_std.push_back(1.0);
  }
  return r;
}

// A `--subsample 3` run: a `vmaf` model result with two features, a `vmaf_psnr` feature result and OVT's own psnr.
ovt::fb::MetricsReportT report() {
  ovt::fb::MetricsReportT rep;
  rep.schema_version = 1;
  std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> model_frames;
  std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> psnr_frames;
  std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> ovt_frames;
  for (int32_t i = 0; i < 9; i += 3) {
    const auto k = static_cast<double>(i);
    model_frames.push_back(score(i, {80.0 + k, 0.9, i == 3 ? kNaN : 0.5 + k}));
    psnr_frames.push_back(score(i, {30.0 + k, 38.0, std::numeric_limits<double>::infinity()}));
    ovt_frames.push_back(score(i, {31.0 + k, 1.0, 2.0}));
  }
  rep.results.push_back(result("vmaf_psnr", {"psnr_y", "psnr_cb", "psnr_cr"}, "libvmaf 3.0.0", std::move(psnr_frames)));
  rep.results.push_back(
      result("vmaf", {"vmaf", "integer_adm2", "integer_motion2"}, "libvmaf 3.0.0", std::move(model_frames)));
  rep.results.push_back(result("psnr", {"y", "u", "v"}, "ovt-kernels 1.0", std::move(ovt_frames)));
  rep.reference_name = "ref.yuv";
  rep.distorted_name = "dist.yuv";
  rep.ovt_version = "ovt 0.3.0+gabcdef";
  return rep;
}

std::vector<uint8_t> pack_prefixed(const ovt::fb::MetricsReportT& rep) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(ovt::fb::MetricsReport::Pack(fbb, &rep), ovt::fb::MetricsReportIdentifier());
  return {fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize()};
}

std::string buffer_text(const ovt_Buffer& b) {
  return {reinterpret_cast<const char*>(b.data), b.size};  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
}

// ovt_buffer_free() lives in ovt_core only (core/src/status.cpp); the module tests release the way it does.
void free_buffer(ovt_Buffer& b) {
  delete[] b.data;  // NOLINT(cppcoreguidelines-owning-memory)
  b = ovt_Buffer{nullptr, 0};
}

std::string export_text(const std::vector<uint8_t>& buf) {
  ovt_Buffer out{};
  REQUIRE(ovt_metrics_export_vmaf_json(buf.data(), buf.size(), &out) == OVT_OK);
  REQUIRE(out.data != nullptr);
  CHECK(out.data[out.size] == 0);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): the documented terminator
  std::string text = buffer_text(out);
  free_buffer(out);
  return text;
}

// libvmaf's `%.6f` of a value, read back (the comparison unit of §9.5.7 step 5).
double six_decimals(double v) {
  std::array<char, 64> buf{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): the format the spec fixes
  std::snprintf(buf.data(), buf.size(), "%.6f", v);
  return std::stod(buf.data());
}

}  // namespace

TEST_CASE("WI-3.310a: the vmaf-json export holds the libvmaf results only, %.6f, null, frameNum = display index",
          "[metrics][export][vmaf][fast]") {
  const std::vector<uint8_t> buf = pack_prefixed(report());
  const std::string text = export_text(buf);
  CHECK(text.find('\n') == std::string::npos);
  CHECK(text.front() == '{');
  CHECK(text.back() == '}');
  // The model result comes first although the report lists the feature first; OVT's psnr never appears.
  CHECK(text.starts_with(R"({"version":"3.0.0","fps":24.00,"frames":[{"frameNum":0,"metrics":{"vmaf":80.000000,)"));
  CHECK(text.find("\"y\"") == std::string::npos);
  CHECK(text.find("31.000000") == std::string::npos);

  const nlohmann::json doc = nlohmann::json::parse(text);
  CHECK(doc.at("version") == "3.0.0");
  CHECK(doc.at("fps") == 24.0);
  CHECK(doc.at("aggregate_metrics") == nlohmann::json::object());
  REQUIRE(doc.at("frames").size() == 3);
  CHECK(doc.at("frames")[0].at("frameNum") == 0);
  CHECK(doc.at("frames")[1].at("frameNum") == 3);
  CHECK(doc.at("frames")[2].at("frameNum") == 6);
  const auto& m0 = doc.at("frames")[0].at("metrics");
  CHECK(m0.size() == 6);
  const std::vector<std::string> keys{"vmaf", "integer_adm2", "integer_motion2", "psnr_y", "psnr_cb", "psnr_cr"};
  size_t k = 0;
  const nlohmann::ordered_json in_order = nlohmann::ordered_json::parse(text);
  for (const auto& [key, value] : in_order.at("frames")[0].at("metrics").items()) {
    CHECK(key == keys.at(k++));  // models before features, each in outputs order
  }
  CHECK(k == keys.size());
  CHECK(m0.at("vmaf") == 80.0);
  CHECK(m0.at("psnr_cr").is_null());                                         // +inf → null
  CHECK(doc.at("frames")[1].at("metrics").at("integer_motion2").is_null());  // NaN → null
  CHECK(doc.at("frames")[2].at("metrics").at("psnr_y") == 36.0);
  CHECK(text.find(R"("integer_adm2":0.900000)") != std::string::npos);  // six decimals, as libvmaf prints

  const auto& pooled = doc.at("pooled_metrics");
  CHECK(pooled.size() == 6);
  CHECK(pooled.at("vmaf") == nlohmann::json({{"min", 10.0}, {"max", 86.0}, {"mean", 50.0}, {"harmonic_mean", 40.0}}));
  CHECK(pooled.at("integer_motion2").at("max") == 6.5);  // the NaN frame is left out of max
  CHECK(pooled.at("integer_motion2").at("min") == 12.0);
  CHECK(pooled.at("psnr_cr").at("max").is_null());  // no finite value
  CHECK(pooled.at("psnr_cb").at("mean") == 51.0);
  CHECK(
      text.find(
          R"("pooled_metrics":{"vmaf":{"min":10.000000,"max":86.000000,"mean":50.000000,"harmonic_mean":40.000000})") !=
      std::string::npos);

  // Determinism (§0.7.5): a second run gives the same bytes.
  CHECK(export_text(buf) == text);
}

TEST_CASE("WI-3.310a: a frame one libvmaf result did not score omits its keys; fps null when not recorded",
          "[metrics][export][vmaf][fast]") {
  ovt::fb::MetricsReportT rep = report();
  rep.results.erase(rep.results.begin() + 2);
  rep.results[0]->frames.pop_back();  // vmaf_psnr scored frames 0 and 3 only
  rep.results[1]->normalization = "{}";
  rep.results[0]->normalization = "not json";
  const nlohmann::json doc = nlohmann::json::parse(export_text(pack_prefixed(rep)));
  CHECK(doc.at("fps").is_null());
  REQUIRE(doc.at("frames").size() == 3);
  CHECK(doc.at("frames")[2].at("frameNum") == 6);
  CHECK(doc.at("frames")[2].at("metrics").size() == 3);
  CHECK_FALSE(doc.at("frames")[2].at("metrics").contains("psnr_y"));
  CHECK(doc.at("frames")[1].at("metrics").contains("psnr_y"));
  CHECK(doc.at("pooled_metrics").contains("psnr_y"));
}

TEST_CASE("WI-3.310a: model and collection keys follow libvmaf's naming under the OVT id",
          "[metrics][export][vmaf][fast]") {
  ovt::fb::MetricsReportT rep;
  rep.schema_version = 1;
  std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> neg;
  neg.push_back(score(0, {70.0, 0.8}));
  std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> boot;
  boot.push_back(score(0, {75.0, 72.0, 78.0, 1.5}));
  std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> plain;
  plain.push_back(score(0, {76.0, 0.81}));
  rep.results.push_back(result("vmaf_neg", {"vmaf", "integer_adm2_egl_1"}, "libvmaf 3.0.0", std::move(neg)));
  rep.results.push_back(
      result("vmaf_b", {"bagging", "ci_p95_lo", "ci_p95_hi", "stddev"}, "libvmaf 3.0.0", std::move(boot)));
  rep.results.push_back(result("vmaf", {"vmaf", "integer_adm2_egl_1"}, "libvmaf 3.0.0", std::move(plain)));
  const nlohmann::json doc = nlohmann::json::parse(export_text(pack_prefixed(rep)));
  const auto& m = doc.at("frames")[0].at("metrics");
  CHECK(m.at("vmaf_neg") == 70.0);
  CHECK(m.at("vmaf") == 76.0);
  CHECK(m.at("vmaf_b_bagging") == 75.0);
  CHECK(m.at("vmaf_b_ci_p95_lo") == 72.0);
  CHECK(m.at("vmaf_b_ci_p95_hi") == 78.0);
  CHECK(m.at("vmaf_b_stddev") == 1.5);
  CHECK(m.at("integer_adm2_egl_1") == 0.8);  // a key two models share keeps the first result's value
  CHECK(m.size() == 7);
}

TEST_CASE("WI-3.310a: a report without a libvmaf result is OVT_E_UNSUPPORTED, a damaged buffer OVT_E_CORRUPT",
          "[metrics][export][vmaf][fast]") {
  ovt::fb::MetricsReportT rep = report();
  rep.results.erase(rep.results.begin(), rep.results.begin() + 2);
  const std::vector<uint8_t> only_ovt = pack_prefixed(rep);
  uint8_t dummy = 0;
  ovt_Buffer out{&dummy, 7};  // a stale value the call must zero on entry
  CHECK(ovt_metrics_export_vmaf_json(only_ovt.data(), only_ovt.size(), &out) == OVT_E_UNSUPPORTED);
  CHECK(out.data == nullptr);  // zeroed on entry, filled only on OVT_OK
  CHECK(out.size == 0);

  ovt::fb::MetricsReportT empty;
  empty.schema_version = 1;
  const std::vector<uint8_t> no_results = pack_prefixed(empty);
  CHECK(ovt_metrics_export_vmaf_json(no_results.data(), no_results.size(), &out) == OVT_E_UNSUPPORTED);

  std::vector<uint8_t> damaged = pack_prefixed(report());
  damaged.resize(damaged.size() / 2);
  CHECK(ovt_metrics_export_vmaf_json(damaged.data(), damaged.size(), &out) == OVT_E_CORRUPT);
  CHECK(ovt_metrics_export_vmaf_json(damaged.data(), 0, &out) == OVT_E_CORRUPT);
  CHECK(ovt_metrics_export_vmaf_json(nullptr, damaged.size(), &out) == OVT_E_INVALID_ARG);
  CHECK(ovt_metrics_export_vmaf_json(damaged.data(), damaged.size(), nullptr) == OVT_E_INVALID_ARG);

  // A descriptor string that is not UTF-8 is refused like the other text exporters (FR-VQ-014).
  ovt::fb::MetricsReportT bad = report();
  bad.results[1]->descriptor->outputs[1] = std::string("adm\xff");
  const std::vector<uint8_t> bad_buf = pack_prefixed(bad);
  CHECK(ovt_metrics_export_vmaf_json(bad_buf.data(), bad_buf.size(), &out) == OVT_E_CORRUPT);
  const auto refused =
      ovt::metrics::exporter::vmaf_json_document(ovt::metrics::exporter::verify_report(bad_buf).value());
  REQUIRE_FALSE(refused);
  CHECK(refused.message().find("UTF-8") != std::string::npos);
}

TEST_CASE("WI-3.310a: a report rebuilt from the Netflix vmaf_v0.6.1 golden exports back to the golden's scores",
          "[metrics][export][vmaf][golden][fast]") {
  // The golden is `vmaf --json` of §14.4.11 through tests/oracles/normalize/vmaf_json.py: {"frames": [{"i": n,
  // name: value}], "pooled": {name: {min, max, mean, harmonic_mean}}}. The report puts libvmaf's keys into one
  // model result (`vmaf` and its features) and one feature result per remaining extractor, as the host would.
  const nlohmann::json golden =
      ovt::test::metrics_suite::read_golden_gz("netflix_src01_576x324.vmaf_v0.6.1.vmaf.json.gz");
  REQUIRE(golden.at("frames").size() == 48);
  const std::vector<std::string> model_outputs{"vmaf",
                                               "integer_adm2",
                                               "integer_adm_scale0",
                                               "integer_adm_scale1",
                                               "integer_adm_scale2",
                                               "integer_adm_scale3",
                                               "integer_motion2",
                                               "integer_motion",
                                               "integer_vif_scale0",
                                               "integer_vif_scale1",
                                               "integer_vif_scale2",
                                               "integer_vif_scale3"};
  const std::vector<std::pair<const char*, std::vector<std::string>>> features{
      {"vmaf_psnr", {"psnr_y", "psnr_cb", "psnr_cr"}},
      {"ssim", {"float_ssim"}},
      {"ms_ssim", {"float_ms_ssim"}},
      {"psnr_hvs", {"psnr_hvs", "psnr_hvs_y", "psnr_hvs_cb", "psnr_hvs_cr"}},
      {"ciede2000", {"ciede2000"}},
      {"cambi", {"cambi"}},
  };
  const auto build = [&](const char* id, const std::vector<std::string>& outputs) {
    std::vector<std::unique_ptr<ovt::fb::FrameScoreT>> frames;
    for (const auto& f : golden.at("frames")) {
      std::vector<double> values;
      values.reserve(outputs.size());
      for (const auto& name : outputs) {
        values.push_back(f.at(name).get<double>());
      }
      frames.push_back(score(f.at("i").get<int32_t>(), std::move(values)));
    }
    auto r = result(id, outputs, "libvmaf 3.0.0", std::move(frames));
    for (size_t c = 0; c < outputs.size(); ++c) {
      const auto& p = golden.at("pooled").at(outputs[c]);
      r->pooled_mean[c] = p.at("mean").get<double>();
      r->pooled_harmonic[c] = p.at("harmonic_mean").get<double>();
      r->pooled_min[c] = p.at("min").get<double>();
    }
    return r;
  };
  ovt::fb::MetricsReportT rep;
  rep.schema_version = 1;
  rep.results.push_back(build("vmaf", model_outputs));
  for (const auto& [id, outputs] : features) {
    rep.results.push_back(build(id, outputs));
  }
  const std::string text = export_text(pack_prefixed(rep));
  const nlohmann::json doc = nlohmann::json::parse(text);

  // The normaliser's view of the export: frames by frameNum with the metric keys flattened, pooled by name.
  REQUIRE(doc.at("frames").size() == 48);
  for (size_t n = 0; n < 48; ++n) {
    const auto& want = golden.at("frames")[n];
    const auto& got = doc.at("frames")[n];
    REQUIRE(got.at("frameNum") == want.at("i"));
    REQUIRE(got.at("metrics").size() == want.size() - 1);
    for (const auto& [name, value] : want.items()) {
      if (name != "i") {
        INFO("frame " << n << " " << name);
        REQUIRE(got.at("metrics").at(name).get<double>() == six_decimals(value.get<double>()));
      }
    }
  }
  REQUIRE(doc.at("pooled_metrics").size() == golden.at("pooled").size());
  for (const auto& [name, methods] : golden.at("pooled").items()) {
    for (const auto& [method, value] : methods.items()) {
      INFO("pooled " << name << "." << method);
      REQUIRE(doc.at("pooled_metrics").at(name).at(method).get<double>() == six_decimals(value.get<double>()));
    }
  }
  // libvmaf's `max` is not stored in the report: it is recomputed over the scored frames and equals the oracle's.
  CHECK(doc.at("pooled_metrics").at("vmaf").at("max") == 87.181418);
  CHECK(doc.at("pooled_metrics").at("integer_motion").at("min") == 0.0);
}

TEST_CASE("fuzz metrics_export: an engine string that is not UTF-8 is OVT_E_CORRUPT from the vmaf-json export",
          "[metrics][export][vmaf][fast]") {
  // The libvmaf result's engine string after "libvmaf " becomes the file's "version"; a byte such as 0x8A made
  // nlohmann::json::dump throw type_error.316 out of the exporter (CI fuzz-smoke crash).
  ovt::fb::MetricsReportT bad = report();
  bad.results[1]->engine = std::string("libvmaf 3.\x8a");
  const std::vector<uint8_t> bad_buf = pack_prefixed(bad);
  ovt_Buffer out{};
  CHECK(ovt_metrics_export_vmaf_json(bad_buf.data(), bad_buf.size(), &out) == OVT_E_CORRUPT);
  const auto refused =
      ovt::metrics::exporter::vmaf_json_document(ovt::metrics::exporter::verify_report(bad_buf).value());
  REQUIRE_FALSE(refused);
  CHECK(refused.message().find("UTF-8") != std::string::npos);
}

namespace {

std::uintptr_t address_of(const void* p) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): only the address value is used
  return reinterpret_cast<std::uintptr_t>(p);
}

}  // namespace

TEST_CASE("fuzz metrics_export: every exporter reads a report given at a misaligned address without a misaligned load",
          "[metrics][export][vmaf][fast]") {
  // The FlatBuffers verifier checks scalar alignment against buffer offsets, so a caller's buffer at an odd address
  // verified and the doubles were then loaded misaligned (UBSan, buffer.h:114). verify_report copies it aligned.
  const std::vector<uint8_t> buf = pack_prefixed(report());
  const std::string expected = export_text(buf);
  for (size_t shift = 1; shift < 8; ++shift) {
    std::vector<uint8_t> raw(buf.size() + 16);
    const size_t aligned = (8 - address_of(raw.data()) % 8) % 8;
    uint8_t* at = raw.data() + aligned + shift;
    std::copy(buf.begin(), buf.end(), at);
    const std::span<const uint8_t> view(at, buf.size());
    const auto verified = ovt::metrics::exporter::verify_report(view);
    REQUIRE(verified);
    CHECK(address_of(verified.value().bytes.data()) % 8 == 0);
    const auto vmaf = ovt::metrics::exporter::vmaf_json_document(verified.value());
    REQUIRE(vmaf);
    CHECK(vmaf.value() == expected);
    CHECK(ovt::metrics::exporter::json_document(verified.value(), false));
    CHECK(ovt::metrics::exporter::csv_tables(verified.value().root()));
    CHECK(ovt::metrics::exporter::fb_document(verified.value(), 0) == buf);
  }
}
