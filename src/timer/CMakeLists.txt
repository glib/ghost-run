# The run database and timing (decision 0010, step 1; was crates/timer-core).
find_package(yaml-cpp REQUIRED)

add_library(ghostrun_timer STATIC
  board.cpp capturetime.cpp commit.cpp database.cpp edit.cpp file.cpp markers.cpp matching.cpp
  models.cpp overlay.cpp preview.cpp py.cpp stats.cpp timing.cpp tracks.cpp validation.cpp value.cpp)
target_include_directories(ghostrun_timer PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_timer PUBLIC ghostrun_base Qt6::Core PRIVATE yaml-cpp::yaml-cpp)
