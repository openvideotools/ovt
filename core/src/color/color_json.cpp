// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_color_to_json / ovt_color_from_json (chapter 12 §12.3.12; WI-1.514, #1362): the JSON image of
// ovt_ColorDescription (§0.5.6) with the member names as keys, in declaration order, compact and complete, and its
// reader. The writer is a plain string build (deterministic, §0.7.5). The reader parses with nlohmann::json after a
// size and nesting pre-check, then checks every known key's type and range and names the key in last_error on a
// failure (OVT_E_INVALID_ARG); unknown keys are ignored (§12.1.4). Untrusted text: fuzz target fuzz_color_json.
// Consumers (`ovt info`, `ovt hdr`, the Studio HDR panel) switch to this image in the follow-up #1635.
//
// SPEC-ASSUMPTION(#1362): §12.3.12 fixes the key names (those of `tracks[].color`) but not the shape of the two
// static-metadata arrays; this image takes the flat memory order of the ColorDescription table of chapter 06 §6.3 and
// of the CLI JSON schema (six and two values), always written, and accepts an empty array as "absent".

#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "ovt/color.h"
#include "ovt/status.h"

namespace {

using json = nlohmann::json;

constexpr std::string_view kSpecRef = "chapter 12 §12.3.12";
constexpr size_t kMaxText = size_t{1} << 20;  // 1 MiB: a description is a few hundred bytes
constexpr int kMaxDepth = 32;

void append_uint(std::string& s, std::string_view key, uint64_t value) {
  s += '"';
  s += key;
  s += "\":";
  s += std::to_string(value);
  s += ',';
}

void append_bool(std::string& s, std::string_view key, bool value) {
  s += '"';
  s += key;
  s += "\":";
  s += value ? "true" : "false";
  s += ',';
}

template <size_t N>
void append_array(std::string& s, std::string_view key, const std::array<uint16_t, N>& values) {
  s += '"';
  s += key;
  s += "\":[";
  for (size_t i = 0; i < N; ++i) {
    if (i != 0) {
      s += ',';
    }
    s += std::to_string(values[i]);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index): i < N
  }
  s += "],";
}

std::string to_json(const ovt_ColorDescription& c) {
  std::string s;
  s.reserve(320);
  s += '{';
  append_uint(s, "primaries", c.primaries);
  append_uint(s, "transfer", c.transfer);
  append_uint(s, "matrix", c.matrix);
  append_uint(s, "full_range", c.full_range);
  append_uint(s, "chroma_siting", c.chroma_siting);
  append_uint(s, "chroma_format", c.chroma_format);
  append_uint(s, "bit_depth", c.bit_depth);
  append_array(s, "mdcv_primaries",
               std::array<uint16_t, 6>{c.mdcv_primaries[0][0], c.mdcv_primaries[0][1], c.mdcv_primaries[1][0],
                                       c.mdcv_primaries[1][1], c.mdcv_primaries[2][0], c.mdcv_primaries[2][1]});
  append_array(s, "mdcv_white_point", std::array<uint16_t, 2>{c.mdcv_white_point[0], c.mdcv_white_point[1]});
  append_uint(s, "mdcv_max_luminance", c.mdcv_max_luminance);
  append_uint(s, "mdcv_min_luminance", c.mdcv_min_luminance);
  append_uint(s, "max_cll", c.max_cll);
  append_uint(s, "max_fall", c.max_fall);
  append_bool(s, "has_hdr10plus", c.has_hdr10plus != 0);
  append_bool(s, "has_dolby_vision", c.has_dolby_vision != 0);
  append_uint(s, "dv_profile", c.dv_profile);
  append_uint(s, "dv_level", c.dv_level);
  s.back() = '}';
  return s;
}

// ---- reader -------------------------------------------------------------------------------------------------------

// A failed read: the key (or "json" for the text as a whole) and what was wrong.
struct Invalid {
  std::string key;
  std::string what;
};

// Not noexcept: the message string may fail to allocate; the ovt::api::guarded() boundary turns that into OVT_E_NOMEM.
ovt_status invalid(const Invalid& e) {
  std::string message = "ovt_color_from_json: ";
  message += e.key;
  message += ": ";
  message += e.what;
  ovt::api::set_last_error("", message, kSpecRef);
  return OVT_E_INVALID_ARG;
}

// The nesting depth of the text, counting brackets outside strings; stops counting past the limit.
int nesting_depth(std::string_view text) noexcept {
  int depth = 0;
  int deepest = 0;
  bool in_string = false;
  bool escaped = false;
  for (const char ch : text) {
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }
    if (ch == '"') {
      in_string = true;
    } else if (ch == '{' || ch == '[') {
      if (++depth > deepest) {
        deepest = depth;
        if (deepest > kMaxDepth) {
          break;
        }
      }
    } else if ((ch == '}' || ch == ']') && depth > 0) {
      --depth;
    }
  }
  return deepest;
}

// An integer member: a JSON integer, or a quoted integer (ovt_json_to_fb accepts quoted numbers too), within
// [0, max]. A fraction, a boolean, a string that is not an integer, a negative or too large value is an error.
template <typename T>
void read_uint(const json& object, const char* key, T& out, uint64_t max = std::numeric_limits<T>::max()) {
  const auto it = object.find(key);
  if (it == object.end()) {
    out = 0;
    return;
  }
  const json& v = *it;
  uint64_t value = 0;
  if (v.is_number_unsigned()) {
    value = v.get<uint64_t>();
  } else if (v.is_number_integer()) {  // negative
    throw Invalid{key, "out of range"};
  } else if (v.is_string()) {
    const auto& s = v.get_ref<const std::string&>();
    if (s.empty() || s.size() > 20 || s.find_first_not_of("0123456789") != std::string::npos) {
      throw Invalid{key, "expected an integer"};
    }
    try {
      value = std::stoull(s);
    } catch (const std::out_of_range&) {
      throw Invalid{key, "out of range"};
    }
  } else {
    throw Invalid{key, "expected an integer"};
  }
  if (value > max) {
    throw Invalid{key, "out of range"};
  }
  out = static_cast<T>(value);
}

void read_bool(const json& object, const char* key, uint8_t& out) {
  const auto it = object.find(key);
  if (it == object.end()) {
    out = 0;
    return;
  }
  if (!it->is_boolean()) {
    throw Invalid{key, "expected a boolean"};
  }
  out = it->get<bool>() ? 1 : 0;
}

// An array member of N 16-bit values: absent or empty leaves zeros; any other length than N is an error.
template <size_t N>
void read_u16_array(const json& object, const char* key, std::array<uint16_t, N>& out) {
  out.fill(0);
  const auto it = object.find(key);
  if (it == object.end()) {
    return;
  }
  if (!it->is_array()) {
    throw Invalid{key, "expected an array"};
  }
  if (it->empty()) {
    return;
  }
  if (it->size() != N) {
    throw Invalid{key, "expected " + std::to_string(N) + " values"};
  }
  for (size_t i = 0; i < N; ++i) {
    const json element = json::object({{"v", (*it)[i]}});
    try {
      read_uint(element, "v", out[i]);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index): i < N
    } catch (const Invalid& e) {
      throw Invalid{key, e.what};
    }
  }
}

void from_json(const json& object, ovt_ColorDescription& c) {
  read_uint(object, "primaries", c.primaries);
  read_uint(object, "transfer", c.transfer);
  read_uint(object, "matrix", c.matrix);
  read_uint(object, "full_range", c.full_range);
  read_uint(object, "chroma_siting", c.chroma_siting);
  read_uint(object, "chroma_format", c.chroma_format);
  read_uint(object, "bit_depth", c.bit_depth);
  std::array<uint16_t, 6> primaries{};
  read_u16_array(object, "mdcv_primaries", primaries);
  for (size_t i = 0; i < 3; ++i) {
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index): i < 3
    c.mdcv_primaries[i][0] = primaries[2 * i];
    c.mdcv_primaries[i][1] = primaries[(2 * i) + 1];
    // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)
  }
  std::array<uint16_t, 2> white{};
  read_u16_array(object, "mdcv_white_point", white);
  c.mdcv_white_point[0] = white[0];
  c.mdcv_white_point[1] = white[1];
  read_uint(object, "mdcv_max_luminance", c.mdcv_max_luminance);
  read_uint(object, "mdcv_min_luminance", c.mdcv_min_luminance);
  read_uint(object, "max_cll", c.max_cll);
  read_uint(object, "max_fall", c.max_fall);
  read_bool(object, "has_hdr10plus", c.has_hdr10plus);
  read_bool(object, "has_dolby_vision", c.has_dolby_vision);
  read_uint(object, "dv_profile", c.dv_profile);
  read_uint(object, "dv_level", c.dv_level);
}

ovt_status parse(const char* text, ovt_ColorDescription* out) {
  const std::string_view sv(text, std::strlen(text));
  if (sv.size() > kMaxText) {
    return invalid({"json", "text over 1 MiB"});
  }
  if (nesting_depth(sv) > kMaxDepth) {
    return invalid({"json", "nested deeper than 32 levels"});
  }
  const json root = json::parse(sv, nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/false);
  if (root.is_discarded()) {
    return invalid({"json", "not valid JSON"});
  }
  if (!root.is_object()) {
    return invalid({"json", "expected an object"});
  }
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  try {
    from_json(root, c);
  } catch (const Invalid& e) {
    return invalid(e);
  }
  *out = c;
  return OVT_OK;
}

}  // namespace

OVT_API ovt_status ovt_color_to_json(const ovt_ColorDescription* color, ovt_Buffer* out_text) noexcept {
  return ovt::api::guarded("color", [&] {
    if (color == nullptr || out_text == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    return ovt::api::make_buffer(to_json(*color), out_text);
  });
}

OVT_API ovt_status ovt_color_from_json(const char* json_text, ovt_ColorDescription* out) noexcept {
  return ovt::api::guarded("color", [&] {
    if (out == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    *out = ovt_ColorDescription{};
    out->struct_size = sizeof(ovt_ColorDescription);
    if (json_text == nullptr) {
      return OVT_E_INVALID_ARG;
    }
    return parse(json_text, out);
  });
}
