include(FetchContent)

FetchContent_Declare(
  STB_CMake
  GIT_REPOSITORY https://github.com/I-A-S/stb-cmake
  GIT_TAG main
  SYSTEM
)
FetchContent_MakeAvailable(STB_CMake)

if(WIN32 OR APPLE)
  # The original Native File Dialog Windows backend builds filter specifications
  # in fixed 256-byte stack buffers. Use the maintained extended implementation,
  # whose IFileDialog filter storage is dynamically sized, and pin it so release
  # builds do not depend on a moving branch.
  set(NFD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(NFD_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    NFD
    GIT_REPOSITORY https://github.com/btzy/nativefiledialog-extended.git
    GIT_TAG 3cd252a8f7ca32419b1ca235c2990ba6a0ecba7c
    SYSTEM
  )
  FetchContent_MakeAvailable(NFD)
  add_library(NativeFileDialog ALIAS nfd)
else()
  # Keep the existing GTK4-capable backend on Linux until the portal migration
  # is handled as a separate dependency change. LaVista still validates and
  # bounds every filter before it reaches this implementation.
  FetchContent_Declare(
    NFD
    GIT_REPOSITORY https://github.com/I-A-S/nativefiledialog-cmake
    GIT_TAG f625d797f7d43ae779ac84801d98a053e50db01b
    SYSTEM
  )
  FetchContent_MakeAvailable(NFD)
endif()

FetchContent_Declare(
  webview
  GIT_REPOSITORY https://github.com/webview/webview
  GIT_TAG 0.12.0
  SYSTEM
)
set(WEBVIEW_BUILD_DOCS OFF)
set(WEBVIEW_BUILD_TESTS OFF)
set(WEBVIEW_BUILD_EXAMPLES OFF)
set(WEBVIEW_BUILD_STATIC_LIBRARY ON)
set(WEBVIEW_BUILD_SHARED_LIBRARY OFF)
set(WEBVIEW_MSWEBVIEW2_VERSION "1.0.2903.40" CACHE STRING "" FORCE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(WEBVIEW_WEBKITGTK_API 6.0)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LaVista_GTK4 REQUIRED gtk4>=4.6)
endif()
FetchContent_MakeAvailable(webview)

if(TARGET webview_core_static)
  set_target_properties(webview_core_static PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
endif()
