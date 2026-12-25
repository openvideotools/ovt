// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Thread-local last error (chapter 12 §12.3.3, WI-1.511): the Diagnostic FlatBuffer that ovt_last_error() hands out
// by value (rule 3b: library-owned, valid until the next API call on this thread) and its JSON text. The two C
// entry points live here, next to the storage; status.cpp keeps ovt_buffer_free().
//
// The codes are the `API` family of chapter 12 §12.3.3 (spec 1.0-rc57, #881): API-0001 (any other exception,
// OVT_E_INTERNAL), API-0002 (std::bad_alloc, OVT_E_NOMEM), API-0003 (reserved: corrupt input without a parser code)
// and API-0004 (a library error type carrying its own ovt_status); a ParseError keeps its own code and bit span.

#include "api/last_error.hpp"

#include <cstdint>
#include <exception>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <flatbuffers/flatbuffers.h>

#include "ovt/cxx/bitreader.hpp"
#include "ovt/cxx/cache/error.hpp"
#include "ovt/cxx/index/stream_index_builder.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/cxx/model/json.hpp"
#include "ovt/cxx/model/schema_id.hpp"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::api {
namespace {

constexpr std::string_view kRule8 = "chapter 12 §12.3.1 rule 8";

struct LastError {
  std::vector<std::uint8_t> diagnostic;  // a finished ovt.fb.Diagnostic, empty when there is none
  std::string json;                      // its JSON text; empty means "null" (default construction is noexcept)
};

LastError& slot() noexcept {
  thread_local LastError storage;
  return storage;
}

void record(std::string_view code, std::string_view message, std::string_view spec_ref,
            const fb::BitSpan* span) noexcept {
  LastError& e = slot();
  try {
    flatbuffers::FlatBufferBuilder fbb(256);
    const auto code_off = fbb.CreateString(code.data(), code.size());
    const auto message_off = fbb.CreateString(message.data(), message.size());
    const auto spec_off = fbb.CreateString(spec_ref.data(), spec_ref.size());
    fbb.Finish(fb::CreateDiagnostic(fbb, fb::Severity::Error, code_off, message_off, span, spec_off));
    const std::span<const std::uint8_t> built(fbb.GetBufferPointer(), fbb.GetSize());
    std::vector<std::uint8_t> bytes(built.begin(), built.end());
    std::string json = model::to_json(bytes, model::SchemaId::Model, "ovt.fb.Diagnostic");
    e.diagnostic = std::move(bytes);
    e.json = std::move(json);
  } catch (...) {
    // Out of memory while describing an error: the detail is dropped rather than left stale (rule 3b).
    e.diagnostic.clear();
    e.json.clear();
  }
}

void log_debug(std::string_view module, const char* what) noexcept {
  try {
    OVT_LOG(ovt::log::Level::Debug, module, "{}", what);
  } catch (...) {  // NOLINT(bugprone-empty-catch): logging must not change the status
  }
}

}  // namespace

void clear_last_error() noexcept {
  LastError& e = slot();
  e.diagnostic.clear();
  e.json.clear();
}

void set_last_error(std::string_view code, std::string_view message, std::string_view spec_ref) noexcept {
  record(code, message, spec_ref, nullptr);
}

void set_last_error(std::string_view code, std::string_view message, std::string_view spec_ref, uint64_t bit_offset,
                    uint32_t bit_length) noexcept {
  const fb::BitSpan span(bit_offset, bit_length);
  record(code, message, spec_ref, &span);
}

ovt_status record_current_exception(std::string_view module) noexcept {
  try {
    throw;
  } catch (const ovt::io::IoError& e) {
    log_debug(module, e.what());
    set_last_error("API-0004", e.what(), kRule8);
    return e.code;
  } catch (const ovt::cache::CacheError& e) {
    log_debug(module, e.what());
    set_last_error("API-0004", e.what(), kRule8);
    return e.code;
  } catch (const ovt::index::UnsupportedCodec& e) {
    log_debug(module, e.what());
    set_last_error("API-0004", e.what(), kRule8);
    return OVT_E_UNSUPPORTED;
  } catch (const ovt::ParseError& e) {
    log_debug(module, e.what());
    set_last_error(e.code, e.what(), "chapter 7 §7.2.4", e.bit_offset, 0);
    return OVT_E_CORRUPT;
  } catch (const std::bad_alloc&) {
    set_last_error("API-0002", "out of memory", kRule8);
    return OVT_E_NOMEM;
  } catch (const std::exception& e) {
    log_debug(module, e.what());
    set_last_error("API-0001", e.what(), kRule8);
    return OVT_E_INTERNAL;
  } catch (...) {
    set_last_error("API-0001", "unknown exception at the C API boundary", kRule8);
    return OVT_E_INTERNAL;
  }
}

}  // namespace ovt::api

extern "C" {

OVT_API ovt_Buffer ovt_last_error(void) noexcept {
  const ovt::api::LastError& e = ovt::api::slot();
  return ovt_Buffer{e.diagnostic.empty() ? nullptr : e.diagnostic.data(), e.diagnostic.size()};
}

OVT_API const char* ovt_last_error_json(void) noexcept {
  const ovt::api::LastError& e = ovt::api::slot();
  return e.json.empty() ? "null" : e.json.c_str();
}

}  // extern "C"
