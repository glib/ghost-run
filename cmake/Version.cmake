# GHOST_RUN_VERSION (docs/releasing.md): releases pass it in from CI. Other
# builds take `git describe` as it is; src/base/version.cpp turns it into a
# SemVer the same way crates/app/build.rs does. CMake reconfigures when HEAD
# moves or a tag is made.
if(DEFINED ENV{GHOST_RUN_VERSION} AND NOT "$ENV{GHOST_RUN_VERSION}" STREQUAL "")
  set(GHOST_RUN_RELEASE_VERSION "$ENV{GHOST_RUN_VERSION}")
  set(GHOST_RUN_DESCRIBE "")
else()
  set(GHOST_RUN_RELEASE_VERSION "")
  find_package(Git QUIET)
  set(GHOST_RUN_DESCRIBE "")
  if(GIT_FOUND)
    execute_process(
      COMMAND ${GIT_EXECUTABLE} describe --tags --match "v[0-9]*" --long --dirty
      WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
      OUTPUT_VARIABLE GHOST_RUN_DESCRIBE
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET)
    foreach(flag_files "--git-dir;HEAD;index" "--git-common-dir;refs/tags;packed-refs")
      list(POP_FRONT flag_files flag)
      execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --path-format=absolute ${flag}
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE dir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
      foreach(f IN LISTS flag_files)
        if(dir AND EXISTS "${dir}/${f}")
          set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/${f}")
        endif()
      endforeach()
    endforeach()
  endif()
endif()
