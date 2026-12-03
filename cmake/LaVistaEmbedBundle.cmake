# LaVista: embed an SPA build directory into a consumer executable.
#
#   lavista_embed_bundle(<target> DIR <dist-dir>)
#
# Packs <dist-dir> into a .lvpack (tools/lvpack.py) and embeds it into <target>
# as a Windows RCDATA resource or a Linux ELF read-only blob. At runtime the app calls
# LaVista::load_embedded_bundle() to get a view of it and passes that as
# WindowCreateOptions::spa_bundle_pack, so the executable ships with no loose
# SPA files. Re-packs whenever the dist contents change.
#
# Requires Python 3. Windows uses the consuming target's RC language; Linux
# generates a tiny C++ translation unit whose inline `.incbin` assembly exposes
# stable symbols without enabling a separate CMake ASM toolchain.

function(lavista_embed_elf_blob target)
    cmake_parse_arguments(ARG "" "FILE;SYMBOL" "" ${ARGN})
    if(NOT ARG_FILE OR NOT ARG_SYMBOL)
        message(FATAL_ERROR "lavista_embed_elf_blob(${target}): FILE and SYMBOL are required")
    endif()
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "lavista_embed_elf_blob(${target}) is Linux-only")
    endif()

    get_filename_component(_blob "${ARG_FILE}" ABSOLUTE)
    if(_blob MATCHES "\"")
        message(FATAL_ERROR "lavista_embed_elf_blob(${target}): quotes in blob paths are unsupported")
    endif()

    set(_source "${CMAKE_CURRENT_BINARY_DIR}/${target}_${ARG_SYMBOL}.cpp")
    set(_source_content "asm(\n")
    string(APPEND _source_content "  \".section .rodata.${ARG_SYMBOL},\\\"a\\\",@progbits\\n\"\n")
    string(APPEND _source_content "  \".balign 16\\n\"\n")
    string(APPEND _source_content "  \".global ${ARG_SYMBOL}_start\\n\"\n")
    string(APPEND _source_content "  \".hidden ${ARG_SYMBOL}_start\\n\"\n")
    string(APPEND _source_content "  \"${ARG_SYMBOL}_start:\\n\"\n")
    string(APPEND _source_content "  \".incbin \\\"${_blob}\\\"\\n\"\n")
    string(APPEND _source_content "  \".global ${ARG_SYMBOL}_end\\n\"\n")
    string(APPEND _source_content "  \".hidden ${ARG_SYMBOL}_end\\n\"\n")
    string(APPEND _source_content "  \"${ARG_SYMBOL}_end:\\n\"\n")
    string(APPEND _source_content "  \".size ${ARG_SYMBOL}_start, ${ARG_SYMBOL}_end - ${ARG_SYMBOL}_start\\n\"\n")
    string(APPEND _source_content "  \".text\\n\"\n")
    string(APPEND _source_content ");\n")
    file(GENERATE OUTPUT "${_source}" CONTENT "${_source_content}")
    set_source_files_properties("${_source}" PROPERTIES GENERATED TRUE OBJECT_DEPENDS "${_blob}" CXX_SCAN_FOR_MODULES OFF)
    target_sources(${target} PRIVATE "${_source}")
endfunction()

function(lavista_embed_bundle target)
    cmake_parse_arguments(ARG "" "DIR" "" ${ARGN})
    if(NOT ARG_DIR)
        message(FATAL_ERROR "lavista_embed_bundle(${target}): DIR <dist-dir> is required")
    endif()
    if(NOT IS_DIRECTORY "${ARG_DIR}")
        message(FATAL_ERROR "lavista_embed_bundle(${target}): DIR '${ARG_DIR}' is not a directory")
    endif()

    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    set(_packer "${LaVista_ROOT}/tools/lvpack.py")
    set(_pack "${CMAKE_CURRENT_BINARY_DIR}/${target}_lavista_bundle.lvpack")

    # Re-pack when any file under the dist dir changes. CONFIGURE_DEPENDS asks
    # CMake to re-glob so newly added files are picked up on the next build.
    file(GLOB_RECURSE _dist_files CONFIGURE_DEPENDS "${ARG_DIR}/*")

    add_custom_command(
        OUTPUT "${_pack}"
        COMMAND "${Python3_EXECUTABLE}" "${_packer}" "${ARG_DIR}" "${_pack}"
        DEPENDS "${_packer}" ${_dist_files}
        COMMENT "lvpack: packing SPA bundle for ${target} from ${ARG_DIR}"
        VERBATIM
    )

    if(WIN32)
        set(_rc "${CMAKE_CURRENT_BINARY_DIR}/${target}_lavista_bundle.rc")
        # RCDATA resource pointing at the packed blob. Forward slashes are safe in an
        # .rc string and avoid backslash-escape surprises. file(GENERATE) writes the
        # (stable) path once; OBJECT_DEPENDS makes the RC compile wait for the pack.
        file(GENERATE OUTPUT "${_rc}" CONTENT "LAVISTA_BUNDLE RCDATA \"${_pack}\"\n")
        set_source_files_properties("${_rc}" PROPERTIES OBJECT_DEPENDS "${_pack}")
        target_sources(${target} PRIVATE "${_rc}")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        lavista_embed_elf_blob(${target} FILE "${_pack}" SYMBOL lavista_embedded_bundle)
    else()
        message(FATAL_ERROR "lavista_embed_bundle(${target}): embedding is implemented only for Windows and Linux")
    endif()
endfunction()
