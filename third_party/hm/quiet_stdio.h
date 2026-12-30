// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Forced into every translation unit of OVT's build of the HM libraries (third_party/hm/CMakeLists.txt, -include /
// /FI). HM writes its per-picture trace ("POC    8 TId: 0 ( B-SLICE, QP 33 ) ..." in TDecGop::filterPicture()),
// its hash-check lines and its warnings with unconditional printf() calls to stdout, which `ovt analyze -f json`
// uses for its document (issue #1597). HM-18.0 has no verbosity switch, and OVT builds HM unmodified (chapter 07
// §7.6.4), so the calls are compiled out here: <cstdio> is included first, then printf() becomes a no-op macro for
// HM's own code only. fprintf(stderr, ...) and HM's decoding are untouched; the plugin reports what matters as OVT
// Diagnostics.
#ifndef OVT_HM_QUIET_STDIO_H
#define OVT_HM_QUIET_STDIO_H
#include <stdio.h>
#include <cstdio>
#undef printf
#define printf(...) ((void)0)
#endif
