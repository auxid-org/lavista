add_library(LaVista STATIC
    cpp/lavista.cpp
)

target_sources(LaVista
    PUBLIC FILE_SET project_modules TYPE CXX_MODULES
        BASE_DIRS "${CMAKE_CURRENT_LIST_DIR}/modules"
        FILES
            modules/lavista.cppm
)

target_link_libraries(LaVista PUBLIC libauxid)
set_target_properties(LaVista PROPERTIES CXX_SCAN_FOR_MODULES ON)
