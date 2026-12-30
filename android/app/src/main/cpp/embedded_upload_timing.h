// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.411's device record hook (#1736), debug APKs only (OvtNativeTest.timeHdrUpload): since WI-A.454 part b2 the
// HDR sibling has no VideoSurface of its own, so the upload is timed on a VideoSurface of this hook's own, EMBEDDED on
// a GLES 3 context of its own, created for the timing and destroyed after it (Reviewer D's three conditions: the line
// names that context's GL, the test runs with the app idle, and WI-A.411.md has an "EMBEDDED context" row).

#pragma once

#include <string>

namespace ovt::android_shell {

// Uploads a 3840x2160 10-bit 4:2:0 limited-range BT.2020 PQ picture `frames` times through set_frame (a new
// generation each time), with the R16F fallback forced when `force_half`. Returns one line
// "frames= force_half= median_ms= max_ms= gl='EMBEDDED GL: GL_VERSION <v>, compute yes|no, r16 yes|no|forced,
// subnormals yes|no|n/a' error=" (the words of the NATIVE GL line, taken before the fallback is forced), or
// "error=<why>" when nothing was timed. Call on the UI thread; it leaves no context current.
std::string hdr_time_upload_for_test(bool force_half, int frames) noexcept;

// WI-A.407 (§10.5.7, #1089): on a VideoSurface of its own, EMBEDDED on the same kind of context, shows a 256x128 10-bit
// 4:2:0 PQ picture of distinct codes at zoom 1 (the R16F fallback forced when `force_half`), picks every sample and
// compares Pick.code[] with the CPU copy. Returns "samples= wrong= force_half= window_bytes= downloads= centre_nits=
// gl='EMBEDDED GL: ...' first_wrong='<x,y got Y U V want Y U V>' error=", or "error=<why>". UI thread; it leaves no
// context current.
std::string probe_codes_for_test(bool force_half) noexcept;

}  // namespace ovt::android_shell
