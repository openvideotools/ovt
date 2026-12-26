// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where the Picture panel shows a renderer error (chapter 10 §10.2.7, chapter 11 §11.3.2 "Errors"; #1501). The
// §10.2.7 error state, which replaces the picture, is only for a surface that could not be created. Any other error
// (an overlay pass, a failed switch to NATIVE output) comes beside a picture that still renders: a red one-line badge
// with a Details link, and one Diagnostics entry with the stable code.

#ifndef OVT_APP_RENDER_ERROR_H
#define OVT_APP_RENDER_ERROR_H

#include <QString>

namespace ovt::app {

struct RenderErrorView {
  QString state;     // the error-state sentence instead of the picture; "" while the picture renders
  QString badge;     // the one-line badge over a rendered picture; "" when none
  QString code;      // the leading stable code of the error ("RND-0002"), "" when it has none
  QString message;   // the error without its code, for the Diagnostics entry
  int severity = 2;  // DiagnosticsModel severity: 1 Warning for the RND codes chapter 10 §10.8 registers as warnings,
                     // else 2 Error
};

// `error` is VideoSurface::last_error() (or the host's own reason); `init_failed` says that no surface exists.
[[nodiscard]] RenderErrorView render_error_view(const QString& error, bool init_failed);

// SPEC-ASSUMPTION(#1530): the RND-0080 Warning for overlay pass group `index` (the bit index of
// ovt::render::OverlayPass), "RND-0080 overlay pass fill unavailable: <reason>", as libovt-render logs it.
[[nodiscard]] QString overlay_pass_message(int index, const QString& reason);

}  // namespace ovt::app

#endif  // OVT_APP_RENDER_ERROR_H
