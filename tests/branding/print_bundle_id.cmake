# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Helper of test_branding_bundle_id.cmake: prints OVT_BUNDLE_ID after including the branding module.
include("${BRANDING}")
message("${OVT_BUNDLE_ID}")
