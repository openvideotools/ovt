// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/syntax.h JSON entry points (chapter 12 §12.3.8): ovt_fb_to_json and ovt_json_to_fb are thin wrappers of
// ovt::model::to_json / from_json (chapter 06 §6.8.1, WI-0.088); ovt_fb_structural_diff (WI-1.507b, #1189) wraps
// ovt::model::structural_diff_entries (chapter 06 WI-0.085). No exception crosses the ABI (§12.3.1 rule 8):
// std::invalid_argument (the two helpers' only exception) becomes OVT_E_CORRUPT with the last error API-0003
// (§12.3.3); everything else is classified by the shared boundary guard (api/last_error.hpp, WI-1.511); the
// reason also goes to the debug log. Caller-owned buffers come from
// ovt::api::make_buffer (rule 3a). SPEC-ASSUMPTION(#674): the root-type lookup and the status codes.

#include <flatbuffers/reflection.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/cxx/model/canonical.hpp"
#include "ovt/cxx/model/json.hpp"
#include "ovt/cxx/model/schema_id.hpp"
#include "ovt/status.h"
#include "ovt/syntax.h"

namespace {

using ovt::model::SchemaId;

constexpr std::string_view kNamespace = "ovt.fb.";

void zero(ovt_Buffer* out) noexcept {
  if (out != nullptr) {
    out->data = nullptr;
    out->size = 0;
  }
}

struct ResolvedRoot {
  SchemaId schema;
  std::string table;  // qualified, "ovt.fb.FrameAnalysis"
};

// The schema (in the order model, container, metrics) whose embedded .bfbs declares a table of this name, with
// or without the `ovt.fb.` prefix. Nothing for an unknown name.
std::optional<ResolvedRoot> resolve(std::string_view root_type) {
  std::string qualified;
  if (root_type.starts_with(kNamespace)) {
    qualified = std::string(root_type);
  } else {
    qualified.reserve(kNamespace.size() + root_type.size());
    qualified.append(kNamespace).append(root_type);
  }
  if (qualified.size() == kNamespace.size()) {
    return std::nullopt;
  }
  constexpr std::array<SchemaId, 3> kOrder{SchemaId::Model, SchemaId::Container, SchemaId::Metrics};
  for (const SchemaId id : kOrder) {
    const std::span<const std::uint8_t> bfbs = ovt::model::bfbs(id);
    if (bfbs.empty()) {
      continue;
    }
    const reflection::Schema* schema = reflection::GetSchema(bfbs.data());
    if (schema == nullptr || schema->objects() == nullptr) {
      continue;
    }
    if (schema->objects()->LookupByKey(qualified.c_str()) != nullptr) {
      return ResolvedRoot{id, std::move(qualified)};
    }
  }
  return std::nullopt;
}

// The reason of a failed call goes to the debug log as well as to the last error; logging must not change the
// status, so a throw from the logger is swallowed.
void log_failure(const char* what, const char* why) noexcept {
  try {
    OVT_LOG(ovt::log::Level::Debug, "api", "{}: {}", what, why);
  } catch (...) {  // NOLINT(bugprone-empty-catch): see above
  }
}

// Records the rejection of the input as API-0003 (chapter 12 §12.3.3, message "corrupt input: {what}"); when even
// the message cannot be built the bare reason is recorded.
void record_corrupt_input(const char* why) noexcept {
  constexpr std::string_view kRule8 = "chapter 12 §12.3.1 rule 8";
  try {
    const std::string message = std::string("corrupt input: ") + why;
    ovt::api::set_last_error("API-0003", message, kRule8);
  } catch (...) {
    ovt::api::set_last_error("API-0003", why, kRule8);
  }
}

// Runs `fn` (which returns an ovt_status) between clear_last_error() and the rule 8 classification. The helpers'
// std::invalid_argument is the rejection of the input (OVT_E_CORRUPT, API-0003); everything else goes through
// ovt::api::record_current_exception (bad_alloc = OVT_E_NOMEM, the rest OVT_E_INTERNAL).
template <class Fn>
ovt_status guarded(const char* what, Fn&& fn) noexcept {
  ovt::api::clear_last_error();
  try {
    return std::forward<Fn>(fn)();
  } catch (const std::invalid_argument& e) {
    log_failure(what, e.what());
    record_corrupt_input(e.what());
    return OVT_E_CORRUPT;
  } catch (...) {
    return ovt::api::record_current_exception("api");
  }
}

// The file identifier a buffer of this root table must carry: the schema's own for its root type (FrameAnalysis
// "OVTA", ContainerRoot "OVTC", MetricsReport "OVTR"), none for the other tables (§6.1.1).
std::string_view expected_identifier(const ResolvedRoot& root) {
  const reflection::Schema* schema = reflection::GetSchema(ovt::model::bfbs(root.schema).data());
  if (schema->root_table() == nullptr || schema->root_table()->name() == nullptr ||
      schema->root_table()->name()->string_view() != root.table || schema->file_ident() == nullptr ||
      schema->file_ident()->size() != flatbuffers::kFileIdentifierLength) {
    return {};
  }
  return schema->file_ident()->string_view();
}

// True when a buffer long enough to hold an identifier holds another one than @p expected (a shorter buffer is left to
// the verifier: OVT_E_CORRUPT).
bool identifier_disagrees(const uint8_t* fb, size_t len, std::string_view expected) {
  constexpr size_t kOffset = sizeof(flatbuffers::uoffset_t);
  if (expected.empty() || len < kOffset + flatbuffers::kFileIdentifierLength) {
    return false;
  }
  const std::span<const uint8_t> id =
      std::span<const uint8_t>(fb, len).subspan(kOffset, flatbuffers::kFileIdentifierLength);
  return std::string_view(reinterpret_cast<const char*>(id.data()), id.size()) != expected;
}

// RFC 8259 string: quotes, backslash and the control characters escaped; the bytes are passed through otherwise.
void append_json_string(std::string& out, std::string_view s) {
  constexpr std::string_view kHex = "0123456789abcdef";
  out.push_back('"');
  for (const char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (u < 0x20) {
      out.append("\\u00");
      out.push_back(kHex[u >> 4U]);
      out.push_back(kHex[u & 0xFU]);
    } else {
      out.push_back(c);
    }
  }
  out.push_back('"');
}

// {"root_type":"…","differences":[{"path":"…","a":"…","b":"…"}]} on one line.
std::string diff_json(std::string_view root_type, const std::vector<ovt::model::DiffEntry>& entries) {
  std::string out = "{\"root_type\":";
  append_json_string(out, root_type);
  out.append(",\"differences\":[");
  for (std::size_t i = 0; i < entries.size(); ++i) {
    out.append(i == 0 ? "{\"path\":" : ",{\"path\":");
    append_json_string(out, entries[i].path);
    out.append(",\"a\":");
    append_json_string(out, entries[i].a);
    out.append(",\"b\":");
    append_json_string(out, entries[i].b);
    out.push_back('}');
  }
  out.append("]}");
  return out;
}

}  // namespace

extern "C" {

OVT_API ovt_status ovt_fb_to_json(const uint8_t* fb, size_t len, const char* root_type, int pretty,
                                  ovt_Buffer* out_text) noexcept {
  ovt::api::clear_last_error();
  zero(out_text);
  if (fb == nullptr || root_type == nullptr || out_text == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded("ovt_fb_to_json", [&]() -> ovt_status {
    const auto root = resolve(root_type);
    if (!root) {
      return OVT_E_INVALID_ARG;
    }
    const ovt::model::JsonOptions options{.compact = pretty == 0, .strict_numbers = true};
    const std::string text =
        ovt::model::to_json(std::span<const std::uint8_t>(fb, len), root->schema, root->table, options);
    return ovt::api::make_buffer(text, out_text);
  });
}

OVT_API ovt_status ovt_json_to_fb(const char* json, const char* root_type, ovt_Buffer* out_fb) noexcept {
  ovt::api::clear_last_error();
  zero(out_fb);
  if (json == nullptr || root_type == nullptr || out_fb == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded("ovt_json_to_fb", [&]() -> ovt_status {
    const auto root = resolve(root_type);
    if (!root) {
      return OVT_E_INVALID_ARG;
    }
    const std::vector<std::uint8_t> bytes = ovt::model::from_json(json, root->schema, root->table);
    return ovt::api::make_buffer(bytes.data(), bytes.size(), out_fb);
  });
}

// SPEC-ASSUMPTION(#1199): a/b are the structural_diff() renderings, so `path: a != b` is the WI-0.085 line. The
// buffers are not canonicalised first: structural_diff() already treats an absent field as its default and an absent
// string or vector as an empty one, which is what comparing the canonical forms gives (§12.3.8 "canonicalises").
OVT_API ovt_status ovt_fb_structural_diff(const uint8_t* a, size_t a_len, const uint8_t* b, size_t b_len,
                                          const char* root_type, ovt_Buffer* out_json) noexcept {
  ovt::api::clear_last_error();
  zero(out_json);
  if (a == nullptr || b == nullptr || root_type == nullptr || out_json == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  return guarded("ovt_fb_structural_diff", [&]() -> ovt_status {
    const auto root = resolve(root_type);
    if (!root) {
      return OVT_E_INVALID_ARG;
    }
    const std::string_view identifier = expected_identifier(*root);
    if (identifier_disagrees(a, a_len, identifier) || identifier_disagrees(b, b_len, identifier)) {
      return OVT_E_INVALID_ARG;
    }
    const auto entries = ovt::model::structural_diff_entries(
        std::span<const std::uint8_t>(a, a_len), std::span<const std::uint8_t>(b, b_len), root->schema, root->table);
    return ovt::api::make_buffer(diff_json(root->table, entries), out_json);
  });
}

}  // extern "C"
