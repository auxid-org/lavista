add_executable(HelloLaVista
  cpp/main.cpp
)

if(WIN32)
  set_property(TARGET HelloLaVista PROPERTY WIN32_EXECUTABLE TRUE)
endif()

target_link_libraries(HelloLaVista PRIVATE 
  LaVista
)

set_target_properties(HelloLaVista PROPERTIES CXX_SCAN_FOR_MODULES ON)

# The example's page: a plain static folder, no build step.
add_custom_command(TARGET HelloLaVista POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/spa" "$<TARGET_FILE_DIR:HelloLaVista>/hello-lavista-spa")
