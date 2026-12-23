// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Display-model presets and their resolution (chapter 9 §9.2.5 "Display-model presets"; WI-3.303 step 5), with the
// rulings of #1314: a preset supplies Lw, Lb and the HLG γ, never the EOTF; explicit peak_nits / black_nits /
// hlg_system_gamma override every preset; γ follows 1.2 + 0.42·log10(Lw/1000) of the resolved Lw unless given;
// VQ-HDR-0001 for an untagged transfer under `auto`; VQ-HDR-0003 when a named preset's EOTF family differs from the
// stream's.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "metrics/normalize/domain.h"

namespace ovt::metrics {

namespace {

using Json = nlohmann::json;

enum class Family : uint8_t { Pq, Hlg, Bt1886 };

struct Preset {
  std::string_view name;
  Family family;
  double peak, black;
};

constexpr std::array<Preset, 5> kPresets{{
    {"pq_1000", Family::Pq, 1000.0, 0.005},
    {"pq_4000", Family::Pq, 4000.0, 0.005},
    {"pq_10000", Family::Pq, 10000.0, 0.005},
    {"hlg_1000", Family::Hlg, 1000.0, 0.0},
    {"bt1886_100", Family::Bt1886, 100.0, 0.1},
}};

const Preset* find_preset(std::string_view name) noexcept {
  for (const Preset& p : kPresets) {
    if (p.name == name) {
      return &p;
    }
  }
  return nullptr;
}

// The family of the EOTF the stream is decoded with. sRGB and every transfer the RGB plan converts to 1 (#1314) are
// SDR, i.e. the BT.1886 family.
Family family_of_transfer(uint8_t transfer) noexcept {
  const std::optional<Eotf> e = eotf_for_transfer(transfer);
  if (e == Eotf::Pq) {
    return Family::Pq;
  }
  if (e == Eotf::Hlg) {
    return Family::Hlg;
  }
  return Family::Bt1886;
}

const char* family_name(Family f) noexcept {
  switch (f) {
    case Family::Pq:
      return "PQ";
    case Family::Hlg:
      return "HLG";
    case Family::Bt1886:
      break;
  }
  return "BT.1886";
}

// The presets-table row `auto` selects for a (converted) transfer and ST 2086 max luminance (0.0001 cd/m² units).
const Preset& auto_preset(uint8_t transfer, uint32_t mdcv_max) noexcept {
  const Family f = family_of_transfer(transfer);
  if (f == Family::Hlg) {
    return kPresets[3];
  }
  if (f == Family::Bt1886) {
    return kPresets[4];
  }
  const double nits = static_cast<double>(mdcv_max) / 10000.0;
  if (mdcv_max == 0 || nits <= 1000.0) {
    return kPresets[0];
  }
  return nits <= 4000.0 ? kPresets[1] : kPresets[2];
}

}  // namespace

Result<DisplayModelConfig> display_model_config_from_json(const Json& resolved) {
  using R = Result<DisplayModelConfig>;
  try {
    DisplayModelConfig c;
    const Json dm = resolved.value("display_model", Json::object());
    c.preset = dm.value("preset", std::string("auto"));
    if (dm.contains("peak_nits")) {
      c.peak_nits = dm["peak_nits"].get<double>();
    }
    if (dm.contains("black_nits")) {
      c.black_nits = dm["black_nits"].get<double>();
    }
    if (dm.contains("hlg_system_gamma")) {
      c.hlg_system_gamma = dm["hlg_system_gamma"].get<double>();
    }
    c.clip_to_peak = dm.value("clip_to_peak", false);
    return R::ok(std::move(c));
  } catch (const Json::exception& e) {
    return R::error(OVT_E_INVALID_ARG, std::string("display_model: ") + e.what());
  }
}

bool config_sets_assumed_transfer(std::string_view text) {
  const Json j = Json::parse(text, nullptr, false);
  if (!j.is_object()) {
    return false;
  }
  const auto col = j.find("colour");
  if (col == j.end() || !col->is_object()) {
    return false;
  }
  const auto as = col->find("assume_unknown_as");
  return as != col->end() && as->is_object() && as->contains("transfer");
}

Result<DisplayModel> resolve_display_model(const DisplayModelInput& in, std::vector<NormalizationNote>* notes) {
  using R = Result<DisplayModel>;
  const DisplayModelConfig& cfg = in.config;
  const bool is_auto = cfg.preset == "auto";
  if (is_auto && in.signalled_transfer == 2 && !cfg.peak_nits.has_value() && !in.assumed_transfer_explicit) {
    return R::error(OVT_E_UNSUPPORTED,
                    "VQ-HDR-0001: metric needs a display model: stream transfer is unknown and no display_model "
                    "preset is given");
  }
  const Preset& automatic = auto_preset(in.transfer, in.mdcv_max_luminance);
  const Preset* base = &automatic;
  DisplayModel m;
  if (is_auto) {
    m.preset = std::string(automatic.name);
  } else if (cfg.preset == "custom") {
    m.preset = "custom";
  } else {
    base = find_preset(cfg.preset);
    if (base == nullptr) {
      return R::error(OVT_E_INVALID_ARG, "display_model.preset: unknown preset " + cfg.preset);
    }
    m.preset = cfg.preset;
    const Family stream = family_of_transfer(in.transfer);
    if (base->family != stream && notes != nullptr) {
      notes->push_back({"VQ-HDR-0003", "display_model preset " + cfg.preset + " is a " + family_name(base->family) +
                                           " preset; stream transfer " + std::to_string(in.transfer) +
                                           " is decoded with " + family_name(stream) +
                                           ", the preset supplies peak/black/\xce\xb3 only"});
    }
  }
  m.peak_nits = cfg.peak_nits.value_or(base->peak);
  m.black_nits = cfg.black_nits.value_or(base->black);
  m.hlg_gamma = cfg.hlg_system_gamma.value_or(hlg_gamma_for_peak(m.peak_nits));
  m.clip_to_peak = cfg.clip_to_peak;
  if (m.black_nits >= m.peak_nits) {
    return R::error(OVT_E_INVALID_ARG, "display_model: black_nits must be below peak_nits");
  }
  return R::ok(std::move(m));
}

void write_resolved_display_model(Json& resolved, const DisplayModel& m) {
  Json& dm = resolved["display_model"];
  dm["preset"] = m.preset;
  dm["peak_nits"] = m.peak_nits;
  dm["black_nits"] = m.black_nits;
  dm["hlg_system_gamma"] = m.hlg_gamma;
  dm["clip_to_peak"] = m.clip_to_peak;
}

}  // namespace ovt::metrics
