// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.312: the §9.9 exporters (ovt_metrics_export_csv / json / fb), the JobSpec diagnostics and `group_by`, and
// the MetricsReport.groups / spec_json the job writes (Spec rc130 (#1621)).
//  AT1  out_frames.csv has the exact §9.9.1 header and ten fields per row (the Python `csv` check is the CTest
//       driver check_export_csv.py, which runs the "AT1" test case with OVT_TEST_FIXED_DIR set).
//  AT2  (the JSON exporter and its schema check) is part b of the work item.
//  AT3  {"metrics":["nosuch"]} parsed with the available ids gives VQ-JOB-0002 naming them.
//  AT4  an export cut off before the rename leaves only out_frames.csv.tmp (the cache's simulated-crash hook stands
//       in for SIGKILL: write_file_atomic stops after the fsync of the temporary, exactly where a kill would).

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json-schema.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cache/atomic_file.hpp"
#include "cache/zstd_io.hpp"
#include "metrics/export/export.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/jobspec_json.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/pool/grouping.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt/metrics.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace fs = std::filesystem;
using namespace ovt::metrics;  // NOLINT(google-build-using-namespace): test file

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// A directory of its own per test case; OVT_TEST_FIXED_DIR (the CTest Python driver) replaces the random one.
class TempDir {
 public:
  TempDir() {
    if (const char* fixed = std::getenv("OVT_TEST_FIXED_DIR"); fixed != nullptr) {  // NOLINT(concurrency-mt-unsafe)
      path_ = fixed;
    } else {
      path_ = fs::temp_directory_path() / ("ovt_metrics_export_" + std::to_string(std::random_device{}()));
    }
    fs::create_directories(path_);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;
  ~TempDir() {
    if (std::getenv("OVT_TEST_FIXED_DIR") == nullptr) {  // NOLINT(concurrency-mt-unsafe)
      std::error_code ec;
      fs::remove_all(path_, ec);
    }
  }
  [[nodiscard]] const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

std::string read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_file(const fs::path& p, const std::vector<uint8_t>& bytes) {
  std::ofstream out(p, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// RFC 4180 records of `text`: CRLF-terminated, quoted fields unescaped.
std::vector<std::vector<std::string>> parse_csv(std::string_view text) {
  std::vector<std::vector<std::string>> rows;
  std::vector<std::string> row;
  std::string field;
  bool quoted = false;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (quoted) {
      if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') {
        field.push_back('"');
        ++i;
      } else if (c == '"') {
        quoted = false;
      } else {
        field.push_back(c);
      }
    } else if (c == '"') {
      quoted = true;
    } else if (c == ',') {
      row.push_back(field);
      field.clear();
    } else if (c == '\r') {
      REQUIRE(i + 1 < text.size());
      REQUIRE(text[i + 1] == '\n');
      row.push_back(field);
      field.clear();
      rows.push_back(row);
      row.clear();
      ++i;
    } else {
      REQUIRE(c != '\n');  // a bare LF would not be RFC 4180
      field.push_back(c);
    }
  }
  REQUIRE(field.empty());
  REQUIRE(row.empty());
  return rows;
}

std::unique_ptr<ovt::fb::FrameScoreT> score(int32_t decode, int32_t display, std::vector<double> values,
                                            int32_t ref_display, std::string blob = {}) {
  auto f = std::make_unique<ovt::fb::FrameScoreT>();
  f->frame = std::make_unique<ovt::fb::FrameId>(decode, display);
  f->ref_frame = std::make_unique<ovt::fb::FrameId>(ref_display, ref_display);
  f->values = std::move(values);
  f->map_blob_id = std::move(blob);
  return f;
}

ovt::fb::MetricsResultT result(const char* id, std::vector<std::string> outputs, uint32_t frames, const char* engine,
                               bool with_nan) {
  ovt::fb::MetricsResultT r;
  r.descriptor = std::make_unique<ovt::fb::MetricDescriptorT>();
  r.descriptor->id = id;
  r.descriptor->outputs = std::move(outputs);
  r.normalization = R"({"applied":{"subsample":1},"alignment":{"offset_frames":0}})";
  r.engine = engine;
  r.schema_version = 1;
  r.frames_total = frames;
  r.frames_scored = frames;
  const size_t n = r.descriptor->outputs.size();
  r.frames.reserve(frames);
  for (uint32_t k = 0; k < frames; ++k) {
    std::vector<double> values;
    values.reserve(n);
    for (size_t c = 0; c < n; ++c) {
      values.push_back(with_nan && k == 3 && c == 0 ? kNaN : 30.0 + k + 0.25 * static_cast<double>(c));
    }
    // Decode order differs from display order (frame 2 decoded last) so that the two columns are told apart.
    const int32_t decode = k == 2 ? static_cast<int32_t>(frames) - 1 : static_cast<int32_t>(k);
    r.frames.push_back(score(decode, static_cast<int32_t>(k), std::move(values), static_cast<int32_t>(k),
                             std::string(id) + "/" + r.descriptor->outputs[0] + "/00000" + std::to_string(k) + "/16"));
  }
  for (size_t c = 0; c < n; ++c) {
    r.pooled_mean.push_back(1.0 + static_cast<double>(c));
    r.pooled_harmonic.push_back(2.0);
    r.pooled_min.push_back(3.0);
    r.pooled_p1.push_back(4.0);
    r.pooled_p5.push_back(5.0);
    r.pooled_std.push_back(with_nan ? kNaN : 6.0);
  }
  // Two scenes in reference display indices: [0, 3] and [4, frames-1].
  for (uint32_t s = 0; s < 2; ++s) {
    auto seg = std::make_unique<ovt::fb::SceneSegmentT>();
    seg->index = s;
    seg->first_display_index = s == 0 ? 0 : 4;
    seg->last_display_index = s == 0 ? 3 : static_cast<int32_t>(frames) - 1;
    seg->method = "ffmpeg-scdet";
    r.scenes.push_back(std::move(seg));
  }
  return r;
}

// Two metrics (psnr with y/u/v and a sequence APSNR, ssim with one component), ten frames each, two scene groups
// of the first result, a spec_json and one diagnostic (AT1 and AT2's report).
ovt::fb::MetricsReportT report(bool with_nan = false) {
  ovt::fb::MetricsReportT rep;
  rep.schema_version = 1;
  rep.results.push_back(
      std::make_unique<ovt::fb::MetricsResultT>(result("psnr", {"y", "u", "v"}, 10, "ovt-kernels 1.0", with_nan)));
  rep.results.push_back(
      std::make_unique<ovt::fb::MetricsResultT>(result("ssim", {"all"}, 10, "ovt-kernels 1.0", false)));
  rep.results[0]->sequence = std::make_unique<ovt::fb::FrameScoreT>();
  rep.results[0]->sequence->values = {41.5, 42.5, 43.5};
  for (uint32_t s = 0; s < 2; ++s) {
    auto g = std::make_unique<ovt::fb::PoolingGroupT>();
    g->key = "scene:" + std::to_string(s);
    g->result_index = 0;
    g->frame_count = s == 0 ? 4 : 6;
    g->pooled_mean = {10.0 + s, 11.0, 12.0};
    g->pooled_harmonic = {1.0, 1.0, 1.0};
    g->pooled_min = {1.0, 1.0, 1.0};
    g->pooled_p1 = {1.0, 1.0, 1.0};
    g->pooled_p5 = {1.0, 1.0, 1.0};
    g->pooled_std = {0.0, 0.0, 0.0};
    rep.groups.push_back(std::move(g));
  }
  rep.reference_name = "ref.y4m";
  rep.distorted_name = "dist.mp4";
  rep.ovt_version = "ovt 0.3.0+gabcdef";
  rep.spec_json = R"({"reference":"ref.y4m","distorted":["dist.mp4"],"metrics":["psnr","ssim"],"group_by":["scene"]})";
  auto d = std::make_unique<ovt::fb::DiagnosticT>();
  d->severity = ovt::fb::Severity::Info;
  d->code = "VQ-NORM-0001";
  d->message = "colour assumed";
  rep.diagnostics.push_back(std::move(d));
  return rep;
}

// The bytes ovt_metrics_job_results hands out: size-prefixed with "OVTR".
std::vector<uint8_t> pack_prefixed(const ovt::fb::MetricsReportT& rep) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.FinishSizePrefixed(ovt::fb::MetricsReport::Pack(fbb, &rep), ovt::fb::MetricsReportIdentifier());
  return {fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize()};
}

std::vector<uint8_t> pack_plain(const ovt::fb::MetricsReportT& rep, bool identifier) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::MetricsReport::Pack(fbb, &rep), identifier ? ovt::fb::MetricsReportIdentifier() : nullptr);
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

nlohmann::json load_json(const fs::path& p) {
  std::ifstream in(p);
  REQUIRE(in.good());
  return nlohmann::json::parse(in);
}

// `doc` with every null replaced by the string "nan": the §12.1.4 spelling of the generated schemas
// (§9.9.2 acceptance wording, #1726, rc132).
nlohmann::json nulls_as_nan(const nlohmann::json& doc) {
  if (doc.is_null()) {
    return "nan";
  }
  if (doc.is_array()) {
    nlohmann::json out = nlohmann::json::array();
    for (const auto& item : doc) {
      out.push_back(nulls_as_nan(item));
    }
    return out;
  }
  if (doc.is_object()) {
    nlohmann::json out = nlohmann::json::object();
    for (const auto& [key, value] : doc.items()) {
      out[key] = nulls_as_nan(value);
    }
    return out;
  }
  return doc;
}

}  // namespace

TEST_CASE("WI-3.312 AT1: out_frames.csv has the §9.9.1 header and ten fields per row", "[metrics][export][fast]") {
  const TempDir dir;
  const std::vector<uint8_t> buf = pack_prefixed(report());
  const std::string base = (dir.path() / "out").string();
  REQUIRE(ovt_metrics_export_csv(buf.data(), buf.size(), base.c_str()) == OVT_OK);
  const std::string text = read_file(dir.path() / "out_frames.csv");
  REQUIRE(text.starts_with(
      "decode_index,display_index,frame_type,temporal_id,pts_seconds,scene,metric,component,value,map_blob_id\r\n"));
  const auto rows = parse_csv(text);
  REQUIRE(rows.size() == 1 + 10 * 3 + 10);  // header, psnr y/u/v, ssim
  for (const auto& row : rows) {
    CHECK(row.size() == 10);
  }
  // First data row: frame 0 of psnr, component y, value 30.000000, scene 0, no type / tid / pts information.
  CHECK(rows[1] ==
        std::vector<std::string>{"0", "0", "Unknown", "0", "", "0", "psnr", "y", "30.000000", "psnr/y/000000/16"});
  // Frame 2 was decoded last: decode_index 9, display_index 2; the u component carries no blob id.
  CHECK(rows[1 + 2 * 3 + 1][0] == "9");
  CHECK(rows[1 + 2 * 3 + 1][1] == "2");
  CHECK(rows[1 + 2 * 3 + 1][7] == "u");
  CHECK(rows[1 + 2 * 3 + 1][8] == "32.250000");
  CHECK(rows[1 + 2 * 3 + 1][9].empty());
  // Scenes are matched by the reference display index: frames 4.. are scene 1.
  CHECK(rows[1 + 4 * 3][5] == "1");
  CHECK(rows[31][6] == "ssim");
  CHECK(rows[31][7] == "all");
  // No temporary is left behind and the .tmp suffix of §6.7.2 was used.
  CHECK_FALSE(fs::exists(dir.path() / "out_frames.csv.tmp"));
  CHECK(fs::exists(dir.path() / "out_summary.csv"));
}

TEST_CASE("WI-3.312: out_summary.csv carries the all rows, the group rows and the sequence value",
          "[metrics][export][fast]") {
  const TempDir dir;
  const std::vector<uint8_t> buf = pack_prefixed(report(/*with_nan=*/true));
  const std::string base = (dir.path() / "out").string();
  REQUIRE(ovt_metrics_export_csv(buf.data(), buf.size(), base.c_str()) == OVT_OK);
  const auto rows = parse_csv(read_file(dir.path() / "out_summary.csv"));
  REQUIRE(rows.at(0) == std::vector<std::string>{"group", "metric", "component", "count", "mean", "harmonic_mean",
                                                 "min", "p1", "p5", "std", "apsnr_or_sequence_value"});
  // psnr: three `all` rows, then the two scene groups × three components, then ssim's one `all` row.
  REQUIRE(rows.size() == 1 + 3 + 6 + 1);
  // y: frame 3 is NaN → count 9; std NaN → empty; APSNR 41.5.
  CHECK(rows[1] == std::vector<std::string>{"all", "psnr", "y", "9", "1.000000", "2.000000", "3.000000", "4.000000",
                                            "5.000000", "", "41.500000"});
  CHECK(rows[2][3] == "10");
  CHECK(rows[2][4] == "2.000000");
  CHECK(rows[2][10] == "42.500000");
  CHECK(rows[4][0] == "scene:0");
  CHECK(rows[4][2] == "y");
  CHECK(rows[4][3] == "4");
  CHECK(rows[4][4] == "10.000000");
  CHECK(rows[4][10].empty());  // no sequence value for a group
  CHECK(rows[7][0] == "scene:1");
  CHECK(rows[7][4] == "11.000000");
  CHECK(rows[10][0] == "all");
  CHECK(rows[10][1] == "ssim");
  CHECK(rows[10][10].empty());  // ssim has no sequence score
  // The frames table writes NaN as an empty field too.
  const auto frames = parse_csv(read_file(dir.path() / "out_frames.csv"));
  CHECK(frames[1 + 3 * 3][8].empty());
}

TEST_CASE("WI-3.312: CSV fields with commas, quotes or line breaks are quoted per RFC 4180",
          "[metrics][export][fast]") {
  ovt::fb::MetricsReportT rep = report();
  rep.results[1]->descriptor->id = "odd,\"id\"\nx";
  rep.results[1]->descriptor->outputs = {"a,b"};
  const auto plain = pack_plain(rep, true);
  const exporter::CsvTables t = exporter::csv_tables(exporter::verify_report(plain).value().root()).value();
  CHECK(t.frames.find("\"odd,\"\"id\"\"\nx\",\"a,b\",") != std::string::npos);
  const auto rows = parse_csv(t.frames);
  CHECK(rows.at(31).at(6) == "odd,\"id\"\nx");
  CHECK(rows.at(31).at(7) == "a,b");
  CHECK(rows.at(31).size() == 10);
  CHECK(t.frames.find('\n') != std::string::npos);
  CHECK(t.summary.ends_with("\r\n"));
}

TEST_CASE("WI-3.312: the FlatBuffers export re-emits a size-prefixed OVTR buffer, optionally zstd-compressed",
          "[metrics][export][fast]") {
  const ovt::fb::MetricsReportT rep = report();
  const std::vector<uint8_t> prefixed = pack_prefixed(rep);
  ovt_Buffer out{};
  SECTION("level 0 of the size-prefixed input is the input") {
    REQUIRE(ovt_metrics_export_fb(prefixed.data(), prefixed.size(), 0, &out) == OVT_OK);
    CHECK(std::vector<uint8_t>(out.data, out.data + out.size) == prefixed);
    free_buffer(out);
  }
  SECTION("a plain buffer, with or without identifier, gains the prefix and the identifier") {
    for (const bool with_id : {true, false}) {
      const std::vector<uint8_t> plain = pack_plain(rep, with_id);
      REQUIRE(ovt_metrics_export_fb(plain.data(), plain.size(), 0, &out) == OVT_OK);
      CHECK(flatbuffers::BufferHasIdentifier(out.data, ovt::fb::MetricsReportIdentifier(), /*size_prefixed=*/true));
      flatbuffers::Verifier v(out.data, out.size);
      CHECK(ovt::fb::VerifySizePrefixedMetricsReportBuffer(v));
      const auto* r = ovt::fb::GetSizePrefixedMetricsReport(out.data);
      CHECK(r->results()->size() == 2);
      CHECK(r->spec_json()->str() == rep.spec_json);
      free_buffer(out);
    }
  }
  SECTION("level 3 is one zstd frame that decompresses to the level-0 bytes") {
    REQUIRE(ovt_metrics_export_fb(prefixed.data(), prefixed.size(), 3, &out) == OVT_OK);
    const std::vector<uint8_t> compressed(out.data, out.data + out.size);
    free_buffer(out);
    CHECK(compressed.size() < prefixed.size());
    CHECK(ovt::cache::decompress(compressed, 1U << 20U) == prefixed);
  }
  SECTION("bad arguments") {
    CHECK(ovt_metrics_export_fb(nullptr, 0, 0, &out) == OVT_E_INVALID_ARG);
    CHECK(ovt_metrics_export_fb(prefixed.data(), prefixed.size(), 0, nullptr) == OVT_E_INVALID_ARG);
    CHECK(ovt_metrics_export_fb(prefixed.data(), prefixed.size(), 23, &out) == OVT_E_INVALID_ARG);
    CHECK(ovt_metrics_export_fb(prefixed.data(), prefixed.size(), -1, &out) == OVT_E_INVALID_ARG);
    const std::vector<uint8_t> garbage(64, 0xA5);
    CHECK(ovt_metrics_export_fb(garbage.data(), garbage.size(), 0, &out) == OVT_E_CORRUPT);
    CHECK(out.data == nullptr);
    CHECK(ovt_metrics_export_csv(garbage.data(), garbage.size(), "/nonexistent/x") == OVT_E_CORRUPT);
    CHECK(ovt_metrics_export_csv(prefixed.data(), prefixed.size(), nullptr) == OVT_E_INVALID_ARG);
    // A truncated buffer never verifies.
    CHECK(ovt_metrics_export_fb(prefixed.data(), prefixed.size() / 2, 0, &out) == OVT_E_CORRUPT);
  }
}

TEST_CASE("WI-3.312 AT2: the JSON export validates against metrics_report.schema.json and MetricsResult.schema.json",
          "[metrics][export][fast]") {
  const std::vector<uint8_t> buf = pack_prefixed(report());
  ovt_Buffer out{};
  REQUIRE(ovt_metrics_export_json(buf.data(), buf.size(), /*pretty=*/1, &out) == OVT_OK);
  REQUIRE(out.data != nullptr);
  CHECK(out.data[out.size] == 0);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): the documented terminator
  const std::string text = buffer_text(out);
  free_buffer(out);
  CHECK(text.ends_with("}\n"));
  const nlohmann::json doc = nlohmann::json::parse(text);

  nlohmann::json_schema::json_validator wrapper(
      load_json(fs::path(OVT_TEST_SOURCE_DIR) / "core/schema/metrics_report.schema.json"));
  CHECK_NOTHROW(wrapper.validate(doc));
  // §9.9.2 (#1726, rc132): the generated schema spells NaN as the string "nan" (§12.1.4) while this document
  // writes null (§9.9.2); every results[] entry validates once each null is read as "nan".
  nlohmann::json_schema::json_validator result_schema(
      load_json(fs::path(OVT_TEST_SOURCE_DIR) / "docs/spec/schemas/MetricsResult.schema.json"));
  REQUIRE(doc.at("results").size() == 2);
  for (const auto& r : doc.at("results")) {
    CHECK(r.at("frames")[0].at("pts_seconds").is_null());  // the fixture has no StreamIndex: NaN → null
    CHECK_NOTHROW(result_schema.validate(nulls_as_nan(r)));
  }

  // The wrapper keys of §9.9.2 (#1621 3b).
  CHECK(doc.at("ovt_metrics") == 1);
  CHECK(doc.at("engine_versions") == nlohmann::json({{"ovt", "0.3.0+gabcdef"}, {"ovt-kernels", "1.0"}}));
  CHECK(doc.at("spec").at("group_by") == nlohmann::json::array({"scene"}));
  CHECK(doc.at("normalization").at("applied").at("subsample") == 1);
  CHECK(doc.at("groups").size() == 2);
  CHECK(doc.at("groups")[1].at("key") == "scene:1");
  CHECK(doc.at("groups")[1].at("result_index") == 0);
  CHECK(doc.at("scenes").at("cuts") == nlohmann::json::array({4}));
  CHECK(doc.at("scenes").at("segments").size() == 2);
  CHECK_FALSE(doc.at("scenes").contains("threshold"));
  CHECK(doc.at("reference_name") == "ref.y4m");
  CHECK(doc.at("diagnostics")[0].at("code") == "VQ-NORM-0001");
  CHECK_FALSE(doc.contains("spec_json"));
  CHECK(doc.at("results")[0].at("sequence").at("values")[0] == 41.5);
  CHECK(doc.at("results")[0].at("frames")[0].at("ref_frame").at("display_index") == 0);
  CHECK_FALSE(doc.at("results")[1].contains("sequence"));
  // Keys in schema order: the reflected report starts with schema_version, a result with descriptor.
  const auto first_key = [](const std::string& s, std::string_view after) {
    const size_t pos = s.find(after);
    REQUIRE(pos != std::string::npos);
    const size_t q = s.find('"', pos + after.size());
    return s.substr(q + 1, s.find('"', q + 1) - q - 1);
  };
  CHECK(first_key(text, "\"results\": [\n    {\n      ") == "descriptor");
  CHECK(text.find("\"schema_version\": 1") < text.find("\"results\""));
  CHECK(text.find("\"ovt_metrics\"") < text.find("\"engine_versions\""));
}

TEST_CASE("WI-3.312: JSON compact form, NaN and infinities as null, scene options from the spec",
          "[metrics][export][fast]") {
  ovt::fb::MetricsReportT rep = report(/*with_nan=*/true);
  rep.results[1]->pooled_min[0] = std::numeric_limits<double>::infinity();
  rep.results[1]->pooled_p1[0] = -std::numeric_limits<double>::infinity();
  rep.results[1]->descriptor->display_name = "nan";  // a string that spells a token stays a string
  rep.spec_json =
      R"({"distorted":"d.mp4","metrics":[{"id":"scdet","options":{"threshold":12.5,"source":"ovt_scdet"}}]})";
  const std::vector<uint8_t> buf = pack_prefixed(rep);
  ovt_Buffer out{};
  REQUIRE(ovt_metrics_export_json(buf.data(), buf.size(), /*pretty=*/0, &out) == OVT_OK);
  const std::string text = buffer_text(out);
  free_buffer(out);
  CHECK(text.find('\n') == std::string::npos);
  const nlohmann::json doc = nlohmann::json::parse(text);
  CHECK(doc.at("results")[0].at("frames")[3].at("values")[0].is_null());
  CHECK(doc.at("results")[0].at("pooled_std")[0].is_null());
  CHECK(doc.at("results")[1].at("pooled_min")[0].is_null());
  CHECK(doc.at("results")[1].at("pooled_p1")[0].is_null());
  CHECK(doc.at("results")[1].at("descriptor").at("display_name") == "nan");
  CHECK(doc.at("scenes").at("threshold") == 12.5);
  CHECK(doc.at("scenes").at("source") == "ovt_scdet");
  nlohmann::json_schema::json_validator wrapper(
      load_json(fs::path(OVT_TEST_SOURCE_DIR) / "core/schema/metrics_report.schema.json"));
  CHECK_NOTHROW(wrapper.validate(doc));

  // Without spec_json and without results: no spec, normalization or scenes key.
  ovt::fb::MetricsReportT empty;
  empty.schema_version = 1;
  const auto plain = pack_plain(empty, true);
  const nlohmann::json bare =
      nlohmann::json::parse(exporter::json_document(exporter::verify_report(plain).value(), false).value());
  CHECK_FALSE(bare.contains("spec"));
  CHECK_FALSE(bare.contains("normalization"));
  CHECK_FALSE(bare.contains("scenes"));
  CHECK(bare.at("engine_versions") == nlohmann::json::object());
  CHECK_NOTHROW(wrapper.validate(bare));
}

TEST_CASE("WI-3.312: a report whose string is not UTF-8 is OVT_E_CORRUPT from the text exporters, not from .ovtm",
          "[metrics][export][fast]") {
  // The FlatBuffers verifier does not check UTF-8. to_json refuses such a string (§6.8.1) and the JSON exporter maps
  // the refusal to OVT_E_CORRUPT instead of throwing (fuzz finding on PR #1727); the CSV tables copy descriptor.id,
  // descriptor.outputs[], map_blob_id and groups[].key into UTF-8 text (FR-VQ-014, §12.1.4), so they refuse those
  // four; the .ovtm form passes the bytes through (§9.9.3).
  const TempDir dir;
  const std::string base = (dir.path() / "bad").string();
  ovt_Buffer out{};

  SECTION("a non-UTF-8 reference_name: JSON refuses, CSV (which never copies it) and .ovtm pass") {
    ovt::fb::MetricsReportT rep = report();
    rep.reference_name = "ref-\xff\xfe.y4m";
    const std::vector<uint8_t> buf = pack_prefixed(rep);
    CHECK(ovt_metrics_export_json(buf.data(), buf.size(), 0, &out) == OVT_E_CORRUPT);
    CHECK(out.data == nullptr);
    const auto verified = exporter::verify_report(buf);
    REQUIRE(verified.has_value());
    const auto doc = exporter::json_document(verified.value(), false);
    CHECK_FALSE(doc.has_value());
    CHECK(doc.status() == OVT_E_CORRUPT);
    CHECK(doc.message().find("UTF-8") != std::string::npos);
    CHECK(exporter::csv_tables(verified.value().root()).has_value());
    CHECK(ovt_metrics_export_csv(buf.data(), buf.size(), base.c_str()) == OVT_OK);
    CHECK(ovt_metrics_export_fb(buf.data(), buf.size(), 0, &out) == OVT_OK);
    free_buffer(out);
  }
  SECTION("a non-UTF-8 string the CSV copies: both text exporters refuse, .ovtm passes") {
    const auto check = [&](const ovt::fb::MetricsReportT& rep, std::string_view field) {
      INFO(field);
      const std::vector<uint8_t> buf = pack_prefixed(rep);
      CHECK(ovt_metrics_export_csv(buf.data(), buf.size(), base.c_str()) == OVT_E_CORRUPT);
      CHECK_FALSE(fs::exists(base + "_frames.csv"));
      CHECK(ovt_metrics_export_json(buf.data(), buf.size(), 0, &out) == OVT_E_CORRUPT);
      const auto tables = exporter::csv_tables(exporter::verify_report(buf).value().root());
      CHECK_FALSE(tables.has_value());
      CHECK(tables.status() == OVT_E_CORRUPT);
      CHECK(tables.message().find("UTF-8") != std::string::npos);
      CHECK(tables.message().find(field) != std::string::npos);
      CHECK(ovt_metrics_export_fb(buf.data(), buf.size(), 0, &out) == OVT_OK);
      free_buffer(out);
    };
    ovt::fb::MetricsReportT rep = report();
    rep.results[0]->descriptor->id = "ps\xc0nr";  // an overlong form
    check(rep, "descriptor.id");
    rep = report();
    rep.results[1]->descriptor->outputs[0] = "\xed\xa0\x80";  // a surrogate
    check(rep, "descriptor.outputs[]");
    rep = report();
    rep.results[0]->frames[2]->map_blob_id = "psnr/y/\xff";
    check(rep, "frames[].map_blob_id");
    rep = report();
    rep.groups[1]->key = "scene:\xfe";
    check(rep, "groups[].key");
  }
}

// WI-3.316b acceptance test 2: a MetricsReport written to `.ovtm` and read back is byte-identical, plain or
// zstd-compressed, and a damaged file is OVT_E_CORRUPT.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("WI-3.316b AT2: an .ovtm written by the exporter reads back byte for byte, plain or zstd-compressed",
          "[metrics][export][ovtm][fast]") {
  const ovt::fb::MetricsReportT rep = report();
  const std::vector<uint8_t> prefixed = pack_prefixed(rep);
  const auto verified = exporter::verify_report(prefixed);
  REQUIRE(verified.has_value());
  SECTION("the writer's bytes at levels 0, 3 and 19 read back as the size-prefixed report") {
    for (const int level : {0, 3, 19}) {
      INFO("zstd level " << level);
      const std::vector<uint8_t> file = exporter::fb_document(verified.value(), level);
      const auto read = exporter::read_fb_document(file);
      REQUIRE(read.has_value());
      CHECK(read.value() == prefixed);
      // Twice: the same bytes (§0.7.5).
      CHECK(exporter::read_fb_document(exporter::fb_document(verified.value(), level)).value() == prefixed);
    }
  }
  SECTION("through the C export: write with ovt_metrics_export_fb, read, identical") {
    ovt_Buffer out{};
    REQUIRE(ovt_metrics_export_fb(prefixed.data(), prefixed.size(), 3, &out) == OVT_OK);
    const std::vector<uint8_t> file(out.data, out.data + out.size);
    free_buffer(out);
    CHECK(file.size() < prefixed.size());
    const auto read = exporter::read_fb_document(file);
    REQUIRE(read.has_value());
    CHECK(read.value() == prefixed);
  }
  SECTION("a plain (unprefixed) buffer reads as its size-prefixed re-packing, and that is a fixed point") {
    const auto read = exporter::read_fb_document(pack_plain(rep, true));
    REQUIRE(read.has_value());
    flatbuffers::Verifier v(read.value().data(), read.value().size());
    CHECK(ovt::fb::VerifySizePrefixedMetricsReportBuffer(v));
    const auto again = exporter::verify_report(read.value());
    REQUIRE(again.has_value());
    CHECK(exporter::fb_document(again.value(), 0) == read.value());
  }
  SECTION("damaged files are OVT_E_CORRUPT") {
    const std::vector<uint8_t> compressed = exporter::fb_document(verified.value(), 3);
    // A truncated zstd frame.
    std::vector<uint8_t> truncated(compressed.begin(),
                                   compressed.begin() + static_cast<ptrdiff_t>(compressed.size() / 2));
    auto read = exporter::read_fb_document(truncated);
    CHECK_FALSE(read.has_value());
    CHECK(read.status() == OVT_E_CORRUPT);
    // A frame whose payload is not a MetricsReport.
    ovt::cache::Compressor zstd;
    const std::vector<uint8_t> garbage(64, 0xA5);
    read = exporter::read_fb_document(zstd.compress(garbage, 3));
    CHECK_FALSE(read.has_value());
    CHECK(read.status() == OVT_E_CORRUPT);
    // A frame that states more than the reader's bound is refused before it is inflated.
    read = exporter::read_fb_document(compressed, prefixed.size() - 1);
    CHECK_FALSE(read.has_value());
    CHECK(read.status() == OVT_E_CORRUPT);
    CHECK(exporter::read_fb_document(compressed, prefixed.size()).has_value());
    // A truncated plain buffer, and the zstd magic alone.
    CHECK(exporter::read_fb_document(std::span(prefixed).first(prefixed.size() / 2)).status() == OVT_E_CORRUPT);
    const std::vector<uint8_t> magic{0x28, 0xB5, 0x2F, 0xFD};
    CHECK(exporter::read_fb_document(magic).status() == OVT_E_CORRUPT);
    CHECK(exporter::read_fb_document({}).status() == OVT_E_CORRUPT);
  }
}

TEST_CASE("WI-3.312: buffers shorter than a root offset plus identifier are OVT_E_CORRUPT, not read past",
          "[metrics][export][fast]") {
  // fuzz_metrics_export found a heap-buffer-overflow on the 1-byte input "$": BufferHasIdentifier has no length check.
  for (size_t n = 1; n <= 12; ++n) {
    std::vector<uint8_t> tiny(n, uint8_t{0x24});
    INFO("length " << n);
    CHECK_FALSE(exporter::verify_report(tiny).has_value());
    ovt_Buffer out{};
    CHECK(ovt_metrics_export_fb(tiny.data(), tiny.size(), 0, &out) == OVT_E_CORRUPT);
    CHECK(out.data == nullptr);
  }
}

TEST_CASE("WI-3.312 AT4: an export cut off before the rename leaves only the .tmp file and the old table intact",
          "[metrics][export][fast]") {
  const TempDir dir;
  const std::vector<uint8_t> buf = pack_prefixed(report());
  const std::string base = (dir.path() / "out").string();
  write_file(dir.path() / "out_frames.csv", {'o', 'l', 'd'});
  ovt::cache::set_simulated_crash_before_rename(true);
  const ovt_status st = ovt_metrics_export_csv(buf.data(), buf.size(), base.c_str());
  ovt::cache::set_simulated_crash_before_rename(false);
  CHECK(st == OVT_E_IO);
  CHECK(read_file(dir.path() / "out_frames.csv") == "old");  // the previous table is untouched
  CHECK(fs::exists(dir.path() / "out_frames.csv.tmp"));
  CHECK_FALSE(fs::exists(dir.path() / "out_summary.csv"));
  CHECK_FALSE(fs::exists(dir.path() / "out_summary.csv.tmp"));
  // The same export, uninterrupted, replaces the old table and removes the temporary.
  REQUIRE(ovt_metrics_export_csv(buf.data(), buf.size(), base.c_str()) == OVT_OK);
  CHECK_FALSE(fs::exists(dir.path() / "out_frames.csv.tmp"));
  CHECK(read_file(dir.path() / "out_frames.csv").starts_with("decode_index,"));
  // An unwritable directory is OVT_E_IO.
  CHECK(ovt_metrics_export_csv(buf.data(), buf.size(), "/nonexistent/dir/out") == OVT_E_IO);
}

TEST_CASE("WI-3.312: JobSpec group_by is an array of type, tid and scene", "[metrics][jobspec][fast]") {
  const auto all = parse_job_spec(R"({"distorted":"d.mp4","group_by":["scene","type","tid","type"]})");
  REQUIRE(all.has_value());
  CHECK(all.value().group_by == (pool::kGroupByType | pool::kGroupByTid | pool::kGroupByScene));
  const auto none = parse_job_spec(R"({"distorted":"d.mp4","group_by":[]})");
  REQUIRE(none.has_value());
  CHECK(none.value().group_by == 0);
  CHECK(parse_job_spec(R"({"distorted":"d.mp4"})").value().group_by == 0);

  std::vector<JobSpecDiagnostic> diags;
  const auto comma = parse_job_spec(R"({"distorted":"d.mp4","group_by":"type,tid"})", diags);
  REQUIRE_FALSE(comma.has_value());
  CHECK(comma.status() == OVT_E_INVALID_ARG);
  REQUIRE(diags.size() == 1);
  CHECK(diags[0].code == "VQ-JOB-0001");
  CHECK(diags[0].message == R"(JobSpec field group_by: must be an array of "type", "tid", "scene")");
  diags.clear();
  const auto bad = parse_job_spec(R"({"distorted":"d.mp4","group_by":["type","frames"]})", diags);
  REQUIRE_FALSE(bad.has_value());
  REQUIRE(diags.size() == 1);
  CHECK(diags[0].message.starts_with("JobSpec field group_by[1]: "));
  diags.clear();
  const auto notstr = parse_job_spec(R"({"distorted":"d.mp4","group_by":[3]})", diags);
  REQUIRE_FALSE(notstr.has_value());
  CHECK(diags.at(0).message.starts_with("JobSpec field group_by[0]: "));
}

TEST_CASE("WI-3.312 AT3: an unknown metric id is VQ-JOB-0002 naming the available ids", "[metrics][jobspec][fast]") {
  const std::vector<std::string> ids = {"psnr", "ssim", "vmaf"};
  std::vector<JobSpecDiagnostic> diags;
  const auto r = parse_job_spec(R"({"distorted":"d.mp4","metrics":["nosuch"]})", diags, ids);
  REQUIRE_FALSE(r.has_value());
  CHECK(r.status() == OVT_E_INVALID_ARG);
  REQUIRE(diags.size() == 1);
  CHECK(diags[0].code == "VQ-JOB-0002");
  CHECK(diags[0].message == "unknown metric id nosuch; available: psnr, ssim, vmaf");
  CHECK(r.message() == "VQ-JOB-0002 unknown metric id nosuch; available: psnr, ssim, vmaf");
  // Known ids pass; without the id list no check is made (ovt_metrics_job_create leaves it to Probing).
  diags.clear();
  CHECK(parse_job_spec(R"({"distorted":"d.mp4","metrics":["ssim",{"id":"psnr"}]})", diags, ids).has_value());
  CHECK(parse_job_spec(R"({"distorted":"d.mp4","metrics":["nosuch"]})", diags).has_value());
  CHECK(diags.empty());
  // A field error is VQ-JOB-0001 with the registry text.
  const auto bad = parse_job_spec(R"({"distorted":"d.mp4","subsample":0})", diags, ids);
  REQUIRE_FALSE(bad.has_value());
  REQUIRE(diags.size() == 1);
  CHECK(diags[0].code == "VQ-JOB-0001");
  CHECK(diags[0].message == "JobSpec field subsample: must be an integer >= 1");
  diags.clear();
  CHECK_FALSE(parse_job_spec("{", diags).has_value());
  CHECK(diags.at(0).message.starts_with("JobSpec field <root>: not valid JSON"));
}

namespace {

// `frames` 16x16 4:2:0 frames: luma `base + k`, chroma 128.
std::vector<uint8_t> yuv420(uint32_t frames, uint32_t base) {
  std::vector<uint8_t> out;
  for (uint32_t k = 0; k < frames; ++k) {
    out.insert(out.end(), 256, static_cast<uint8_t>(base + k));
    out.insert(out.end(), 128, 128);
  }
  return out;
}

class TempInput {
 public:
  TempInput(const std::string& ext, const std::vector<uint8_t>& bytes) {
    static int counter = 0;
    path_ = fs::temp_directory_path() /
            ("ovt_metrics_export_in_" + std::to_string(std::random_device{}()) + "_" + std::to_string(++counter) + ext);
    write_file(path_, bytes);
  }
  TempInput(const TempInput&) = delete;
  TempInput& operator=(const TempInput&) = delete;
  TempInput(TempInput&&) = delete;
  TempInput& operator=(TempInput&&) = delete;
  ~TempInput() {
    std::error_code ec;
    fs::remove(path_, ec);
  }
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  fs::path path_;
};

PluginRegistry::Options no_files() {
  PluginRegistry::Options o;
  o.ovt_metric_path = std::string();
  o.ovt_plugin_path = std::string();
  o.defaults = std::vector<std::string>{};
  return o;
}

std::string fixture(const char* name) {
  return (fs::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/metrics_job" / name).string();
}

}  // namespace

TEST_CASE("WI-3.312: the job fills MetricsReport.groups scene rows from a raw pair and the report carries spec_json",
          "[metrics][export][job][run][fast]") {
  // Frames 0..4 around luma 60, frames 5..9 around luma 200: one scdet cut at 5 (§9.8.2).
  std::vector<uint8_t> bytes = yuv420(5, 60);
  const std::vector<uint8_t> second = yuv420(5, 200);
  bytes.insert(bytes.end(), second.begin(), second.end());
  const TempInput ref(".yuv", bytes);
  const TempInput dist(".yuv", bytes);
  SECTION("MetricJob::groups(): scene rows; type and tid rows need a StreamIndex, which a raw input has not") {
    ovt::jobs::Pool pool{1};
    PluginRegistry registry{no_files()};
    register_builtin_kernels(registry);
    JobSpec spec;
    spec.ref_path = ref.path();
    spec.ref_raw_format = "16x16:yuv420p:25";
    spec.dist_path = dist.path();
    spec.dist_raw_format = "16x16:yuv420p:25";
    spec.metrics.push_back({"psnr", "{}"});
    spec.metrics.push_back({"ssim", "{}"});
    spec.group_by = pool::kGroupByType | pool::kGroupByTid | pool::kGroupByScene;
    auto job = MetricJob::create(spec, pool, {}, registry);
    REQUIRE(job->run(nullptr) == OVT_OK);
    REQUIRE(job->results().size() == 2);
    const auto& groups = job->groups();
    REQUIRE(groups.size() == 4);  // two scenes × two results
    CHECK(groups[0]->key == "scene:0");
    CHECK(groups[0]->result_index == 0);
    CHECK(groups[0]->frame_count == 5);
    CHECK(groups[1]->key == "scene:1");
    CHECK(groups[1]->frame_count == 5);
    CHECK(groups[2]->result_index == 1);
    CHECK(groups[3]->key == "scene:1");
    REQUIRE(groups[0]->pooled_mean.size() == job->results()[0].pooled_mean.size());
    // Identical inputs: every PSNR is the kernel's cap, so the scene mean equals the overall mean.
    CHECK(groups[0]->pooled_mean[0] == Catch::Approx(job->results()[0].pooled_mean[0]));
  }
  SECTION("ovt_metrics_job_results writes groups and spec_json; the exporters show them") {
    const std::string spec_json = R"({"reference":")" + ref.path() + R"(","ref_raw_format":"16x16:yuv420p:25",)" +
                                  R"("distorted":")" + dist.path() + R"(","dist_raw_format":"16x16:yuv420p:25",)" +
                                  R"("metrics":["psnr"],"group_by":["scene","tid"]})";
    ovt_MetricsJob* job = nullptr;
    REQUIRE(ovt_metrics_job_create(spec_json.c_str(), nullptr, nullptr, &job) == OVT_OK);
    REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
    ovt_Buffer report{};
    REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
    ovt_metrics_job_release(job);
    const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data);
    REQUIRE(r->groups() != nullptr);
    CHECK(r->groups()->size() == 2);  // scene:0, scene:1; no tid rows without an index
    CHECK(r->groups()->Get(1)->key()->str() == "scene:1");
    REQUIRE(r->spec_json() != nullptr);
    CHECK(r->spec_json()->str() == spec_json);

    // The size-prefixed job report is what the exporters take.
    const auto verified = exporter::verify_report(std::span<const uint8_t>(report.data, report.size));
    REQUIRE(verified.has_value());
    CHECK(verified.value().size_prefixed);
    CHECK(verified.value().root().spec_json()->str() == spec_json);

    const TempDir dir;
    const std::string base = (dir.path() / "job").string();
    REQUIRE(ovt_metrics_export_csv(report.data, report.size, base.c_str()) == OVT_OK);
    const auto rows = parse_csv(read_file(dir.path() / "job_summary.csv"));
    const size_t components = r->results()->Get(0)->pooled_mean()->size();
    CHECK(rows.size() == 1 + 3 * components);  // all + two scenes
    CHECK(rows.at(1 + components).at(0) == "scene:0");
    CHECK(rows.at(1 + components).at(3) == "5");
    // WI-3.312c AT2: a raw input has no StreamIndex, so frame_type, temporal_id and pts_seconds stay Unknown, 0, empty.
    const auto frames = parse_csv(read_file(dir.path() / "job_frames.csv"));
    REQUIRE(frames.size() > 1);
    CHECK(frames[1][2] == "Unknown");
    CHECK(frames[1][3] == "0");
    CHECK(frames[1][4].empty());

    // The §9.9.2 document of the same report: `spec` is spec_json re-parsed, `groups` the two scene rows, and the
    // raw pair's NaN pts is null; the whole validates against the hand-written schema.
    ovt_Buffer json{};
    REQUIRE(ovt_metrics_export_json(report.data, report.size, /*pretty=*/0, &json) == OVT_OK);
    const nlohmann::json doc = nlohmann::json::parse(buffer_text(json));
    free_buffer(json);
    CHECK(doc.at("spec") == nlohmann::json::parse(spec_json));
    CHECK(doc.at("spec").at("group_by") == nlohmann::json::array({"scene", "tid"}));
    CHECK(doc.at("groups").size() == 2);
    CHECK(doc.at("groups")[1].at("key") == "scene:1");
    CHECK(doc.at("scenes").at("cuts") == nlohmann::json::array({5}));
    CHECK(doc.at("results")[0].at("frames")[0].at("frame_type") == "Unknown");
    CHECK(doc.at("results")[0].at("frames")[0].at("pts_seconds").is_null());
    CHECK(doc.at("engine_versions").contains("ovt"));
    nlohmann::json_schema::json_validator wrapper(
        load_json(fs::path(OVT_TEST_SOURCE_DIR) / "core/schema/metrics_report.schema.json"));
    CHECK_NOTHROW(wrapper.validate(doc));
    free_buffer(report);
  }
}

TEST_CASE("WI-3.312: a coded distorted input gives type and tid rows from its StreamIndex",
          "[metrics][export][job][run][fast]") {
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_files()};
  register_builtin_kernels(registry);
  JobSpec spec;
  spec.ref_path = fixture("ref_h264.mp4");
  spec.dist_path = fixture("dist_h264.mp4");
  spec.metrics.push_back({"psnr", "{}"});
  spec.group_by = pool::kGroupByType | pool::kGroupByTid;
  auto job = MetricJob::create(spec, pool, {}, registry);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const auto& groups = job->groups();
  REQUIRE_FALSE(groups.empty());
  uint32_t type_frames = 0;
  uint32_t tid_frames = 0;
  bool has_type_i = false;
  for (const auto& g : groups) {
    INFO(g->key);
    CHECK(g->result_index == 0);
    if (g->key.starts_with("type:")) {
      type_frames += g->frame_count;
      has_type_i = has_type_i || g->key == "type:I";
    } else {
      CHECK(g->key.starts_with("tid:"));
      tid_frames += g->frame_count;
    }
  }
  // Every scored frame has a type and a temporal id, so the rows partition the frames.
  CHECK(type_frames == job->results()[0].frames.size());
  CHECK(tid_frames == job->results()[0].frames.size());
  CHECK(has_type_i);

  // WI-3.312c AT1: each FrameScore carries the distorted picture's type, temporal id and pts from the StreamIndex,
  // and the CSV columns 3–5 show them.
  const auto& frames = job->results()[0].frames;
  bool first_is_i = false;
  for (size_t k = 0; k < frames.size(); ++k) {
    const ovt::fb::FrameScoreT& f = *frames[k];
    INFO("frame " << k);
    CHECK(f.frame_type != ovt::fb::FrameType::Unknown);
    CHECK_FALSE(std::isnan(f.pts_seconds));
    REQUIRE(f.frame != nullptr);
    // 25 fps; the fixture's first presentation time is 0.08 s (a two-frame reordering delay in the container).
    CHECK(f.pts_seconds == Catch::Approx(0.08 + static_cast<double>(f.frame->display_index()) / 25.0));
    first_is_i = first_is_i || (f.frame->display_index() == 0 && f.frame_type == ovt::fb::FrameType::I);
  }
  CHECK(first_is_i);
  ovt::fb::MetricsReportT rep;
  rep.results.emplace_back(std::make_unique<ovt::fb::MetricsResultT>(job->results()[0]));
  const std::vector<uint8_t> buf = pack_prefixed(rep);
  const TempDir dir;
  const std::string base = (dir.path() / "coded").string();
  REQUIRE(ovt_metrics_export_csv(buf.data(), buf.size(), base.c_str()) == OVT_OK);
  const auto rows = parse_csv(read_file(dir.path() / "coded_frames.csv"));
  REQUIRE(rows.size() > 1);
  CHECK(rows[1][0] == std::to_string(frames[0]->frame->decode_index()));
  CHECK(rows[1][2] == ovt::fb::EnumNameFrameType(frames[0]->frame_type));
  CHECK(rows[1][3] == std::to_string(frames[0]->temporal_id));
  CHECK(rows[1][4] == "0.080000");
}
