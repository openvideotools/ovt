// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The thread-local last error behind ovt_last_error() / ovt_last_error_json() (chapter 12 §12.3.3, WI-1.511).
// Internal header (not installed). An entry point that converts an exception at the C boundary (§12.3.1 rule 8)
// records the Diagnostic here; the boundary guards clear it on entry so that a stale detail never outlives the
// call that produced it. Every function is noexcept: the error path must not throw.

#ifndef OVT_SRC_API_LAST_ERROR_HPP
#define OVT_SRC_API_LAST_ERROR_HPP

#include <cstdint>
#include <string_view>

#include "ovt/status.h"

namespace ovt::api {

// Forgets the calling thread's last error: ovt_last_error() returns an empty buffer and ovt_last_error_json()
// "null" until the next set_last_error() on this thread.
void clear_last_error() noexcept;

// Records a Diagnostic (severity Error, no span) for the calling thread. When the FlatBuffer cannot be built (out of
// memory) the previous detail is cleared instead, so a reader never sees a stale diagnostic.
void set_last_error(std::string_view code, std::string_view message, std::string_view spec_ref) noexcept;

// The same with a bit span (ParseError positions, chapter 7 §7.2.4).
void set_last_error(std::string_view code, std::string_view message, std::string_view spec_ref, uint64_t bit_offset,
                    uint32_t bit_length) noexcept;

// Classifies the exception in flight, records it as the last error and returns the status the entry point
// returns (§12.3.1 rule 8). Call it inside a catch handler only. ovt::io::IoError and ovt::cache::CacheError keep
// their own status (API-0004), ovt::index::UnsupportedCodec is OVT_E_UNSUPPORTED (API-0004), ovt::ParseError is
// OVT_E_CORRUPT with the parser's code and bit offset, std::bad_alloc is OVT_E_NOMEM (API-0002), anything else is
// OVT_E_INTERNAL (API-0001). `module` names the log module of the debug line that carries the exception text.
ovt_status record_current_exception(std::string_view module) noexcept;

// Runs `fn` (returning ovt_status) between clear_last_error() and record_current_exception(): the one boundary
// guard of rule 8 for entry points that are written as a lambda.
template <class Fn>
ovt_status guarded(std::string_view module, Fn&& fn) noexcept {
  clear_last_error();
  try {
    return fn();
  } catch (...) {
    return record_current_exception(module);
  }
}

// guarded() for an entry point that returns something other than an ovt_status (a string, a count, a buffer):
// `fn` returns the value, and `fallback` is returned when it throws, after the exception is recorded (WI-1.511b).
template <class T, class Fn>
T guarded_or(std::string_view module, T fallback, Fn&& fn) noexcept {
  clear_last_error();
  try {
    return fn();
  } catch (...) {
    (void)record_current_exception(module);
    return fallback;
  }
}

}  // namespace ovt::api

#endif  // OVT_SRC_API_LAST_ERROR_HPP
