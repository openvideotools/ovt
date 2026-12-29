// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1501: where the Picture panel shows a renderer error (chapter 10 §10.2.7, chapter 11 §11.3.2 "Errors"). The error
// state replaces the picture only when no surface exists; any other error is a one-line badge beside the picture and
// a Diagnostics entry carrying its stable code.

#include <catch2/catch_test_macros.hpp>

#include <QString>

#include "render_error.h"

using ovt::app::render_error_view;
using ovt::app::RenderErrorView;

TEST_CASE("#1501: an error beside a rendered picture is a badge, not the error state", "[fast][gui]") {
  // What the Pixel Fold showed over its picture (#1501).
  const QString overlays =
      QStringLiteral("RND-0002 renderer init failed: overlays: overlay passes need libplacebo's Vulkan backend");
  const RenderErrorView v = render_error_view(overlays, false);
  CHECK(v.state.isEmpty());
  CHECK(v.badge == overlays);
  CHECK(v.code == QStringLiteral("RND-0002"));
  CHECK(v.message == QStringLiteral("renderer init failed: overlays: overlay passes need libplacebo's Vulkan backend"));
  CHECK(v.severity == 2);
}

TEST_CASE("#1501: the RND warning rows are Diagnostics warnings, the rest errors", "[fast][gui]") {
  CHECK(render_error_view(QStringLiteral("RND-0080 overlay pass fill unavailable: x"), false).severity == 1);
  CHECK(render_error_view(QStringLiteral("RND-0040 no HDR surface format; falling back to Srgb8"), false).severity ==
        1);
  CHECK(render_error_view(QStringLiteral("RND-0002 renderer init failed: swapchain: x"), true).severity == 2);
  CHECK(render_error_view(QStringLiteral("could not create the picture pipeline"), true).severity == 2);
  // §10.8: the two Android NATIVE fallbacks are Warnings (one Diagnostics row, no badge; #1844, WI-A.454 part b2).
  const RenderErrorView ten_bit = render_error_view(
      QStringLiteral(
          "RND-0051 10-bit EGL window surface unavailable on this GPU; HDR output disabled for this session"),
      false);
  CHECK(ten_bit.code == QStringLiteral("RND-0051"));
  CHECK(ten_bit.severity == 1);
  CHECK(
      render_error_view(QStringLiteral("RND-0050 ANativeWindow_setBuffersDataSpace failed; HDR output disabled"), false)
          .severity == 1);
}

TEST_CASE("#1501: a surface that could not be created shows the §10.2.7 error state", "[fast][gui]") {
  const QString init = QStringLiteral("RND-0002 renderer init failed: pl_gpu: pl_vulkan_create found no usable device");
  const RenderErrorView v = render_error_view(init, true);
  CHECK(v.state == init);
  CHECK(v.badge.isEmpty());
  CHECK(v.code == QStringLiteral("RND-0002"));
}

TEST_CASE("#1501: no error, a multi-line error and an error without a code", "[fast][gui]") {
  const RenderErrorView none = render_error_view(QString(), false);
  CHECK(none.state.isEmpty());
  CHECK(none.badge.isEmpty());
  CHECK(none.code.isEmpty());
  CHECK(none.message.isEmpty());
  CHECK(render_error_view(QStringLiteral("  \n"), true).state.isEmpty());

  const RenderErrorView lines = render_error_view(QStringLiteral("RND-0040 no HDR surface format\nsecond line"), false);
  CHECK(lines.badge == QStringLiteral("RND-0040 no HDR surface format"));
  CHECK(lines.code == QStringLiteral("RND-0040"));
  CHECK(lines.message == QStringLiteral("no HDR surface format\nsecond line"));

  // A host's own reason has no code; sub-families keep theirs.
  const RenderErrorView plain = render_error_view(QStringLiteral("no renderer"), false);
  CHECK(plain.code.isEmpty());
  CHECK(plain.message == QStringLiteral("no renderer"));
  CHECK(render_error_view(QStringLiteral("SYN-H265-0007 x"), false).code == QStringLiteral("SYN-H265-0007"));
  CHECK(render_error_view(QStringLiteral("RND-00021 x"), false).code.isEmpty());
}

// WI-A.408a (Spec rc126 (#1530)): the RND-0080 Warning of an unavailable overlay pass group, as libovt-render logs
// it.
TEST_CASE("render_error: RND-0080 names the pass group and keeps the reason", "[fast][gui]") {
  using ovt::app::overlay_pass_message;
  CHECK(overlay_pass_message(0, QStringLiteral("overlay texture format r16 is not sampleable")) ==
        QStringLiteral("RND-0080 overlay pass fill unavailable: overlay texture format r16 is not sampleable"));
  CHECK(overlay_pass_message(5, QStringLiteral("x")) ==
        QStringLiteral("RND-0080 overlay pass id buffer unavailable: x"));
  const RenderErrorView view = render_error_view(overlay_pass_message(1, QStringLiteral("x")), false);
  CHECK(view.code == QStringLiteral("RND-0080"));
  CHECK(view.severity == 1);  // a Warning
}
