# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Single source of the project's placeholder names (chapter 15 §15.7.4 name-change clause, WI-0.606).
# Every user-visible product name, bundle id and CLI name derives from the variables set here, so a rename
# before 1.0 is one change. Included by cmake/OvtOptions.cmake; do not hard-code the names elsewhere.
#
# Cache variables. Chapter 13 §13.2.2 gives defaults only for OVT_PRODUCT_NAME and OVT_CLI_NAME; the others are
# SPEC-ASSUMPTION(#1047): OVT_SHORT_NAME, OVT_ORG_DOMAIN, OVT_BUNDLE_ID_PREFIX defaults and the slug rule below.
#   OVT_PRODUCT_NAME       "OVT Studio"          product name shown to users, macOS bundle name
#   OVT_SHORT_NAME         "OVT"                 short form used in titles and logs
#   OVT_CLI_NAME           "ovt"                 command-line executable name
#   OVT_ORG_DOMAIN         "openvideotools.org"  organisation domain; the reversed domain is the id prefix
#   OVT_BUNDLE_ID_PREFIX   ""                    empty = derive from OVT_ORG_DOMAIN (org.openvideotools)
# Derived (normal variables, set here):
#   OVT_PRODUCT_SLUG       "studio"              lower-case identifier part of the product name
#   OVT_BUNDLE_ID          "org.openvideotools.studio"  macOS bundle id and Android applicationId
#
# SPEC-ASSUMPTION(#1046): this is WI-0.606a only. WI-0.606: generation of app/qml/Branding.qml and of the android/gradle.properties
# keys (ovt.productName, ovt.applicationId) and tools/rename_dry_run.sh follow in separate pull requests.

set(OVT_PRODUCT_NAME "OVT Studio" CACHE STRING "Product name compiled into the GUI/CLI")
set(OVT_SHORT_NAME "OVT" CACHE STRING "Short product name used in titles and logs")
set(OVT_CLI_NAME "ovt" CACHE STRING "CLI name compiled into the GUI/CLI")
set(OVT_ORG_DOMAIN "openvideotools.org" CACHE STRING "Organisation domain; its reverse is the default bundle id prefix")
set(OVT_BUNDLE_ID_PREFIX ""
    CACHE STRING "Reverse-DNS prefix of bundle and application ids; empty derives it from OVT_ORG_DOMAIN")

# Reverse the domain labels: openvideotools.org -> org.openvideotools.
if(OVT_BUNDLE_ID_PREFIX STREQUAL "")
  string(REPLACE "." ";" _ovt_labels "${OVT_ORG_DOMAIN}")
  list(REVERSE _ovt_labels)
  list(JOIN _ovt_labels "." OVT_BUNDLE_ID_PREFIX)
  unset(_ovt_labels)
endif()

# Slug: drop a leading short name when something follows it ("OVT Studio" -> "Studio"), lower-case, keep [a-z0-9].
set(_ovt_slug "${OVT_PRODUCT_NAME}")
if(_ovt_slug MATCHES "^${OVT_SHORT_NAME}[ \t]+(.+)$")
  set(_ovt_slug "${CMAKE_MATCH_1}")
endif()
string(TOLOWER "${_ovt_slug}" _ovt_slug)
string(REGEX REPLACE "[^a-z0-9]" "" OVT_PRODUCT_SLUG "${_ovt_slug}")
unset(_ovt_slug)

if(OVT_PRODUCT_SLUG STREQUAL "" OR NOT OVT_BUNDLE_ID_PREFIX MATCHES "^[a-z0-9]+(\\.[a-z0-9-]+)+$")
  message(
    FATAL_ERROR
      "OVT_PRODUCT_NAME='${OVT_PRODUCT_NAME}' and OVT_ORG_DOMAIN/OVT_BUNDLE_ID_PREFIX='${OVT_BUNDLE_ID_PREFIX}' "
      "must give a non-empty lower-case id (letters, digits, dots) for the bundle id")
endif()

set(OVT_BUNDLE_ID "${OVT_BUNDLE_ID_PREFIX}.${OVT_PRODUCT_SLUG}")
