// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The JSON exporter of chapter 9 §9.9.2 (WI-3.312 step 3): ovt_metrics_export_json and exporter::json_document
// (export.h). The document is the reflection-based JSON of the MetricsReport (ovt::model::to_json, WI-0.088: keys
// in schema order) wrapped with the job metadata the report carries (the §9.9.2 wrapper rules, spec-question #1621):
// `spec` is the report's spec_json re-parsed, `groups` is the report's top-level vector, `engine_versions` comes
// from ovt_version and the engine strings, `normalization` and `scenes` from the first result, and NaN and the
// infinities print as null (JSON has no spelling for them and the schema types them as numbers).

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "metrics/export/export.h"
#include "ovt/cxx/model/json.hpp"
#include "ovt/cxx/model/schema_id.hpp"
#include "ovt/cxx/result.hpp"
#include "ovt/metrics.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace ovt::metrics::exporter {

namespace {

using json = nlohmann::ordered_json;

// to_json with strict_numbers = false writes NaN and the infinities as the bare tokens nan, inf and -inf (§6.8.1),
// which can only stand where a number stands; replacing them outside string literals is exact, unlike a pass over
// parsed values, where a string field holding the text "nan" could not be told from a number.
std::string nulls_for_non_finite(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool in_string = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (in_string) {
      out.push_back(c);
      if (c == '\\' && i + 1 < text.size()) {
        out.push_back(text[++i]);
      } else if (c == '"') {
        in_string = false;
      }
      continue;
    }
    if (c == '"') {
      in_string = true;
      out.push_back(c);
      continue;
    }
    const std::string_view rest = text.substr(i);
    for (const std::string_view token : {std::string_view("-inf"), std::string_view("inf"), std::string_view("nan")}) {
      if (rest.starts_with(token)) {
        out.append("null");
        i += token.size() - 1;
        goto next;  // NOLINT(cppcoreguidelines-avoid-goto,hicpp-avoid-goto): one token consumed
      }
    }
    out.push_back(c);
  next:;
  }
  return out;
}

// "ovt 0.3.0+gabc" → "0.3.0+gabc"; "libvmaf 3.0.0" → ("libvmaf", "3.0.0"); a string without a space → (s, "").
std::pair<std::string, std::string> split_engine(std::string_view s) {
  const auto space = s.find(' ');
  if (space == std::string_view::npos) {
    return {std::string(s), std::string()};
  }
  return {std::string(s.substr(0, space)), std::string(s.substr(space + 1))};
}

json engine_versions(const json& report) {
  json out = json::object();
  if (const auto v = report.find("ovt_version"); v != report.end() && v->is_string()) {
    out["ovt"] = split_engine(v->get_ref<const std::string&>()).second;
  }
  if (const auto results = report.find("results"); results != report.end() && results->is_array()) {
    for (const auto& r : *results) {
      if (const auto e = r.find("engine"); e != r.end() && e->is_string()) {
        const auto [name, version] = split_engine(e->get_ref<const std::string&>());
        if (!name.empty() && !out.contains(name)) {
          out[name] = version;
        }
      }
    }
  }
  return out;
}

// The parsed text, or null when it is not a JSON object.
json object_or_null(std::string_view text) {
  const json parsed = json::parse(text, nullptr, false);
  return parsed.is_object() ? parsed : json();
}

// `{"cuts": [first frame of every segment but the first], "segments": [...]}` plus the scene options of the spec.
json scenes_of(const json& first_result, const json& spec) {
  const auto segments = first_result.find("scenes");
  if (segments == first_result.end() || !segments->is_array() || segments->empty()) {
    return {};
  }
  json out = json::object();
  json cuts = json::array();
  for (std::size_t i = 1; i < segments->size(); ++i) {
    if (const auto f = (*segments)[i].find("first_display_index"); f != (*segments)[i].end()) {
      cuts.push_back(*f);
    }
  }
  out["cuts"] = std::move(cuts);
  out["segments"] = *segments;
  // "scene.threshold" / "scene.source" (§9.8.2): a top-level "scene" object of the spec, or the options of a
  // metrics[] entry with id "scene" or "scdet".
  const json* scene = nullptr;
  if (const auto s = spec.find("scene"); s != spec.end() && s->is_object()) {
    scene = &*s;
  } else if (const auto metrics = spec.find("metrics"); metrics != spec.end() && metrics->is_array()) {
    for (const auto& m : *metrics) {
      if (m.is_object() && m.contains("id") && (m["id"] == "scene" || m["id"] == "scdet") && m.contains("options") &&
          m["options"].is_object()) {
        scene = &m["options"];
      }
    }
  }
  if (scene != nullptr) {
    if (const auto t = scene->find("threshold"); t != scene->end() && t->is_number()) {
      out["threshold"] = *t;
    }
    if (const auto s = scene->find("source"); s != scene->end() && s->is_string()) {
      out["source"] = *s;
    }
  }
  return out;
}

}  // namespace

Result<std::string> json_document(const VerifiedReport& report_buffer, bool pretty) {
  model::JsonOptions options;
  options.compact = true;
  options.strict_numbers = false;
  const std::vector<uint8_t> plain = report_buffer.plain();
  std::string reflected;
  try {
    reflected = model::to_json(plain, model::SchemaId::Metrics, "ovt.fb.MetricsReport", options);
  } catch (const std::invalid_argument& e) {
    // The FlatBuffers verifier accepted the buffer, so this is a string that is not UTF-8 (§6.8.1) or a buffer
    // past to_json's work cap: not a report this exporter can print.
    return Result<std::string>::error(OVT_E_CORRUPT, std::string("metrics export: ") + e.what());
  }
  json report = json::parse(nulls_for_non_finite(reflected));

  json doc = json::object();
  doc["ovt_metrics"] = 1;
  doc["engine_versions"] = engine_versions(report);
  json spec;
  if (const auto s = report.find("spec_json");
      s != report.end() && s->is_string() && !s->get_ref<const std::string&>().empty()) {
    spec = object_or_null(s->get_ref<const std::string&>());
    if (spec.is_object()) {
      doc["spec"] = spec;
    }
  }
  json normalization;
  json scenes;
  if (const auto results = report.find("results");
      results != report.end() && results->is_array() && !results->empty()) {
    const json& first = (*results)[0];
    if (const auto n = first.find("normalization"); n != first.end() && n->is_string()) {
      normalization = object_or_null(n->get_ref<const std::string&>());
    }
    scenes = scenes_of(first, spec.is_object() ? spec : json::object());
  }
  if (normalization.is_object()) {
    doc["normalization"] = std::move(normalization);
  }
  // The reflected report's own keys in schema order, `results` and `groups` among them.
  for (const auto& [key, value] : report.items()) {
    if (key != "spec_json") {
      doc[key] = value;
    }
  }
  if (scenes.is_object()) {
    doc["scenes"] = std::move(scenes);
  }
  std::string text = pretty ? doc.dump(2) : doc.dump();
  if (pretty) {
    text.push_back('\n');
  }
  return Result<std::string>::ok(std::move(text));
}

}  // namespace ovt::metrics::exporter

extern "C" {

OVT_API ovt_status ovt_metrics_export_json(const void* report_fb, size_t report_size, int pretty,
                                           ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (report_fb == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  return ovt::api::guarded("metrics", [&]() -> ovt_status {
    const std::span<const uint8_t> buf(static_cast<const uint8_t*>(report_fb), report_size);
    const auto report = ovt::metrics::exporter::verify_report(buf);
    if (!report) {
      ovt::api::set_last_error("API-0003", report.message(), "chapter 9 §9.9.2");
      return report.status();
    }
    const auto text = ovt::metrics::exporter::json_document(report.value(), pretty != 0);
    if (!text) {
      ovt::api::set_last_error("API-0003", text.message(), "chapter 9 §9.9.2");
      return text.status();
    }
    return ovt::api::make_buffer(text.value(), out);
  });
}

}  // extern "C"
