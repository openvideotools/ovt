// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "metrics/host/run_id.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <iterator>
#include <utility>

#include <nlohmann/json.hpp>

#include "index/source_hash.h"

namespace ovt::metrics {

namespace {

std::string hex_of(std::span<const uint8_t> bytes) {
  std::string hex;
  hex.reserve(bytes.size() * 2);
  for (const uint8_t b : bytes) {
    std::array<char, 3> h{};
    (void)std::snprintf(h.data(), h.size(), "%02x", static_cast<unsigned>(b));
    hex += h.data();
  }
  return hex;
}

// A JSON text as a value; a text that does not parse stays a string, so the document is still deterministic.
nlohmann::json value_of(const std::string& text) {
  const nlohmann::json v = nlohmann::json::parse(text, nullptr, false);
  return v.is_discarded() ? nlohmann::json(text) : v;
}

}  // namespace

std::string run_id_document(const JobSpec& spec, std::span<const uint8_t> ref_hash,
                            const std::vector<std::vector<uint8_t>>& dist_hashes, std::vector<std::string> engines) {
  std::sort(engines.begin(), engines.end());
  engines.erase(std::unique(engines.begin(), engines.end()), engines.end());

  nlohmann::json doc = nlohmann::json::object();
  doc["dist"] = nlohmann::json::array();
  for (const auto& h : dist_hashes) {
    doc["dist"].push_back(hex_of(h));
  }
  doc["engines"] = engines;
  doc["ref"] = ref_hash.empty() ? nlohmann::json(nullptr) : nlohmann::json(hex_of(ref_hash));

  nlohmann::json s = nlohmann::json::object();
  s["ref_track"] = spec.ref_track;
  s["dist_track"] = spec.dist_track;
  s["ref_raw_format"] = spec.ref_raw_format ? nlohmann::json(*spec.ref_raw_format) : nlohmann::json(nullptr);
  s["dist_raw_format"] = spec.dist_raw_format ? nlohmann::json(*spec.dist_raw_format) : nlohmann::json(nullptr);
  s["metrics"] = nlohmann::json::array();
  for (const MetricRequest& m : spec.metrics) {
    s["metrics"].push_back({{"id", m.id}, {"options", value_of(m.options_json)}});
  }
  s["normalization_json"] = value_of(spec.normalization_json);
  s["subsample"] = spec.subsample;
  s["frame_begin"] = spec.frame_begin ? nlohmann::json(*spec.frame_begin) : nlohmann::json(nullptr);
  s["frame_end"] = spec.frame_end ? nlohmann::json(*spec.frame_end) : nlohmann::json(nullptr);
  doc["spec"] = std::move(s);
  return doc.dump();  // nlohmann::json keeps keys sorted; dump() adds no whitespace
}

std::string run_id(const JobSpec& spec, std::span<const uint8_t> ref_hash,
                   const std::vector<std::vector<uint8_t>>& dist_hashes, std::vector<std::string> engines) {
  const std::string text = run_id_document(spec, ref_hash, dist_hashes, std::move(engines));
  ovt::index::Sha256 sha;
  sha.update(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
  const std::array<uint8_t, 32> digest = sha.finish();
  return hex_of(std::span<const uint8_t>(digest.data(), 8));  // 16 hex digits
}

}  // namespace ovt::metrics
