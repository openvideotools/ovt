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
  // Accepted spec-question #2145: `auto` resolves from the stream's transfer, which is not known when the options are
  // built (and they must exist before they are hashed), so only a named preset gives a default; resolving `auto` is
  // a separate work item.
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

std::optional<std::string> cambi_missing_eotf_warning(std::string_view metric_id,
                                                      const std::string& effective_options_json,
                                                      uint8_t reference_transfer) {
  if (metric_id != "cambi" || (reference_transfer != 16 && reference_transfer != 18)) {
    return std::nullopt;
  }
  const nlohmann::json options = nlohmann::json::parse(effective_options_json, nullptr, /*allow_exceptions=*/false);
  if (!options.is_object() || options.contains("eotf")) {
    return std::nullopt;
  }
  const char* name = reference_transfer == 16 ? "smpte2084" : "arib-std-b67";  // H.273 names
  return std::string("cambi: no eotf given; libvmaf's bt1886 is used on a ") + name +
         " stream (set \"eotf\" or a named display_model preset)";
}

}  // namespace ovt::metrics
