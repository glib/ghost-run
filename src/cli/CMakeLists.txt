# rtimer: the run-database and overlay commands (was crates/timer-cli).
# Built as rtimer-next until the switch (decision 0010, step 16).
add_library(ghostrun_cli STATIC args.cpp help.cpp markercsv.cpp pyjson.cpp)
target_include_directories(ghostrun_cli PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_cli PUBLIC ghostrun_timer ghostrun_render ghostrun_align)

add_executable(rtimer main.cpp)
set_target_properties(rtimer PROPERTIES OUTPUT_NAME rtimer-next)
target_link_libraries(rtimer PRIVATE ghostrun_cli)
install(TARGETS rtimer RUNTIME DESTINATION bin)
