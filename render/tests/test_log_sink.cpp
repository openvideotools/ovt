// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.400b (chapter 10 §10.11): libovt-render's log lines (the RND-* lines and libplacebo's messages) go through
// ovt_log_write(level, "render", code, msg) of chapter 12 §12.3.4 to the logger installed with ovt_set_logger, and
// nothing reaches stderr (§10.10).

#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <libplacebo/log.h>
#include <unistd.h>

#include "log/render_log.h"
#include "ovt/log.h"
#include "ovt/render/video_surface.h"

namespace {

using ovt::render::DisplayTarget;
using ovt::render::VideoSurface;

struct Line {
  int level;
  std::string module;
  std::string msg;
};

struct Captured {
  mutable std::mutex mutex;
  std::vector<Line> lines;
};

void capture(int level, const char* module, const char* msg, void* user) {
  auto* c = static_cast<Captured*>(user);
  const std::scoped_lock lock(c->mutex);
  c->lines.push_back({level, module != nullptr ? module : "", msg != nullptr ? msg : ""});
}

// Installs `capture` for the scope and restores the default (silent) logger and threshold after it.
class LoggerScope {
 public:
  explicit LoggerScope(int threshold = OVT_LOG_WARN) {
    ovt_set_log_level(threshold);
    ovt_set_logger(&capture, &captured_);
  }
  ~LoggerScope() {
    ovt_set_logger(nullptr, nullptr);
    ovt_set_log_level(OVT_LOG_WARN);
  }
  LoggerScope(const LoggerScope&) = delete;
  LoggerScope& operator=(const LoggerScope&) = delete;
  LoggerScope(LoggerScope&&) = delete;
  LoggerScope& operator=(LoggerScope&&) = delete;

  [[nodiscard]] std::vector<Line> lines() const {
    const std::scoped_lock lock(captured_.mutex);
    return captured_.lines;
  }

 private:
  Captured captured_;
};

// Points file descriptor 2 at a temporary file for the scope; text() returns what was written to it.
class StderrCapture {
 public:
  StderrCapture() : file_(std::tmpfile()) {
    REQUIRE(file_ != nullptr);
    (void)std::fflush(stderr);
    saved_ = ::dup(STDERR_FILENO);
    REQUIRE(saved_ >= 0);
    REQUIRE(::dup2(::fileno(file_), STDERR_FILENO) >= 0);
  }
  ~StderrCapture() {
    restore();
    if (file_ != nullptr) {
      (void)std::fclose(file_);
    }
  }
  StderrCapture(const StderrCapture&) = delete;
  StderrCapture& operator=(const StderrCapture&) = delete;
  StderrCapture(StderrCapture&&) = delete;
  StderrCapture& operator=(StderrCapture&&) = delete;

  std::string text() {
    restore();
    std::string out;
    std::rewind(file_);
    for (int c = std::fgetc(file_); c != EOF; c = std::fgetc(file_)) {
      out.push_back(static_cast<char>(c));
    }
    return out;
  }

 private:
  void restore() {
    if (saved_ >= 0) {
      (void)std::fflush(stderr);
      (void)::dup2(saved_, STDERR_FILENO);
      (void)::close(saved_);
      saved_ = -1;
    }
  }

  std::FILE* file_;
  int saved_ = -1;
};

// A target init() refuses before it touches any GPU, so the test needs no Vulkan device (§10.2.7, RND-0002).
DisplayTarget zero_width_target() {
  DisplayTarget t;
  t.kind = DisplayTarget::Kind::OffscreenTexture;
  t.width = 0;
  t.height = 16;
  return t;
}

}  // namespace

TEST_CASE("render_test_log_sink: AT1 a failed init() sends RND-0002 to the installed logger, not to stderr",
          "[fast][render]") {
  const LoggerScope logger;
  StderrCapture err;
  auto surface = VideoSurface::create();
  REQUIRE(surface != nullptr);
  CHECK_FALSE(surface->init(zero_width_target()));
  const std::string printed = err.text();

  CHECK(std::string(surface->last_error()).rfind("RND-0002 renderer init failed: ", 0) == 0);
  const std::vector<Line> lines = logger.lines();
  REQUIRE(lines.size() == 1);
  CHECK(lines[0].level == OVT_LOG_ERROR);
  CHECK(lines[0].module == "render");
  CHECK(lines[0].msg == "[RND-0002] renderer init failed: offscreen target: width and height must be positive");
  CHECK(printed.empty());
}

TEST_CASE("render_test_log_sink: a named surface starts its lines with its log prefix", "[fast][render]") {
  const LoggerScope logger;
  auto surface = VideoSurface::create("render-test");
  CHECK_FALSE(surface->init(zero_width_target()));
  const std::vector<Line> lines = logger.lines();
  REQUIRE(lines.size() == 1);
  CHECK(lines[0].msg ==
        "[RND-0002] render-test: renderer init failed: offscreen target: width and height must be positive");
}

TEST_CASE("render_test_log_sink: AT2 with no logger installed nothing is printed and last_error() has RND-0002",
          "[fast][render]") {
  ovt_set_logger(nullptr, nullptr);  // the default, silent logger (FR-API-006; #1932)
  StderrCapture err;
  auto surface = VideoSurface::create();
  CHECK_FALSE(surface->init(zero_width_target()));
  const std::string printed = err.text();
  CHECK(printed.empty());
  CHECK(std::string(surface->last_error()) ==
        "RND-0002 renderer init failed: offscreen target: width and height must be positive");
}

TEST_CASE("render_test_log_sink: libplacebo's messages arrive at their mapped level", "[fast][render]") {
  const LoggerScope logger(OVT_LOG_TRACE);
  StderrCapture err;
  std::string surface = "studio";  // the pl_log_params.log_priv of a surface created as "studio"
  ovt::render::detail::placebo_log_cb(&surface, PL_LOG_WARN, "a warning");
  ovt::render::detail::placebo_log_cb(nullptr, PL_LOG_ERR, "an error");
  ovt::render::detail::placebo_log_cb(nullptr, PL_LOG_DEBUG, nullptr);  // ignored, no crash
  CHECK(err.text().empty());
  const std::vector<Line> lines = logger.lines();
  REQUIRE(lines.size() == 2);
  CHECK(lines[0].level == OVT_LOG_WARN);
  CHECK(lines[0].module == "render");
  CHECK(lines[0].msg == "studio: libplacebo: a warning");
  CHECK(lines[1].level == OVT_LOG_ERROR);
  CHECK(lines[1].msg == "libplacebo: an error");
}

TEST_CASE("render_test_log_sink: lines below the threshold are dropped", "[fast][render]") {
  const LoggerScope logger(OVT_LOG_WARN);
  ovt::render::detail::placebo_log_cb(nullptr, PL_LOG_INFO, "info is below warn");
  ovt::render::detail::write_line("render", "RND-0011 B converted: 420→444", OVT_LOG_ERROR);  // Info by its code
  ovt::render::detail::write_line("render", "RND-0020 unknown H.273 code 99 for primaries, assuming 709",
                                  OVT_LOG_INFO);  // Warning by its code
  const std::vector<Line> lines = logger.lines();
  REQUIRE(lines.size() == 1);
  CHECK(lines[0].level == OVT_LOG_WARN);
  CHECK(lines[0].msg == "[RND-0020] unknown H.273 code 99 for primaries, assuming 709");
}

TEST_CASE("render_test_log_sink: pl_log_level maps to OVT_LOG_*", "[fast][render]") {
  using ovt::render::detail::ovt_level_from_placebo;
  CHECK(ovt_level_from_placebo(PL_LOG_FATAL) == OVT_LOG_FATAL);
  CHECK(ovt_level_from_placebo(PL_LOG_ERR) == OVT_LOG_ERROR);
  CHECK(ovt_level_from_placebo(PL_LOG_WARN) == OVT_LOG_WARN);
  CHECK(ovt_level_from_placebo(PL_LOG_INFO) == OVT_LOG_INFO);
  CHECK(ovt_level_from_placebo(PL_LOG_DEBUG) == OVT_LOG_DEBUG);
  CHECK(ovt_level_from_placebo(PL_LOG_TRACE) == OVT_LOG_TRACE);
}

TEST_CASE("render_test_log_sink: the RND code is split off the line and sets the §10.10 level", "[fast][render]") {
  using ovt::render::detail::rnd_code_level;
  using ovt::render::detail::split_code;
  const auto coded = split_code("RND-0080 overlay pass labels unavailable: x");
  CHECK(coded.code == "RND-0080");
  CHECK(coded.msg == "overlay pass labels unavailable: x");
  const auto plain = split_code("NATIVE GL: GL_VERSION 3.2, r16 yes");
  CHECK(plain.code.empty());
  CHECK(plain.msg == "NATIVE GL: GL_VERSION 3.2, r16 yes");
  CHECK(split_code("RND-00 short").code.empty());
  CHECK(split_code("RND-0002").code.empty());  // a code with no message is not split
  CHECK(rnd_code_level("RND-0001", OVT_LOG_INFO) == OVT_LOG_ERROR);
  CHECK(rnd_code_level("RND-0040", OVT_LOG_INFO) == OVT_LOG_WARN);
  CHECK(rnd_code_level("RND-0031", OVT_LOG_ERROR) == OVT_LOG_INFO);
  CHECK(rnd_code_level("RND-9999", OVT_LOG_DEBUG) == OVT_LOG_DEBUG);
  CHECK(rnd_code_level("", OVT_LOG_INFO) == OVT_LOG_INFO);
}
