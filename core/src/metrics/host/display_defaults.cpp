// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "metrics/host/display_defaults.h"

#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace ovt::metrics {

namespace {

// libvmaf's cambi knows two transfer curves only (`bt1886`, `pq`); a preset of another family has no default.
std::string_view cambi_eotf_of(std::string_view preset) noexcept {
  if (preset == "pq_1000" || preset == "pq_4000" || preset == "pq_10000") {
    return "pq";
  }
  return preset == "bt1886_100" ? "bt1886" : std::string_view{};
}

}  // namespace

std::string with_display_model_defaults(std::string_view metric_id, const std::string& options_json,
                                        const DisplayModelConfig& display_model) {
  if (metric_id != "cambi") {
    return options_json;
  }
  // SPEC-ASSUMPTION(#2145): `auto` resolves from the stream's transfer, which the host knows only after the first
  // picture is decoded; until that ruling only a named preset gives a default.
  const std::string_view eotf = cambi_eotf_of(display_model.preset);
  if (eotf.empty()) {
    return options_json;
  }
  nlohmann::json options = nlohmann::json::parse(options_json, nullptr, /*allow_exceptions=*/false);
  if (!options.is_object() || options.contains("eotf")) {
    return options_json;  // not an object: the metric's own validation reports it
  }
  options["eotf"] = std::string(eotf);
  return options.dump();  // sorted keys, no whitespace
}

}  // namespace ovt::metrics
