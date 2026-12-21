# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-0.606a acceptance test 3 (branding_bundle_id): cmake/OvtBranding.cmake derives the bundle id from the
# product name and the organisation domain. Run as: cmake -DSOURCE_DIR=<repo> -P test_branding_bundle_id.cmake

function(check_id expected)
  execute_process(
    COMMAND "${CMAKE_COMMAND}" ${ARGN} "-DBRANDING=${SOURCE_DIR}/cmake/OvtBranding.cmake" -P
            "${CMAKE_CURRENT_LIST_DIR}/print_bundle_id.cmake" OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
  string(STRIP "${out}${err}" out)
  if(NOT rc EQUAL 0 OR NOT out STREQUAL "${expected}")
    message(FATAL_ERROR "args '${ARGN}': expected '${expected}', got '${out}' (rc=${rc})")
  endif()
endfunction()

check_id("org.openvideotools.studio")
check_id("org.example.foo" -DOVT_PRODUCT_NAME=Foo -DOVT_ORG_DOMAIN=example.org)
check_id("org.example.studio" -DOVT_ORG_DOMAIN=example.org)
check_id("com.acme.foo" -DOVT_PRODUCT_NAME=Foo -DOVT_BUNDLE_ID_PREFIX=com.acme)
# Product name shorter than, or equal to, the short name: no substring error, the whole name is the slug.
check_id("org.openvideotools.qt" -DOVT_PRODUCT_NAME=Qt)
check_id("org.openvideotools.ovt" -DOVT_PRODUCT_NAME=OVT)
check_id("org.openvideotools.pro" "-DOVT_SHORT_NAME=O+T" "-DOVT_PRODUCT_NAME=O+T Pro")
