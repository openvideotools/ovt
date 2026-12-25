# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The Python package `ovt` (chapter 12 §12.4): the pybind11 extension ovt._core (target ovt_py, WI-4.540) over the C API,
# the pure-Python object model in ovt/*.py and the generated FlatBuffers readers ovt/fb/ (WI-0.095).

# ---- WI-4.540: ovt_py --------------------------------------------------------------------------------------------
# OVT_BUILD_PYTHON=ON requires Python >= 3.11 development files and pybind11 (the wheel build, chapter 12 §12.4.1).
# pybind11 comes from PyPI (python -m pybind11 --cmakedir), not the vcpkg port (#1133), and ovt_py links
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
  # WI-4.541 (#1239): the YUView exporter and the block-tree lookup behind FrameAnalysis are C++ helpers (chapter 06
  # D22) that libovt_core does not export, so their three sources are compiled into the extension. They need only
  # the generated model header and the FlatBuffers headers.
  set(_ovt_py_model_dir "${PROJECT_SOURCE_DIR}/core/src/model")
  pybind11_add_module(ovt_py MODULE src/_core.cpp src/_analysis.cpp "${_ovt_py_model_dir}/yuview_csv.cpp"
                      "${_ovt_py_model_dir}/tree.cpp" "${_ovt_py_model_dir}/grid.cpp")
  set_target_properties(ovt_py PROPERTIES OUTPUT_NAME _core)
  # The C API is the only way into libovt_core's own state (§12.4.1): the extension links its exported symbols and
  # never ovt_core_objects; the model helpers above are self-contained.
  target_link_libraries(ovt_py PRIVATE ovt::core ovt::flags ovt_schemas)
  target_include_directories(ovt_py PRIVATE "${PROJECT_SOURCE_DIR}/core/include")
  if(OVT_BUILD_PYTHON)
    # The wheel puts libovt_core next to the extension in ovt/ (WI-4.540 part b bundles it).
    if(APPLE)
      set_target_properties(ovt_py PROPERTIES INSTALL_RPATH "@loader_path")
    else()
      set_target_properties(ovt_py PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif()
    install(TARGETS ovt_py LIBRARY DESTINATION ovt COMPONENT python)
    # The wheel carries libovt_core beside the extension (§12.4.1; RPATH $ORIGIN / @loader_path,
    # cmake/OvtInstall.cmake). A wheel stores symlinks as copies, so only its SONAME file goes in (the name the loader
    # asks for). Its dependencies, the core FFmpeg flavour included, are grafted by auditwheel (ovt.libs/) and delocate
    # (ovt/.dylibs/) from the build tree; a copy installed here as well would ship unused beside the grafted one
    # (#1413, checked by tools/ci/wheel-check-runtime.sh).
    install(FILES "$<TARGET_FILE:ovt_core>" DESTINATION ovt RENAME "$<TARGET_SONAME_FILE_NAME:ovt_core>"
            COMPONENT python)
    # install(FILES) is not stripped by `cmake --install --strip` (scikit-build-core's install.strip); strip the
    # bundled libraries here so the wheel carries no debug info (-x keeps the dynamic symbol table on macOS).
    if(CMAKE_STRIP)
      install(
        CODE "
        if(CMAKE_INSTALL_DO_STRIP)
          file(GLOB _libs \"\${CMAKE_INSTALL_PREFIX}/ovt/lib*.so.*\" \"\${CMAKE_INSTALL_PREFIX}/ovt/lib*.dylib\")
          foreach(_lib IN LISTS _libs)
            execute_process(COMMAND \"${CMAKE_STRIP}\" $<IF:$<PLATFORM_ID:Darwin>,-x,--strip-unneeded> \"\${_lib}\"
                            COMMAND_ERROR_IS_FATAL ANY)
          endforeach()
        endif()"
        COMPONENT python)
    endif()
    # Licence texts of OVT and every bundled library, plus the pin table naming them, into the wheel's
    # *.dist-info/licenses/ (SKBUILD_METADATA_DIR is set by scikit-build-core only).
    if(SKBUILD_METADATA_DIR)
      install(DIRECTORY "${PROJECT_SOURCE_DIR}/LICENSES/" DESTINATION "${SKBUILD_METADATA_DIR}/licenses"
              COMPONENT python)
      install(FILES "${PROJECT_SOURCE_DIR}/third_party/VERSIONS.md" DESTINATION "${SKBUILD_METADATA_DIR}/licenses"
              COMPONENT python)
    endif()
    install(
      FILES ovt/__init__.py
            ovt/_analysis.py
            ovt/_container.py
            ovt/_errors.py
            ovt/_fb.py
            ovt/_picture.py
            ovt/_stream.py
            ovt/_core.pyi
            ovt/py.typed
      DESTINATION ovt
      COMPONENT python)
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
    if(OVT_PY_ENABLED)
      # WI-4.216a/b: the derived container views (samples, fragments, hdr_metadata, encryption, bytes, edit_list,
      # ts_timing) and to_json/to_pandas; the corpus-backed cases skip when OVT_CORPORA_DIR lacks the entry.
      add_test(NAME python_container_pytest COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider
                                                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_container.py")
      set(_container_env "PYTHONPATH=${_stage};OVT_TEST_DATA_DIR=${PROJECT_SOURCE_DIR}/core/tests/data")
      list(APPEND _container_env "OVT_CORPORA_DIR=${OVT_CORPORA_DIR}")
      set_tests_properties(python_container_pytest PROPERTIES LABELS "fast;python" TIMEOUT 120 ENVIRONMENT
                                                              "${_container_env}")
      unset(_container_env)
    endif()
    if(OVT_PY_ENABLED AND TARGET ovt_plugin_mock_planes)
      # WI-4.541: Stream.analyze over the plane-emitting mock analysis plugin (found through OVT_PLUGIN_PATH, which the
      # process registry reads once, so this is its own pytest process) and the WI-0.093 golden FrameAnalysis.
      add_dependencies(ovt_py_stage ovt_plugin_mock_planes)
      add_test(NAME python_analysis_pytest COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider
                                                   "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_analysis.py")
      set_tests_properties(
        python_analysis_pytest
        PROPERTIES
          LABELS
          "fast;python"
          TIMEOUT
          180
          ENVIRONMENT
          "PYTHONPATH=${_stage};OVT_TEST_DATA_DIR=${PROJECT_SOURCE_DIR}/core/tests/data;OVT_GOLDEN_DIR=${PROJECT_SOURCE_DIR}/core/tests/golden;OVT_PLUGIN_PATH=${OVT_MOCK_PLUGIN_ROOT}/planes"
      )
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

# ---- WI-4.305: the ovt-sidecar package (chapter 9 §9.7.5) -------------------------------------------------------
# Pure Python, its own wheel (python/ovt_sidecar/pyproject.toml). The protocol round trip runs against a fake host
# wherever POSIX shared memory exists; its ColorVideoVDP cases skip unless `pip install ./python/ovt_sidecar[cvvdp]`.
if(OVT_BUILD_TESTS AND NOT ANDROID AND NOT WIN32)
  find_package(Python3 3.9 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import pytest, numpy, _posixshmem"
                    RESULT_VARIABLE _ovt_no_py_sidecar OUTPUT_QUIET ERROR_QUIET)
  else()
    set(_ovt_no_py_sidecar 1)
  endif()
  if(_ovt_no_py_sidecar EQUAL 0)
    add_test(NAME python_sidecar_pytest COMMAND "${Python3_EXECUTABLE}" -m pytest -q -p no:cacheprovider
                                                "${CMAKE_CURRENT_SOURCE_DIR}/ovt_sidecar/tests")
    set_tests_properties(python_sidecar_pytest PROPERTIES LABELS "fast;python" TIMEOUT 300 ENVIRONMENT
                                                          "PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}/ovt_sidecar")
  else()
    message(STATUS "pytest or numpy missing for ${Python3_EXECUTABLE}: python_sidecar_pytest not registered")
  endif()
  unset(_ovt_no_py_sidecar)
endif()
