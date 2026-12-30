// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shared/selector.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <iterator>
#include <system_error>

namespace ovt::cli::cmd {

namespace {

template <typename T>
bool parse_uint(std::string_view s, T& out) {
  const auto [p, ec] = std::from_chars(s.data(), std::next(s.data(), static_cast<std::ptrdiff_t>(s.size())), out);
  return ec == std::errc() && p == std::next(s.data(), static_cast<std::ptrdiff_t>(s.size())) && !s.empty();
}

}  // namespace

std::optional<std::vector<SelectorPart>> parse_selector(std::string_view s) {
  std::vector<SelectorPart> parts;
  for (std::size_t at = 0; at <= s.size();) {
    const std::size_t comma = std::min(s.find(',', at), s.size());
    std::string_view p = s.substr(at, comma - at);
    at = comma + 1;
    SelectorPart part;
    if (p == "all") {
      parts.push_back(part);
      continue;
    }
    if (p == "rap") {
      part.kind = SelectorPart::Kind::Rap;
      parts.push_back(part);
      continue;
    }
    if (p.starts_with("every:")) {
      part.kind = SelectorPart::Kind::Every;
      if (!parse_uint(p.substr(6), part.step) || part.step == 0) {
        return std::nullopt;
      }
      parts.push_back(part);
      continue;
    }
    part.kind = SelectorPart::Kind::Range;
    if (const std::size_t slash = p.find('/'); slash != std::string_view::npos) {
      if (!parse_uint(p.substr(slash + 1), part.step) || part.step == 0) {
        return std::nullopt;
      }
      p = p.substr(0, slash);
    }
    const std::size_t dash = p.find('-');
    if (!parse_uint(p.substr(0, dash), part.first)) {
      return std::nullopt;
    }
    if (dash == std::string_view::npos) {
      part.last = part.first;
    } else if (dash + 1 < p.size() && (!parse_uint(p.substr(dash + 1), part.last) || part.last < part.first)) {
      return std::nullopt;
    }
    parts.push_back(part);
  }
  return parts;
}

bool selected(const std::vector<SelectorPart>& parts, std::uint64_t i, bool sync) {
  return std::ranges::any_of(parts, [&](const SelectorPart& p) {
    switch (p.kind) {
      case SelectorPart::Kind::All:
        return true;
      case SelectorPart::Kind::Rap:
        return sync;
      case SelectorPart::Kind::Every:
        return i % p.step == 0;
      case SelectorPart::Kind::Range:
        return i >= p.first && i <= p.last && (i - p.first) % p.step == 0;
    }
    return false;
  });
}

}  // namespace ovt::cli::cmd
