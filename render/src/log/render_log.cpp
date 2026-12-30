// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// libovt-render's log lines through ovt_log_write (chapter 10 §10.10, WI-1.400b). See render_log.h.

#include "log/render_log.h"

#include <array>
#include <string>
#include <string_view>

#include "ovt/log.h"

namespace ovt::render::detail {
namespace {

constexpr std::string_view kModule = "render";

struct CodeLevel {
  std::string_view code;
  int level;
};

// The Severity column of the §10.10 registry for the codes marked "log" (and the Diagnostic ones, should one ever
// be logged). RND-0050/RND-0051 are Warning (log, Diagnostic).
constexpr std::array<CodeLevel, 14> kCodeLevels = {{
    {"RND-0001", OVT_LOG_ERROR},
    {"RND-0002", OVT_LOG_ERROR},
    {"RND-0010", OVT_LOG_ERROR},
    {"RND-0011", OVT_LOG_INFO},
    {"RND-0020", OVT_LOG_WARN},
    {"RND-0021", OVT_LOG_WARN},
    {"RND-0030", OVT_LOG_WARN},
    {"RND-0031", OVT_LOG_INFO},
    {"RND-0040", OVT_LOG_WARN},
    {"RND-0050", OVT_LOG_WARN},
    {"RND-0051", OVT_LOG_WARN},
    {"RND-0060", OVT_LOG_INFO},
    {"RND-0070", OVT_LOG_INFO},
    {"RND-0080", OVT_LOG_WARN},
}};

bool is_digit(char c) {
  return c >= '0' && c <= '9';
}

}  // namespace

int ovt_level_from_placebo(enum pl_log_level level) {
  switch (level) {
    case PL_LOG_NONE:
    case PL_LOG_FATAL:
      return OVT_LOG_FATAL;
    case PL_LOG_ERR:
      return OVT_LOG_ERROR;
    case PL_LOG_WARN:
      return OVT_LOG_WARN;
    case PL_LOG_INFO:
      return OVT_LOG_INFO;
    case PL_LOG_DEBUG:
      return OVT_LOG_DEBUG;
    case PL_LOG_TRACE:
    default:
      return OVT_LOG_TRACE;
  }
}

CodedLine split_code(std::string_view line) {
  constexpr std::string_view kPrefix = "RND-";
  constexpr size_t kCodeLen = 8;  // "RND-" + 4 digits
  if (line.size() > kCodeLen && line.substr(0, kPrefix.size()) == kPrefix && is_digit(line[4]) && is_digit(line[5]) &&
      is_digit(line[6]) && is_digit(line[7]) && line[kCodeLen] == ' ') {
    return {line.substr(0, kCodeLen), line.substr(kCodeLen + 1)};
  }
  return {{}, line};
}

int rnd_code_level(std::string_view code, int fallback) {
  for (const CodeLevel& entry : kCodeLevels) {
    if (entry.code == code) {
      return entry.level;
    }
  }
  return fallback;
}

void write_line(std::string_view surface, std::string_view line, int level) {
  try {
    const CodedLine split = split_code(line);
    std::string msg;
    if (!surface.empty() && surface != kModule) {
      msg.append(surface).append(": ");
    }
    msg.append(split.msg);
    const std::string code(split.code);
    ovt_log_write(rnd_code_level(split.code, level), "render", code.empty() ? nullptr : code.c_str(), msg.c_str());
  } catch (...) {  // NOLINT(bugprone-empty-catch): a log line that cannot be built (bad_alloc) is dropped
  }
}

void placebo_log_cb(void* priv, enum pl_log_level level, const char* msg) {
  if (msg == nullptr) {
    return;
  }
  const auto* surface = static_cast<const std::string*>(priv);
  try {
    write_line(surface != nullptr ? std::string_view(*surface) : kModule, std::string("libplacebo: ") + msg,
               ovt_level_from_placebo(level));
  } catch (...) {  // NOLINT(bugprone-empty-catch): called from libplacebo's C code, which must not see an exception
  }
}

}  // namespace ovt::render::detail
