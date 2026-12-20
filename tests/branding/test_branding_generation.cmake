# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-0.606b: Branding.qml and the Gradle keys follow cmake/OvtBranding.cmake (tests branding_qml and
# branding_gradle_keys). Run as: cmake -DSOURCE_DIR=<repo> -DWORK_DIR=<dir> -P test_branding_generation.cmake

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# --- Branding.qml: defaults and an override with characters that need escaping in a QML string.
file(WRITE "${WORK_DIR}/gen_qml.cmake"
     "include(\"${SOURCE_DIR}/cmake/OvtBranding.cmake\")\n"
     "ovt_branding_generate_qml(\"${SOURCE_DIR}/app/qml/Branding.qml.in\" \"\${OUT}\")\n")

function(gen_qml out)
  execute_process(COMMAND "${CMAKE_COMMAND}" ${ARGN} "-DOUT=${out}" -P "${WORK_DIR}/gen_qml.cmake" RESULT_VARIABLE rc
                  ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "generating ${out} failed: ${err}")
  endif()
endfunction()

gen_qml("${WORK_DIR}/default.qml")
file(READ "${WORK_DIR}/default.qml" qml)
foreach(expected "productName: \"OVT Studio\"" "shortName: \"OVT\"" "cliName: \"ovt\""
                 "bundleId: \"org.openvideotools.studio\"")
  if(NOT qml MATCHES "${expected}")
    message(FATAL_ERROR "default Branding.qml lacks ${expected}:\n${qml}")
  endif()
endforeach()

gen_qml("${WORK_DIR}/foo.qml" "-DOVT_PRODUCT_NAME=Foo \"Q\"" -DOVT_ORG_DOMAIN=example.org)
file(READ "${WORK_DIR}/foo.qml" qml)
if(NOT qml MATCHES "productName: \"Foo \\\\\"Q\\\\\"\"" OR NOT qml MATCHES "bundleId: \"org.example.fooq\"")
  message(FATAL_ERROR "overridden Branding.qml is wrong:\n${qml}")
endif()
if(qml MATCHES "@[A-Z_]+@")
  message(FATAL_ERROR "unreplaced placeholder in Branding.qml:\n${qml}")
endif()

# --- Gradle keys: the checked-in file matches the defaults; a rename is reported by key; sync repairs it.
set(props "${SOURCE_DIR}/android/gradle.properties")
function(gradle mode)
  execute_process(COMMAND "${CMAKE_COMMAND}" "-DOVT_GRADLE_PROPERTIES=${props}" "-DMODE=${mode}" ${ARGN} -P
                          "${SOURCE_DIR}/cmake/OvtBrandingGradle.cmake" RESULT_VARIABLE rc ERROR_VARIABLE err)
  set(GRADLE_RC ${rc} PARENT_SCOPE)
  set(GRADLE_ERR "${err}" PARENT_SCOPE)
endfunction()

gradle(check)
if(NOT GRADLE_RC EQUAL 0)
  message(FATAL_ERROR "android/gradle.properties is out of step with the branding module: ${GRADLE_ERR}")
endif()

gradle(check -DOVT_PRODUCT_NAME=Foo -DOVT_ORG_DOMAIN=example.org)
if(GRADLE_RC EQUAL 0 OR NOT GRADLE_ERR MATCHES "ovt.productName" OR NOT GRADLE_ERR MATCHES "ovt.applicationId")
  message(FATAL_ERROR "a renamed branding must fail the check naming both keys (rc=${GRADLE_RC}): ${GRADLE_ERR}")
endif()

file(COPY "${props}" DESTINATION "${WORK_DIR}")
set(props "${WORK_DIR}/gradle.properties")
gradle(sync -DOVT_PRODUCT_NAME=Foo -DOVT_ORG_DOMAIN=example.org)
file(READ "${props}" text)
if(NOT text MATCHES "\novt.productName=Foo\n" OR NOT text MATCHES "\novt.applicationId=org.example.foo\n"
   OR NOT text MATCHES "ovt.abis=arm64-v8a;x86_64")
  message(FATAL_ERROR "sync did not rewrite exactly the two keys:\n${text}")
endif()
