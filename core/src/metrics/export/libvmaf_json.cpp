// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The libvmaf-compatible JSON exporter of chapter 9 §9.5.8 (WI-3.310a): ovt_metrics_export_vmaf_json and
// exporter::vmaf_json_document (export.h). The document has the layout libvmaf 3.x's vmaf_write_output(...,
// VMAF_OUTPUT_FORMAT_JSON) writes (libvmaf/src/output.c): `version`, `fps`, `frames[].frameNum`,
// `frames[].metrics.{<name>: value}`, `pooled_metrics.{<name>: {min, max, mean, harmonic_mean}}` and
// `aggregate_metrics`, numbers as `%.6f` and every non-finite value as null. Only the results the libvmaf host
// produced appear (engine "libvmaf <version>", §9.5.8 exporter contract, #2107): an OVT kernel under a libvmaf-looking
// name would break the §9.5.7 rule that every common key is equal at `%.6f`.
//
// Key names are the ones libvmaf's feature collector uses when a model is loaded under its OVT id as its name
// (`vmaf --model version=<version>:name=<id>`): a model's score is keyed by the id (`vmaf`, `vmaf_neg`, `vmaf_4k`;
// the default run's `vmaf` needs no name), a bootstrap collection's four values by `<id>_bagging`, `<id>_ci_p95_lo`,
// `<id>_ci_p95_hi` and `<id>_stddev` (libvmaf: `<collection name>_<suffix>`), and every other output
// (`integer_adm2`, `psnr_y`, `float_ssim`, `cambi`, ...) by the name the host already records in descriptor.outputs,
// which is libvmaf's JSON alias. `frameNum` is the distorted display index, so a subsampled run writes 0, 3, 6, ...
// as libvmaf does (WI-3.310 Notes). The pooled `min`, `mean` and `harmonic_mean` are the report's own §9.8.1
// statistics (pooled_min, pooled_mean, pooled_harmonic, which WI-3.311 AT1 pins to libvmaf's pooling); `max`, which
// the schema does not store, is computed over the scored frames. `fps` is the reference frame rate recorded in
// results[].normalization (`applied.ref.fps`), null when absent; `version` is libvmaf's, from the engine string.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "metrics/export/export.h"
#include "ovt/cxx/model/json.hpp"
#include "ovt/cxx/result.hpp"
#include "ovt/metrics.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace ovt::metrics::exporter {

namespace {

constexpr std::string_view kLibvmafEngine = "libvmaf ";

// One output column of a selected result: its libvmaf key and where its values live.
struct Column {
  std::string key;
  const ovt::fb::MetricsResult* result = nullptr;
  size_t index = 0;  // position in FrameScore.values / the pooled vectors
};

// Model results (score first, a `vmaf` or `bagging` output) go before feature results (#2107 ruling).
bool is_model(const ovt::fb::MetricsResult& r) {
  const auto* outputs = r.descriptor()->outputs();
  if (outputs == nullptr || outputs->empty()) {
    return false;
  }
  const std::string_view first = outputs->Get(0)->string_view();
  return first == "vmaf" || first == "bagging";
}

// The libvmaf key of output `i` of a selected result (see the file comment).
std::string key_of(const ovt::fb::MetricsResult& r, size_t i) {
  const std::string_view id = r.descriptor()->id() != nullptr ? r.descriptor()->id()->string_view() : "";
  const std::string_view name = r.descriptor()->outputs()->Get(static_cast<flatbuffers::uoffset_t>(i))->string_view();
  if (!is_model(r)) {
    return std::string(name);
  }
  const std::string_view first = r.descriptor()->outputs()->Get(0)->string_view();
  if (first == "bagging") {
    return std::string(id) + "_" + std::string(name);  // vmaf_b_bagging, vmaf_b_ci_p95_lo, ...
  }
  return i == 0 ? std::string(id) : std::string(name);
}

// The columns of the report's libvmaf results, models first, each in descriptor.outputs order; a key that two
// results share keeps the first (libvmaf computes a shared feature once). OVT_E_CORRUPT for an output name or id that
// is not UTF-8 (FR-VQ-014; the FlatBuffers verifier does not check encodings).
Result<std::vector<Column>> select_columns(const ovt::fb::MetricsReport& report) {
  std::vector<const ovt::fb::MetricsResult*> selected;
  if (report.results() != nullptr) {
    for (const ovt::fb::MetricsResult* r : *report.results()) {
      // §9.5.8 exporter contract (#2107 ruling, spec rc159): only results of the libvmaf host appear in this file
      // (its models and features of §9.5.3); OVT's own kernels never do, not even under a libvmaf name.
      if (r->engine() != nullptr && r->engine()->string_view().starts_with(kLibvmafEngine) &&
          r->descriptor() != nullptr && r->descriptor()->outputs() != nullptr) {
        selected.push_back(r);
      }
    }
  }
  std::stable_partition(selected.begin(), selected.end(), [](const ovt::fb::MetricsResult* r) { return is_model(*r); });
  std::vector<Column> columns;
  for (const ovt::fb::MetricsResult* r : selected) {
    // The engine string supplies the file's "version"; append_string would throw on bytes that are not UTF-8.
    if (!model::is_utf8(r->engine()->string_view())) {
      return Result<std::vector<Column>>::error(OVT_E_CORRUPT, "vmaf-json: engine is not UTF-8");
    }
    if (r->descriptor()->id() != nullptr && !model::is_utf8(r->descriptor()->id()->string_view())) {
      return Result<std::vector<Column>>::error(OVT_E_CORRUPT, "vmaf-json: descriptor.id is not UTF-8");
    }
    for (size_t i = 0; i < r->descriptor()->outputs()->size(); ++i) {
      if (!model::is_utf8(r->descriptor()->outputs()->Get(static_cast<flatbuffers::uoffset_t>(i))->string_view())) {
        return Result<std::vector<Column>>::error(OVT_E_CORRUPT, "vmaf-json: descriptor.outputs[] is not UTF-8");
      }
      Column c{key_of(*r, i), r, i};
      if (std::none_of(columns.begin(), columns.end(), [&](const Column& o) { return o.key == c.key; })) {
        columns.push_back(std::move(c));
      }
    }
  }
  return Result<std::vector<Column>>::ok(std::move(columns));
}

// `%.6f`, or null for NaN and the infinities (libvmaf's fpclassify switch).
void append_number(std::string& out, double v) {
  if (!std::isfinite(v)) {
    out.append("null");
    return;
  }
  std::array<char, 64> buf{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): the format libvmaf fixes
  const int n = std::snprintf(buf.data(), buf.size(), "%.6f", v);
  if (n > 0) {
    out.append(buf.data(), std::min(static_cast<std::size_t>(n), buf.size() - 1));
  }
}

// A JSON string literal (quotes and escapes included).
void append_string(std::string& out, std::string_view s) {
  out.append(nlohmann::json(s).dump());
}

// The value of column `c` of `frame`, or NaN when the frame has fewer values.
double value_of(const Column& c, const ovt::fb::FrameScore& frame) {
  const auto* values = frame.values();
  if (values == nullptr || c.index >= values->size()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return values->Get(static_cast<flatbuffers::uoffset_t>(c.index));
}

double pooled_at(const flatbuffers::Vector<double>* v, size_t i) {
  if (v == nullptr || i >= v->size()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return v->Get(static_cast<flatbuffers::uoffset_t>(i));
}

// `applied.ref.fps` of a result's normalization JSON, or NaN.
double reference_fps(const ovt::fb::MetricsResult& r) {
  if (r.normalization() == nullptr) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  const nlohmann::json n = nlohmann::json::parse(r.normalization()->string_view(), nullptr, false);
  if (!n.is_object()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  const auto applied = n.find("applied");
  if (applied == n.end() || !applied->is_object()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  const auto ref = applied->find("ref");
  if (ref == applied->end() || !ref->is_object()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  const auto fps = ref->find("fps");
  return fps != ref->end() && fps->is_number() ? fps->get<double>() : std::numeric_limits<double>::quiet_NaN();
}

// Every scored distorted frame of the selected results by display index → the FrameScore each column's result
// holds for it (null where that result did not score the frame).
using FrameRows = std::map<int32_t, std::vector<const ovt::fb::FrameScore*>>;

FrameRows collect_frames(std::span<const Column> columns) {
  FrameRows frames;
  for (size_t c = 0; c < columns.size(); ++c) {
    const ovt::fb::MetricsResult& r = *columns[c].result;
    if (r.frames() == nullptr) {
      continue;
    }
    for (const ovt::fb::FrameScore* f : *r.frames()) {
      if (f->frame() == nullptr) {
        continue;
      }
      auto& row = frames[f->frame()->display_index()];
      if (row.empty()) {
        row.assign(columns.size(), nullptr);
      }
      if (row[c] == nullptr) {
        row[c] = f;
      }
    }
  }
  return frames;
}

// `"version":"<libvmaf version>","fps":<%.2f or null>`.
void append_header(std::string& out, const ovt::fb::MetricsResult& first) {
  out.append(R"("version":)");
  append_string(out, first.engine()->string_view().substr(kLibvmafEngine.size()));
  out.append(R"(,"fps":)");
  const double fps = reference_fps(first);
  if (!std::isfinite(fps)) {
    out.append("null");
    return;
  }
  std::array<char, 64> buf{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): libvmaf writes fps with %.2f
  const int n = std::snprintf(buf.data(), buf.size(), "%.2f", fps);
  out.append(buf.data(), n > 0 ? std::min(static_cast<std::size_t>(n), buf.size() - 1) : 0);
}

// The `frames` array; `max` receives the largest finite value of every column (NaN when there is none).
void append_frames(std::string& out, std::span<const Column> columns, const FrameRows& frames,
                   std::vector<double>& max) {
  out.append(R"("frames":[)");
  bool first_frame = true;
  for (const auto& [display_index, row] : frames) {
    out.append(first_frame ? "" : ",");
    first_frame = false;
    out.append(R"({"frameNum":)");
    out.append(std::to_string(display_index));
    out.append(R"(,"metrics":{)");
    bool first_key = true;
    for (size_t c = 0; c < columns.size(); ++c) {
      if (row[c] == nullptr) {
        continue;  // this result did not score the frame: the key is omitted
      }
      const double v = value_of(columns[c], *row[c]);
      if (std::isfinite(v) && (std::isnan(max[c]) || v > max[c])) {
        max[c] = v;
      }
      out.append(first_key ? "" : ",");
      first_key = false;
      append_string(out, columns[c].key);
      out.push_back(':');
      append_number(out, v);
    }
    out.append("}}");
  }
  out.push_back(']');
}

// The `pooled_metrics` object: libvmaf's four methods per key, in output.c's order.
void append_pooled(std::string& out, std::span<const Column> columns, std::span<const double> max) {
  out.append(R"("pooled_metrics":{)");
  for (size_t c = 0; c < columns.size(); ++c) {
    const Column& col = columns[c];
    out.append(c == 0 ? "" : ",");
    append_string(out, col.key);
    out.append(R"(:{"min":)");
    append_number(out, pooled_at(col.result->pooled_min(), col.index));
    out.append(R"(,"max":)");
    append_number(out, max[c]);
    out.append(R"(,"mean":)");
    append_number(out, pooled_at(col.result->pooled_mean(), col.index));
    out.append(R"(,"harmonic_mean":)");
    append_number(out, pooled_at(col.result->pooled_harmonic(), col.index));
    out.push_back('}');
  }
  out.push_back('}');
}

}  // namespace

Result<std::string> vmaf_json_document(const VerifiedReport& report_buffer) {
  auto columns = select_columns(report_buffer.root());
  if (!columns) {
    return Result<std::string>::error(columns.status(), columns.message());
  }
  if (columns.value().empty()) {
    return Result<std::string>::error(OVT_E_UNSUPPORTED, "vmaf-json: the report has no libvmaf result");
  }
  const FrameRows frames = collect_frames(columns.value());
  std::vector<double> max(columns.value().size(), std::numeric_limits<double>::quiet_NaN());

  std::string out;
  out.reserve(256 + frames.size() * columns.value().size() * 32);
  out.push_back('{');
  append_header(out, *columns.value().front().result);
  out.push_back(',');
  append_frames(out, columns.value(), frames, max);
  out.push_back(',');
  append_pooled(out, columns.value(), max);
  out.append(R"(,"aggregate_metrics":{}})");
  return Result<std::string>::ok(std::move(out));
}

}  // namespace ovt::metrics::exporter

extern "C" {

OVT_API ovt_status ovt_metrics_export_vmaf_json(const void* report_fb, size_t report_size, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (report_fb == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  return ovt::api::guarded("metrics", [&]() -> ovt_status {
    const std::span<const uint8_t> buf(static_cast<const uint8_t*>(report_fb), report_size);
    const auto report = ovt::metrics::exporter::verify_report(buf);
    if (!report) {
      ovt::api::set_last_error("API-0003", report.message(), "chapter 9 §9.5.8");
      return report.status();
    }
    const auto text = ovt::metrics::exporter::vmaf_json_document(report.value());
    if (!text) {
      ovt::api::set_last_error("API-0003", text.message(), "chapter 9 §9.5.8");
      return text.status();
    }
    return ovt::api::make_buffer(text.value(), out);
  });
}

}  // extern "C"
