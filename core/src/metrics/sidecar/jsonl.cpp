// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// JSON Lines framing of the sidecar protocol (chapter 9 §9.7.1; WI-4.304 step 3): one UTF-8 JSON object per
// '\n'-terminated line, at most 1 MiB per line. The child is a separate program of unknown quality, so its output
// is untrusted bytes: the reader never buffers more than one capped line, and a line that is not a JSON object
// is a protocol error (VQ-SIDE-0003, reported by the host).

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <nlohmann/json.hpp>

#include "metrics/sidecar/sidecar_host.h"
#include "ovt/status.h"

namespace ovt::metrics::sidecar {

void LineReader::feed(std::string_view bytes) {
  while (!overflowed_ && !bytes.empty()) {
    const size_t nl = bytes.find('\n');
    const size_t take = nl == std::string_view::npos ? bytes.size() : nl;
    if (partial_.size() + take > max_line_) {
      overflowed_ = true;
      partial_.clear();
      return;
    }
    partial_.append(bytes.substr(0, take));
    if (nl == std::string_view::npos) {
      return;
    }
    lines_.push_back(std::exchange(partial_, {}));
    bytes.remove_prefix(nl + 1);
  }
}

std::optional<std::string> LineReader::next() {
  if (lines_.empty()) {
    return std::nullopt;
  }
  std::string line = std::move(lines_.front());
  lines_.pop_front();
  return line;
}

Result<nlohmann::json> parse_message(std::string_view line) {
  if (!line.empty() && line.back() == '\r') {
    line.remove_suffix(1);  // tolerate CRLF writers; the '\r' is not part of the JSON text
  }
  if (line.empty()) {
    return Result<nlohmann::json>::error(OVT_E_CORRUPT, "empty line");
  }
  // nlohmann validates UTF-8 inside strings and rejects trailing content, so one parse covers both rules.
  nlohmann::json j = nlohmann::json::parse(line, nullptr, /*allow_exceptions=*/false);
  if (j.is_discarded()) {
    constexpr size_t kQuote = 60;
    std::string shown(line.substr(0, kQuote));
    for (char& c : shown) {
      if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7f) {
        c = '?';
      }
    }
    return Result<nlohmann::json>::error(OVT_E_CORRUPT,
                                         "line is not JSON: \"" + shown + (line.size() > kQuote ? "...\"" : "\""));
  }
  if (!j.is_object()) {
    return Result<nlohmann::json>::error(OVT_E_CORRUPT, "line is not a JSON object");
  }
  return Result<nlohmann::json>::ok(std::move(j));
}

std::string to_line(const nlohmann::json& message) {
  // error_handler::replace: a host string that is not valid UTF-8 (a file path) still becomes one valid line.
  std::string s = message.dump(-1, ' ', /*ensure_ascii=*/false, nlohmann::json::error_handler_t::replace);
  s.push_back('\n');
  return s;
}

}  // namespace ovt::metrics::sidecar
