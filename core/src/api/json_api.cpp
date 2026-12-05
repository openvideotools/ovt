// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/syntax.h JSON entry points (chapter 12 §12.3.8): ovt_fb_to_json and ovt_json_to_fb are thin wrappers of
// ovt::model::to_json / from_json (chapter 06 §6.8.1, WI-0.088). No exception crosses the ABI (§12.3.1 rule 8):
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

}  // extern "C"
