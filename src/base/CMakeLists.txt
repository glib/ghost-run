# Shared bits with no UI: the version, and later whatever every part needs.
configure_file(build_info.h.in build_info.h @ONLY)
add_library(ghostrun_base STATIC version.cpp)
target_include_directories(ghostrun_base PUBLIC ${CMAKE_SOURCE_DIR}/src PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(ghostrun_base PUBLIC Qt6::Core)
