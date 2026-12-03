# Placing a clip's markers from a reference run (decision 0010, step 3; was crates/timer-align).
add_library(ghostrun_align STATIC align.cpp video.cpp)
target_include_directories(ghostrun_align PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_align PUBLIC ghostrun_base Qt6::Core PRIVATE ghostrun_render)
