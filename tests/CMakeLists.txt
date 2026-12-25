set(SRC_FILES
    "cpp/main.cpp"
    "cpp/navigation_policy.cpp"
    "cpp/file_dialog_filters.cpp"
    "cpp/json_helpers.cpp"
    "cpp/bundle_pack.cpp"
)

add_executable(TestSuite ${SRC_FILES})
target_include_directories(TestSuite PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/../src/hpp
    ${CMAKE_CURRENT_LIST_DIR}/../src/cpp
)
target_link_libraries(TestSuite PRIVATE LaVista libauxid-test)
set_target_properties(TestSuite PROPERTIES CXX_SCAN_FOR_MODULES ON)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND WIN32)
    target_link_libraries(TestSuite PRIVATE stdc++exp)
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(TestSuite PRIVATE "LINKER:--allow-multiple-definition")
endif()
add_test(NAME TestSuite COMMAND TestSuite)

# WindowTests opens a real window on the system webview (see cpp/window/main.cpp). It always builds;
# LAVISTA_WINDOW_TESTS=ON adds it to ctest, for machines with a desktop session.
add_executable(WindowTests "cpp/window/main.cpp")
target_link_libraries(WindowTests PRIVATE LaVista)
set_target_properties(WindowTests PROPERTIES CXX_SCAN_FOR_MODULES ON)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND WIN32)
    target_link_libraries(WindowTests PRIVATE stdc++exp)
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(WindowTests PRIVATE "LINKER:--allow-multiple-definition")
endif()
add_custom_command(TARGET WindowTests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_LIST_DIR}/window-spa"
        "$<TARGET_FILE_DIR:WindowTests>/window-test-spa"
)
if(LAVISTA_WINDOW_TESTS)
    add_test(NAME WindowTests COMMAND WindowTests)
    set_tests_properties(WindowTests PROPERTIES TIMEOUT 120)
endif()
