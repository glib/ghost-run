# Shared bits with no UI: the version, serde-compatible JSON, TOML as Rust's
# toml crate writes it, and SQLite.
configure_file(build_info.h.in build_info.h @ONLY)
add_library(ghostrun_base STATIC version.cpp json.cpp sqlite.cpp toml.cpp)
target_include_directories(ghostrun_base PUBLIC ${CMAKE_SOURCE_DIR}/src PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(ghostrun_base PUBLIC Qt6::Core PRIVATE tomlplusplus::tomlplusplus $<IF:$<TARGET_EXISTS:SQLite3::SQLite3>,SQLite3::SQLite3,SQLite::SQLite3>)
