// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt/status.h entry points (chapter 12 §12.3.3) except ovt_status_string, which lives in
// core/src/log/status_strings.cpp (WI-1.512), and the thread-local pair ovt_last_error() / ovt_last_error_json(),
// which lives next to its storage in core/src/api/last_error.cpp (WI-1.511).

#include "ovt/status.h"

extern "C" {

OVT_API void ovt_buffer_free(ovt_Buffer* buf) noexcept {
  if (buf == nullptr) {
    return;
  }
  // Caller-owned buffers (§12.3.1 rule 3a) are allocated with new[] by the API that hands them out
  // (core/src/api/*.cpp) and released here; a zeroed buffer is a no-op.
  delete[] buf->data;  // NOLINT(cppcoreguidelines-owning-memory): the one release point of rule 3a
  buf->data = nullptr;
  buf->size = 0;
}

}  // extern "C"
