add_executable(IAVisCube
  cpp/main.cpp
)

if(WIN32)
  set_property(TARGET IAVisCube PROPERTY WIN32_EXECUTABLE TRUE)
endif()

target_link_libraries(IAVisCube PRIVATE
  LaVista
)

set_target_properties(IAVisCube PROPERTIES CXX_SCAN_FOR_MODULES ON)

# The page, plus spa/iavis/ if build-iavis-web.sh has filled it.
add_custom_command(TARGET IAVisCube POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/spa" "$<TARGET_FILE_DIR:IAVisCube>/iavis-cube-spa")
