// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.311 (accepted spec-question #2143): the `eotf` default of `cambi` from the display model's preset, and what
// that does to the options string that is hashed and recorded.

#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "metrics/host/display_defaults.h"

using ovt::metrics::display_model_for_defaults;
using ovt::metrics::DisplayModelConfig;
using ovt::metrics::with_display_model_defaults;

namespace {
DisplayModelConfig preset(const char* name) {
  DisplayModelConfig c;
  c.preset = name;
  return c;
}
}  // namespace

TEST_CASE("WI-4.311 AT1: a PQ preset gives cambi eotf=pq, a BT.1886 preset eotf=bt1886",
          "[metrics][display_defaults][fast]") {
  for (const char* name : {"pq_1000", "pq_4000", "pq_10000"}) {
    INFO(name);
    CHECK(with_display_model_defaults("cambi", "{}", preset(name)) == R"({"eotf":"pq"})");
  }
  CHECK(with_display_model_defaults("cambi", "{}", preset("bt1886_100")) == R"({"eotf":"bt1886"})");
  // Other options stay, sorted, and no other key is added.
  CHECK(with_display_model_defaults("cambi", R"({"window_size":63,"enc_bitdepth":10})", preset("pq_1000")) ==
        R"({"enc_bitdepth":10,"eotf":"pq","window_size":63})");
}

TEST_CASE("WI-4.311 AT2: an explicit eotf wins and the string is returned byte for byte",
          "[metrics][display_defaults][fast]") {
  const std::string explicit_options = R"( { "eotf" : "bt1886" } )";
  CHECK(with_display_model_defaults("cambi", explicit_options, preset("pq_1000")) == explicit_options);
  CHECK(with_display_model_defaults("cambi", R"({"eotf":"pq"})", preset("bt1886_100")) == R"({"eotf":"pq"})");
}

TEST_CASE("WI-4.311 AT3: no named PQ or BT.1886 preset, another metric or another options shape: unchanged",
          "[metrics][display_defaults][fast]") {
  const std::string spaced = R"({ "topk": 0.5 })";
  for (const char* name : {"auto", "hlg_1000", "custom"}) {
    INFO(name);
    CHECK(with_display_model_defaults("cambi", "{}", preset(name)) == "{}");
    CHECK(with_display_model_defaults("cambi", spaced, preset(name)) == spaced);
  }
  CHECK(with_display_model_defaults("psnr", "{}", preset("pq_1000")) == "{}");
  CHECK(with_display_model_defaults("vmaf_float_v0.6.1", "{}", preset("pq_1000")) == "{}");
  // Not an object: left for the metric's own validation.
  CHECK(with_display_model_defaults("cambi", "[1]", preset("pq_1000")) == "[1]");
  CHECK(with_display_model_defaults("cambi", "not json", preset("pq_1000")) == "not json");
}

TEST_CASE("WI-4.311 VQ-HDR-0005: cambi without eotf on a PQ or HLG reference warns, nothing else does",
          "[metrics][display_defaults][fast]") {
  using ovt::metrics::cambi_missing_eotf_warning;
  CHECK(
      cambi_missing_eotf_warning("cambi", "{}", 16).value() ==
      R"(cambi: no eotf given; libvmaf's bt1886 is used on a smpte2084 stream (set "eotf" or a named display_model preset))");
  CHECK(cambi_missing_eotf_warning("cambi", R"({"topk":0.5})", 18).value().find("arib-std-b67") != std::string::npos);
  CHECK_FALSE(cambi_missing_eotf_warning("cambi", R"({"eotf":"pq"})", 16).has_value());  // eotf given or defaulted
  CHECK_FALSE(cambi_missing_eotf_warning("cambi", "{}", 1).has_value());                 // SDR
  CHECK_FALSE(cambi_missing_eotf_warning("cambi", "{}", 2).has_value());                 // unspecified
  CHECK_FALSE(cambi_missing_eotf_warning("psnr", "{}", 16).has_value());
}

// WI-4.313 (accepted spec-question #2145): `auto` resolves from the reference's transfer; only PQ gives a default.
TEST_CASE("WI-4.313: auto with a PQ reference gives cambi eotf=pq; HLG, SDR and unknown give none",
          "[metrics][display_defaults][fast]") {
  const auto defaulted = [](uint8_t transfer) {
    return with_display_model_defaults("cambi", "{}", display_model_for_defaults(preset("auto"), transfer));
  };
  CHECK(defaulted(16) == R"({"eotf":"pq"})");  // smpte2084
  CHECK(defaulted(18) == "{}");                // arib-std-b67 (HLG)
  CHECK(defaulted(1) == "{}");                 // BT.709
  CHECK(defaulted(13) == "{}");                // sRGB
  CHECK(defaulted(2) == "{}");                 // unspecified
  // An explicit eotf still wins, and a named preset is not re-resolved from the stream.
  CHECK(with_display_model_defaults("cambi", R"({"eotf":"bt1886"})", display_model_for_defaults(preset("auto"), 16)) ==
        R"({"eotf":"bt1886"})");
  CHECK(display_model_for_defaults(preset("hlg_1000"), 16).preset == "hlg_1000");
  CHECK(display_model_for_defaults(preset("bt1886_100"), 16).preset == "bt1886_100");
  CHECK(display_model_for_defaults(preset("custom"), 16).preset == "custom");
}
