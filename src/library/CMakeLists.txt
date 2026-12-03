# The footage library (decision 0010, step 6; was crates/library): the
# catalog and this machine's file, scanning and probing, the app's settings,
# footage roots, backup state and the daily catalog backup. Reads and writes
# the Rust app's library.sqlite3 and settings.toml.
add_library(ghostrun_library STATIC
  backup.cpp catalog_backup.cpp db.cpp footage.cpp machine.cpp overlays.cpp power.cpp preview.cpp probe.cpp
  proxy.cpp scan.cpp settings.cpp store.cpp)
target_include_directories(ghostrun_library PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_library PUBLIC ghostrun_ingest ghostrun_base Qt6::Core
                      PRIVATE $<IF:$<TARGET_EXISTS:SQLite3::SQLite3>,SQLite3::SQLite3,SQLite::SQLite3>)
