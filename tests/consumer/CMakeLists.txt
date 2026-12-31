# A project of its own, which finds the installed C library like any other user would. It needs no Clang:
#
#   cmake --install <build directory> --component lavista --prefix <somewhere>
#   cmake -S tests/consumer -B <another directory> -DCMAKE_PREFIX_PATH=<somewhere>

cmake_minimum_required(VERSION 3.28)

project(lavista-consumer C CXX)
enable_testing()

find_package(lavista 0.1 REQUIRED)

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 17)

add_executable(ConsumerC ../c/c_api.c)
add_executable(ConsumerCpp ../c/wrapper.cpp)

foreach(program IN ITEMS ConsumerC ConsumerCpp)
    target_link_libraries(${program} PRIVATE lavista::lavista)
    if(MSVC)
        target_compile_options(${program} PRIVATE /W4 /WX)
    else()
        target_compile_options(${program} PRIVATE -Wall -Wextra -pedantic -Werror)
    endif()
    if(WIN32)
        add_custom_command(TARGET ${program} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory $<TARGET_FILE_DIR:lavista::lavista> $<TARGET_FILE_DIR:${program}>)
    endif()
    add_test(NAME ${program} COMMAND ${program})
endforeach()
