// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "input_open.h"

#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ovt/status.h"

// SPEC-ASSUMPTION(#1369): `--raw-fps` (§12.1.5) is not part of WI-1.516b: the rate is the optional third part of
// `--raw-format`. A geometry that does not have the shape WxH:pix_fmt[:fps] is CLI-0001; whether the pix_fmt is one the
// reader accepts is the reader's answer (CLI-0009). The candidates of an undetermined raw format are the failed-open
// diagnostic of §12.1.4 (one JSON line on stderr), not an envelope member.
//
// The options live in one process-global InputOptions that Cli::Cli() resets: one run() at a time.

namespace ovt::cli {

namespace {

InputOptions g_options;

}  // namespace

InputOptions& input_options() noexcept {
  return g_options;
}

void add_input_options(CLI::App& app) {
  g_options = InputOptions{};
  std::vector<CLI::App*> pending{&app};
  while (!pending.empty()) {
    CLI::App* cur = pending.back();
    pending.pop_back();
    for (CLI::App* sub : cur->get_subcommands([](CLI::App*) { return true; })) {
      pending.push_back(sub);
    }
    if (cur == &app || cur->get_option_no_throw("file") == nullptr) {
      continue;
    }
    cur->add_option("--input-format", g_options.input_format,
                    "Treat the input as this format instead of sniffing it (isobmff, ivf, annexb, obu, y4m, raw)")
        ->check(CLI::IsMember({"isobmff", "ivf", "annexb", "obu", "y4m", "raw"}));
    cur->add_option("--raw-format", g_options.raw_format,
                    "Geometry of a headerless .yuv input: WxH:pix_fmt[:fps_num/fps_den], e.g. 1920x1080:yuv420p10le")
        ->type_name("WxH:PIX_FMT[:FPS]")
        ->check(CLI::Validator(
            [](const std::string& v) {
              static const std::regex kShape(R"(^[0-9]+x[0-9]+:[A-Za-z0-9_]+(:[0-9]+(/[0-9]+)?)?$)");
              return std::regex_match(v, kShape) ? std::string()
                                                 : std::string("expected WxH:pix_fmt[:fps_num/fps_den]");
            },
            "WxH:pix_fmt[:fps]"));
    cur->add_flag(
        "--raw-candidates", g_options.raw_candidates,
        "For a headerless .yuv input without --raw-format: list the candidate geometries (CNT-RAW-0002), exit 4");
  }
}

ovt_status open_container(ovt_File* file, ovt_Container** out) {
  const InputOptions& o = g_options;
  const bool raw = o.input_format == "raw" || (o.input_format.empty() && (!o.raw_format.empty() || o.raw_candidates));
  if (o.input_format.empty() && !raw) {
    return ovt_container_open(file, out);
  }
  const std::string format = raw ? "raw" : o.input_format;
  const char* geometry = raw && !o.raw_format.empty() ? o.raw_format.c_str() : nullptr;
  return ovt_container_open_format(file, format.c_str(), geometry, nullptr, out);
}

namespace {

// The last error as an Error Diagnostic when its code is `code`.
std::optional<Diagnostic> last_error_diagnostic(std::string_view code) {
  const char* json_text = ovt_last_error_json();
  if (json_text == nullptr) {
    return std::nullopt;
  }
  const auto doc = nlohmann::json::parse(json_text, nullptr, false);
  if (!doc.is_object() || doc.value("code", "") != code) {
    return std::nullopt;
  }
  return Diagnostic{"Error", std::string(code), doc.value("message", ""), std::nullopt, doc.value("spec_ref", "")};
}

}  // namespace

std::optional<Diagnostic> raw_open_diagnostic() {
  return last_error_diagnostic("CNT-RAW-0002");
}

std::optional<Diagnostic> format_open_diagnostic() {
  return last_error_diagnostic("CNT-OBU-0001");
}

}  // namespace ovt::cli
