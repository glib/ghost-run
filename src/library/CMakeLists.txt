find_package(PostgreSQL REQUIRED)

# The footage library (decision 0010, step 6; was crates/library): the
# catalog and this machine's file, scanning and probing, the app's settings,
# footage roots, backup state and the daily catalog backup. Reads and writes
# the Rust app's library.sqlite3 and settings.toml.
add_library(ghostrun_library STATIC
  backup.cpp catalog_backup.cpp db.cpp footage.cpp machine.cpp overlays.cpp power.cpp preview.cpp probe.cpp
  proxy.cpp scan.cpp settings.cpp store.cpp ffmpeg.cpp frames.cpp hydrate.cpp thumbs.cpp
  auto.cpp features.cpp organise.cpp relink.cpp strava.cpp videos.cpp brand.cpp kinds.cpp pg.cpp shared.cpp resolve_db.cpp http.cpp strava_sync.cpp update.cpp)
target_include_directories(ghostrun_library PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_library PUBLIC ghostrun_ingest ghostrun_timer ghostrun_align ghostrun_base Qt6::Core Qt6::Network
                      PRIVATE $<IF:$<TARGET_EXISTS:SQLite3::SQLite3>,SQLite3::SQLite3,SQLite::SQLite3> PostgreSQL::PostgreSQL)

# The built-in video kinds (kinds/*.toml), compiled in as text.
set(ghostrun_kinds trail speed-progression ridelog gear-review story feature-progression)
set(ghostrun_kinds_text "")
foreach(kind IN LISTS ghostrun_kinds)
  file(READ ${CMAKE_SOURCE_DIR}/kinds/${kind}.toml text)
  string(APPEND ghostrun_kinds_text "    R\"KIND(${text})KIND\",\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/kinds/${kind}.toml)
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/kinds_builtin.h
     CONTENT "// Generated from kinds/*.toml by src/library/CMakeLists.txt.\n#pragma once\n\nnamespace ghostrun::library::kinds {\ninline constexpr const char *BuiltIn[] = {\n@ghostrun_kinds_text@};\n}\n"
     @ONLY)
target_include_directories(ghostrun_library PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
