# Import: cards, verified archive copies and PCM editing copies (decision 0010,
# step 5; was crates/ingest). Reads and writes the Rust app's journal and settings.
find_package(tomlplusplus 3 REQUIRED CONFIG)

add_library(ghostrun_ingest STATIC
  cards.cpp catalog.cpp diagnostics.cpp discovery.cpp errors.cpp fd.cpp jobs.cpp layout.cpp media.cpp model.cpp
  paths.cpp pipeline.cpp probe.cpp settings.cpp storage.cpp verification.cpp)
target_include_directories(ghostrun_ingest PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_ingest PUBLIC ghostrun_base Qt6::Core PRIVATE tomlplusplus::tomlplusplus)
