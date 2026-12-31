cmake_minimum_required(VERSION 3.28)

project(LaVista LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJC OBJCXX)
endif()
enable_testing()

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(LaVista_IS_TOP_LEVEL ON)
else()
    set(LaVista_IS_TOP_LEVEL OFF)
endif()

set(LaVista_ROOT "${CMAKE_CURRENT_LIST_DIR}" CACHE INTERNAL "")

if(TARGET libauxid)
    message(STATUS "LaVista: Using external LibAuxid provided by parent project")
else()
    message(STATUS "LaVista: Building standalone, using local LibAuxid submodule")
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/libauxid/CMakeLists.txt")
        message(FATAL_ERROR "LibAuxid submodule missing! Run: git submodule update --init --recursive")
    endif()
    add_subdirectory(libauxid)
endif()

auxid_setup_project()

option(LaVista_BUILD_TESTS "Build unit tests" ${LaVista_IS_TOP_LEVEL})
option(LaVista_BUILD_EXAMPLES "Build examples" ${LaVista_IS_TOP_LEVEL})

# Automation affordances (scripted eval in the content webview, synthesized
# external file drops). ON for development and QA builds; a shipping build sets
# it OFF, which drops the implementations but keeps the declarations, so the
# API is the same in both.
option(LAVISTA_TEST_AFFORDANCES "Compile LaVista's scripted test/automation affordances" ON)
if(LAVISTA_TEST_AFFORDANCES)
    set(LAVISTA_TEST_AFFORDANCES_VALUE 1)
else()
    set(LAVISTA_TEST_AFFORDANCES_VALUE 0)
endif()

# WindowTests opens a real window, so it needs a desktop session. It is always built with the tests;
# this option adds it to ctest. CI turns it on (under Xvfb on Linux).
option(LAVISTA_WINDOW_TESTS "Run WindowTests (needs a display) as part of ctest" OFF)

include(cmake/find_deps.cmake)
include(cmake/LaVistaEmbedBundle.cmake)

option(LaVista_BUILD_SHARED_C "Build the C API as a shared library, for programs of any compiler" ${LaVista_IS_TOP_LEVEL})

add_subdirectory(src)

if(LaVista_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(LaVista_BUILD_TESTS)
    add_subdirectory(tests)
endif()
