set(SRC_FILES
    "cpp/main.cpp"
    "cpp/navigation_policy.cpp"
    "cpp/file_dialog_filters.cpp"
    "cpp/json_helpers.cpp"
    "cpp/bundle_pack.cpp"
    "cpp/page_html.cpp"
    "cpp/page_scripts.cpp"
    "cpp/page_server.cpp"
)

add_executable(TestSuite ${SRC_FILES})
target_include_directories(TestSuite PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/../src/hpp
    ${CMAKE_CURRENT_LIST_DIR}/../src/cpp
)
target_link_libraries(TestSuite PRIVATE LaVista libauxid-test)
set_target_properties(TestSuite PROPERTIES CXX_SCAN_FOR_MODULES ON)
add_test(NAME TestSuite COMMAND TestSuite)

# WindowTests opens a real window on the system webview (see cpp/window/main.cpp). It always builds;
# LAVISTA_WINDOW_TESTS=ON adds it to ctest, for machines with a desktop session.
add_executable(WindowTests "cpp/window/main.cpp")
target_link_libraries(WindowTests PRIVATE LaVista)
set_target_properties(WindowTests PROPERTIES CXX_SCAN_FOR_MODULES ON)
add_custom_command(TARGET WindowTests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_LIST_DIR}/window-spa"
        "$<TARGET_FILE_DIR:WindowTests>/window-test-spa"
)
if(LAVISTA_WINDOW_TESTS)
    add_test(NAME WindowTests COMMAND WindowTests)
    set_tests_properties(WindowTests PROPERTIES TIMEOUT 120)
endif()

# The C API and its wrapper against the shared library. tests/consumer does it with other compilers.
if(TARGET lavista_shared)
    add_executable(CApi "c/c_api.c")
    set_target_properties(CApi PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_executable(CppWrapper "c/wrapper.cpp")
    foreach(program IN ITEMS CApi CppWrapper)
        target_link_libraries(${program} PRIVATE lavista_shared)
        target_compile_options(${program} PRIVATE -Wall -Wextra -pedantic -Werror)
        if(WIN32)
            add_custom_command(TARGET ${program} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:${program}> $<TARGET_FILE_DIR:${program}>
                COMMAND_EXPAND_LISTS)
        endif()
        add_test(NAME ${program} COMMAND ${program})
        if(LAVISTA_WINDOW_TESTS)
            set_tests_properties(${program} PROPERTIES TIMEOUT 120
                ENVIRONMENT "LAVISTA_WINDOW_TEST_PAGE=${CMAKE_CURRENT_LIST_DIR}/window-spa")
        endif()
    endforeach()
    if(CMAKE_NM AND NOT WIN32)
        add_test(NAME CApiExports COMMAND ${CMAKE_COMMAND}
            "-DNM=${CMAKE_NM}" "-DLIBRARY=$<TARGET_FILE:lavista_shared>" "-DDYNAMIC=$<$<PLATFORM_ID:Linux>:-D>"
            "-DHEADER=${CMAKE_CURRENT_LIST_DIR}/../include/lavista/lavista.h" -P "${CMAKE_CURRENT_LIST_DIR}/c/exports.cmake")
    endif()
endif()
