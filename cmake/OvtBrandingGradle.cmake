# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Keeps `ovt.productName` and `ovt.applicationId` of android/gradle.properties equal to the branding module
# (WI-0.606b). Script mode only:
#   cmake -DOVT_GRADLE_PROPERTIES=android/gradle.properties [-DMODE=check|sync] [-DOVT_PRODUCT_NAME=Foo ...] \
#         -P cmake/OvtBrandingGradle.cmake
# MODE=check (default) exits non-zero and names the key when a value differs; MODE=sync rewrites the two lines.

include("${CMAKE_CURRENT_LIST_DIR}/OvtBranding.cmake")
ovt_branding_gradle_keys(_product_name _application_id)

if(NOT OVT_GRADLE_PROPERTIES OR NOT EXISTS "${OVT_GRADLE_PROPERTIES}")
  message(FATAL_ERROR "OVT_GRADLE_PROPERTIES must name an existing file, got '${OVT_GRADLE_PROPERTIES}'")
endif()
if(NOT MODE)
  set(MODE check)
endif()

file(READ "${OVT_GRADLE_PROPERTIES}" _text)
set(_failed FALSE)
foreach(_pair "ovt.productName|${_product_name}" "ovt.applicationId|${_application_id}")
  string(REPLACE "|" ";" _kv "${_pair}")
  list(GET _kv 0 _key)
  list(GET _kv 1 _want)
  string(REPLACE "." "\\." _key_re "${_key}")
  if(NOT _text MATCHES "(^|\n)${_key_re}=([^\n]*)")
    message(FATAL_ERROR "${OVT_GRADLE_PROPERTIES}: key ${_key} is missing")
  endif()
  set(_have "${CMAKE_MATCH_2}")
  if(NOT _have STREQUAL _want)
    if(MODE STREQUAL "sync")
      string(REGEX REPLACE "(^|\n)${_key_re}=[^\n]*" "\\1${_key}=${_want}" _text "${_text}")
    else()
      message(SEND_ERROR "${OVT_GRADLE_PROPERTIES}: ${_key} is '${_have}', branding says '${_want}'")
      set(_failed TRUE)
    endif()
  endif()
endforeach()
if(MODE STREQUAL "sync")
  file(WRITE "${OVT_GRADLE_PROPERTIES}" "${_text}")
endif()
