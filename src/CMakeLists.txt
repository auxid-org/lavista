add_library(LaVista STATIC
    cpp/internal.cpp
    cpp/page_html.cpp
    cpp/page_scripts.cpp
    cpp/page_server.cpp
    cpp/page_files.cpp
    cpp/window_management.cpp
    cpp/window_registry.cpp
    cpp/file_dialogs.cpp
    cpp/native_file_dialogs.cpp
    cpp/bundle_pack.cpp
    # The single navigation-policy decision. Plain C++ (not a module
    # unit) so it links beside the module TUs and is includable from the module-free
    # ObjC++ macOS glue; fed by each platform's engine hook.
    cpp/navigation_policy.cpp
)

target_sources(LaVista
    PUBLIC FILE_SET lavista_modules TYPE CXX_MODULES
        BASE_DIRS "${CMAKE_CURRENT_LIST_DIR}/modules"
        FILES
            "${CMAKE_CURRENT_LIST_DIR}/modules/lavista.definitions.cppm"
            "${CMAKE_CURRENT_LIST_DIR}/modules/lavista.internal.cppm"
            "${CMAKE_CURRENT_LIST_DIR}/modules/lavista.cppm"
)

target_include_directories(LaVista PRIVATE hpp)

# Compile-time switch for the scripted automation affordances (see the root
# LaVista CMakeLists). PRIVATE: only LaVista's own translation units branch on
# it; consumers see the same declarations either way.
target_compile_definitions(LaVista PRIVATE LAVISTA_TEST_AFFORDANCES=${LAVISTA_TEST_AFFORDANCES_VALUE})

if(WIN32)
    target_include_directories(LaVista PRIVATE hpp/platform/win64)
    target_compile_definitions(LaVista PRIVATE LAVISTA_NFD_EXTENDED=1)
    target_sources(LaVista PRIVATE
        cpp/platform/win64/display_management_win64.cpp
        cpp/platform/win64/webview_management_win64.cpp
        cpp/platform/win64/spa_bundle_loader_win64.cpp
        cpp/platform/win64/window_platform_win64.cpp
    )
    # DwmExtendFrameIntoClientArea (window shadow/border for the custom-title-bar window).
    # shlwapi: SHCreateStreamOnFileEx (drag-download file stream in the SPA handler).
    # ole32/shell32: DoDragDrop + SHCreateStdEnumFmtEtc (the native CF_HDROP drag source
    # that drags folders and multi-selections out of the window). Both arrive
    # transitively today via the file-dialog/webview dependencies; named here so the
    # drag source does not silently depend on someone else's link line.
    target_link_libraries(LaVista PRIVATE dwmapi shlwapi ole32 shell32)
elseif(APPLE)
    target_compile_definitions(LaVista PRIVATE LAVISTA_NFD_EXTENDED=1)
    # A native Cocoa/WKWebView implementation is selected below. Objective-C++
    # glue is kept module-free; the C++ translation unit owns the module seam.
    target_include_directories(LaVista PRIVATE hpp/platform/macos)
    target_sources(LaVista PRIVATE
        cpp/platform/macos/window_platform_macos.cpp
        cpp/platform/macos/window_platform_macos.mm
        cpp/platform/macos/spa_bundle_loader_macos.cpp
    )
    set_source_files_properties(cpp/platform/macos/window_platform_macos.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(LaVista PRIVATE "-framework Cocoa" "-framework WebKit")
    # The glue between C++ and Objective-C++ has C names, which must not leave the C library.
    set_target_properties(LaVista PROPERTIES CXX_VISIBILITY_PRESET hidden OBJCXX_VISIBILITY_PRESET hidden)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_include_directories(LaVista PRIVATE hpp/platform/linux)
    target_sources(LaVista PRIVATE
        cpp/platform/linux/display_management_linux.cpp
        cpp/platform/linux/spa_bundle_loader_linux.cpp
        cpp/platform/linux/window_platform_linux.cpp
    )
else()
    target_include_directories(LaVista PRIVATE hpp/platform/fallback)
    target_sources(LaVista PRIVATE
        cpp/platform/fallback/window_display_spa_fallback.cpp
    )
endif()

target_link_libraries(LaVista PUBLIC
    libauxid
)

# stb_image is vendored (see third_party/stb/README.md); only page_files.cpp includes it.
target_include_directories(LaVista SYSTEM PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../third_party/stb")

target_link_libraries(LaVista PRIVATE
    NativeFileDialog
    webview::core_static
)

set_target_properties(LaVista PROPERTIES CXX_SCAN_FOR_MODULES ON)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(X11 REQUIRED)
  target_link_libraries(LaVista PRIVATE X11::X11)
  if(LaVista_GTK4_CFLAGS_OTHER)
    target_compile_options(LaVista PUBLIC ${LaVista_GTK4_CFLAGS_OTHER})
  endif()
endif()

# The C API as a shared library, with everything inside. Programs of any C or C++ compiler can use it.
if(LaVista_BUILD_SHARED_C AND NOT EMSCRIPTEN)
    set(header "${CMAKE_CURRENT_LIST_DIR}/../include/lavista/lavista.h")
    file(STRINGS "${header}" version_lines REGEX "#define LAVISTA_VERSION_(MAJOR|MINOR|PATCH) [0-9]+")
    string(REGEX MATCHALL "[0-9]+" version "${version_lines}")
    list(JOIN version "." version)

    auxid_add_c_library(lavista_shared
        NAME lavista
        PREFIX lavista_
        VERSION ${version}
        SOURCES cpp/lavista_c.cpp
        INCLUDE_DIR "${CMAKE_CURRENT_LIST_DIR}/../include"
        HEADERS lavista/lavista.h lavista/lavista.hpp
        LINK LaVista libauxid
    )
endif()
