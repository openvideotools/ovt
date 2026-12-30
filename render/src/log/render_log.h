// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// libovt-render's log lines (chapter 10 §10.10, WI-1.400b): every line goes through ovt_log_write() of chapter 12
// §12.3.4 with module "render", so it reaches the host's ovt_set_logger() callback exactly like the core's own lines
// (libovt-render cannot call the hidden ovt::log::write of libovt_core). Nothing is written to stdout or stderr.
// SPEC-ASSUMPTION(#1932): §10.10's stderr fallback "when no logger is installed" is dropped, since ovt/log.h offers no
// way to ask; with no logger the lines are dropped, as the core's are (FR-API-006). A non-default log_prefix starts the
// message; the level of a coded line is its §10.10 severity.
// Internal to libovt-render (render/src/); the functions are exported for the render tests only.

#ifndef OVT_RENDER_SRC_LOG_RENDER_LOG_H
#define OVT_RENDER_SRC_LOG_RENDER_LOG_H

#include <string>
#include <string_view>

#include <libplacebo/log.h>

#include "ovt/render/render_api.h"

namespace ovt::render::detail {

// The OVT_LOG_* level (ovt/log.h) of a libplacebo message level: fatal → OVT_LOG_FATAL, err → OVT_LOG_ERROR,
// warn → OVT_LOG_WARN, info → OVT_LOG_INFO, debug → OVT_LOG_DEBUG, trace (and anything finer) → OVT_LOG_TRACE.
OVT_RENDER_API int ovt_level_from_placebo(enum pl_log_level level);

// A renderer line split into its diagnostic code and message: "RND-0002 renderer init failed: …" gives code
// "RND-0002" and message "renderer init failed: …"; a line that does not start with "RND-<4 digits> " has no code
// and keeps its whole text.
struct CodedLine {
  std::string_view code;
  std::string_view msg;
};
OVT_RENDER_API CodedLine split_code(std::string_view line);

// The §10.10 severity of a registered RND code as an OVT_LOG_* level (Error → OVT_LOG_ERROR, Warning →
// OVT_LOG_WARN, Info → OVT_LOG_INFO); `fallback` for an empty or unregistered code.
OVT_RENDER_API int rnd_code_level(std::string_view code, int fallback);

// Writes one renderer line through ovt_log_write(level, "render", code, msg). The line's leading RND code, if any,
// becomes the code argument and sets the level (rnd_code_level); `level` is used for lines without a code. A
// `surface` name other than the default "render" (VideoSurface::create's log_prefix) starts the message as
// "<surface>: ", so the lines of two surfaces stay apart. Silent while no logger is installed (FR-API-006).
OVT_RENDER_API void write_line(std::string_view surface, std::string_view line, int level);

// The pl_log_params.log_cb of every pl_log libovt-render creates; `priv` is a const std::string* naming the surface
// (as write_line's `surface`), or nullptr for "render".
OVT_RENDER_API void placebo_log_cb(void* priv, enum pl_log_level level, const char* msg);

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_LOG_RENDER_LOG_H
