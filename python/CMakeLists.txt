# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The Python package `ovt` (chapter 12 §12.4): the pybind11 extension ovt._core (target ovt_py, WI-4.540) over the C API,
# the pure-Python object model in ovt/*.py and the generated FlatBuffers readers ovt/fb/ (WI-0.095).

# ---- WI-4.540: ovt_py --------------------------------------------------------------------------------------------
# OVT_BUILD_PYTHON=ON requires Python >= 3.11 development files and pybind11 (the wheel build, chapter 12 §12.4.1).
# SPEC-ASSUMPTION(#1133): pybind11 comes from PyPI (python -m pybind11 --cmakedir), not the vcpkg port, and ovt_py links
# the shared ovt::core that the wheel bundles.
# Without it, a test build still compiles and tests ovt_py when both are found (pip install -r
# tools/requirements-test.txt brings pybind11), so CI covers the bindings; sanitizer, fuzz, Android and
# cross-compiling builds skip it (an uninstrumented interpreter cannot load an ASan/TSan extension).
set(OVT_PY_ENABLED OFF)
if(OVT_BUILD_PYTHON
   OR (OVT_BUILD_TESTS
       AND NOT OVT_ENABLE_SANITIZERS
       AND NOT OVT_ENABLE_FUZZ
       AND NOT ANDROID
       AND NOT CMAKE_CROSSCOMPILING
      ))
  if(OVT_BUILD_PYTHON)
    set(_ovt_py_req REQUIRED)
  endif()
  find_package(Python3 3.11 COMPONENTS Interpreter Development.Module ${_ovt_py_req})
  if(Python3_FOUND AND NOT pybind11_DIR)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -m pybind11 --cmakedir OUTPUT_VARIABLE _ovt_pybind11_dir
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_ovt_pybind11_dir)
      set(pybind11_DIR "${_ovt_pybind11_dir}" CACHE PATH "pybind11 CMake package (python -m pybind11 --cmakedir)")
    endif()
  endif()
  if(Python3_FOUND)
    find_package(pybind11 2.11 CONFIG ${_ovt_py_req})
  endif()
  if(Python3_FOUND AND pybind11_FOUND)
    set(OVT_PY_ENABLED ON)
  else()
    message(STATUS "Python >= 3.11 development files or pybind11 not found: ovt_py (ovt._core) not built")
  endif()
  unset(_ovt_py_req)
endif()

if(OVT_PY_ENABLED)
  pybind11_add_module(ovt_py MODULE src/_core.cpp)
  set_target_properties(ovt_py PROPERTIES OUTPUT_NAME _core)
  # C API only (§12.4.1): the extension links libovt_core's exported symbols, never ovt_core_objects.
  target_link_libraries(ovt_py PRIVATE ovt::core ovt::flags)
  if(OVT_BUILD_PYTHON)
    # The wheel puts libovt_core next to the extension in ovt/ (WI-4.540 part b bundles it).
    if(APPLE)
      set_target_properties(ovt_py PROPERTIES INSTALL_RPATH "@loader_path")
    else()
      set_target_properties(ovt_py PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif()
    install(TARGETS ovt_py LIBRARY DESTINATION ovt COMPONENT python)
    install(FILES ovt/__init__.py ovt/_container.py ovt/_errors.py ovt/_fb.py ovt/_picture.py ovt/_stream.py
                  ovt/_core.pyi ovt/py.typed DESTINATION ovt COMPONENT python)
  endif()
endif()

# ---- WI-0.095: Python access to the schemas (chapter 06) ----------------------------------------------------
# The flatc-generated namespace package build/<preset>/generated/python/ovt/fb/ is never committed; it is installed
# next to python/ovt/model.py into the wheel's ovt/ package (chapter 13 §13.2.3).
if(OVT_BUILD_PYTHON)
  install(
    DIRECTORY "${OVT_GENERATED_DIR}/python/ovt/fb"
    DESTINATION ovt
    COMPONENT python
    FILES_MATCHING
    PATTERN "*.py")
  install(FILES ovt/model.py DESTINATION ovt COMPONENT python)
endif()

if(OVT_BUILD_TESTS)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import pytest, numpy, flatbuffers, zstandard"
                    RESULT_VARIABLE _ovt_no_py_model OUTPUT_QUIET ERROR_QUIET)
  else()
    set(_ovt_no_py_model 1)
  endif()
  if(_ovt_no_py_model EQUAL 0)
    # Stage the package as the wheel lays it out: generated ovt/fb + ovt/model.py (+ the generated empty ovt/__init__.py).
    set(_stage "${CMAKE_CURRENT_BINARY_DIR}/stage")
    add_custom_target(
      ovt_py_model_stage ALL
      COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_stage}"
      COMMAND "${CMAKE_COMMAND}" -E copy_directory "${OVT_GENERATED_DIR}/python/ovt" "${_stage}/ovt"
      COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_CURRENT_SOURCE_DIR}/ovt/model.py" "${_stage}/ovt/model.py"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ovt/model.py"
      COMMENT "Staging the ovt Python package for python/tests"
      VERBATIM)
    add_dependencies(ovt_py_model_stage ovt_schemas)
    if(OVT_PY_ENABLED)
      # WI-4.540: the object model and ovt._core join the stage (the model test runs without them, from the
      # generated empty ovt/__init__.py, when ovt_py is not built).
      file(GLOB _ovt_py_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ovt/*.py")
      add_custom_target(
        ovt_py_stage ALL
        COMMAND "${CMAKE_COMMAND}" -E copy ${_ovt_py_sources} "${_stage}/ovt/"
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:ovt_py>" "${_stage}/ovt/"
        COMMENT "Staging ovt._core and the ovt object model for python/tests"
        VERBATIM)
      add_dependencies(ovt_py_stage ovt_py ovt_py_model_stage)
      add_test(NAME python_api_pytest COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider
                                              "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_open.py")
      set_tests_properties(
        python_api_pytest PROPERTIES LABELS "fast;python" TIMEOUT 120 ENVIRONMENT
                                     "PYTHONPATH=${_stage};OVT_TEST_DATA_DIR=${PROJECT_SOURCE_DIR}/core/tests/data")
    endif()
    add_test(NAME python_model_pytest COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider
                                              "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_model.py")
    set_tests_properties(
      python_model_pytest PROPERTIES LABELS "fast;python" TIMEOUT 120 ENVIRONMENT
                                     "PYTHONPATH=${_stage};OVT_GOLDEN_DIR=${PROJECT_SOURCE_DIR}/core/tests/golden")
  else()
    message(STATUS "pytest, numpy, flatbuffers or zstandard missing for ${Python3_EXECUTABLE}: python_model_pytest not "
                   "registered (pip install -r tools/requirements-test.txt flatbuffers==25.12.19 numpy zstandard)")
  endif()
  unset(_ovt_no_py_model)
endif()
