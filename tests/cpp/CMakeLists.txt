# QtTest cases, one executable each, run by CTest. Widget tests use Qt's
# offscreen platform, so they need no display, and a UTF-8 locale, so Qt
# doesn't warn about the C locale (the devbox's default).
function(ghostrun_test name)
  cmake_parse_arguments(T "" "" "LIBS" ${ARGN})
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE Qt6::Test ${T_LIBS})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;TZ=America/Vancouver;LC_ALL=C.UTF-8;LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp")
endfunction()

ghostrun_test(test_version LIBS ghostrun_base)
ghostrun_test(test_mainwindow LIBS ghostrun_app)
ghostrun_test(test_library_page LIBS ghostrun_app)
ghostrun_test(test_time_page LIBS ghostrun_app)
ghostrun_test(test_import_page LIBS ghostrun_app)
ghostrun_test(test_tracks_page LIBS ghostrun_app)
ghostrun_test(test_videos_page LIBS ghostrun_app)
ghostrun_test(test_settings_pages LIBS ghostrun_app)
ghostrun_test(test_render_queue LIBS ghostrun_app)
ghostrun_test(test_resolve LIBS ghostrun_app)
ghostrun_test(test_timer LIBS ghostrun_timer)
ghostrun_test(test_rtimer LIBS ghostrun_cli)
ghostrun_test(test_render LIBS ghostrun_render Qt6::Gui)
ghostrun_test(test_align LIBS ghostrun_align)
target_compile_definitions(test_align PRIVATE GHOSTRUN_FIXTURES="${CMAKE_SOURCE_DIR}/tests/fixtures"
                                              RTIMER="$<TARGET_FILE:rtimer>")
target_compile_definitions(test_render PRIVATE GHOSTRUN_FIXTURES="${CMAKE_SOURCE_DIR}/tests/fixtures")
ghostrun_test(test_ingest LIBS ghostrun_ingest)
target_compile_definitions(test_ingest PRIVATE GHOSTRUN_FIXTURES="${CMAKE_SOURCE_DIR}/tests/fixtures")
ghostrun_test(test_ingest_media LIBS ghostrun_ingest)
ghostrun_test(test_library LIBS ghostrun_library)
target_compile_definitions(test_library PRIVATE GHOSTRUN_FIXTURES="${CMAKE_SOURCE_DIR}/tests/fixtures")
set_tests_properties(test_ingest_media PROPERTIES TIMEOUT 600)
ghostrun_test(test_rtimer_render)
target_compile_definitions(test_rtimer_render PRIVATE GHOSTRUN_ROOT="${CMAKE_SOURCE_DIR}"
                                                      RTIMER="$<TARGET_FILE:rtimer>")

# rtimer-next against the transcript the Rust and Python tools produced
# (decision 0010: the Rust code is the reference until the switch).
add_test(NAME rtimer_golden COMMAND ${CMAKE_SOURCE_DIR}/scripts/golden.sh --check)
set_tests_properties(rtimer_golden PROPERTIES ENVIRONMENT "RTIMER=$<TARGET_FILE:rtimer>;LC_ALL=C.UTF-8")
# Its help, usage errors and exit codes against the Rust tool's (clap's).
add_test(NAME rtimer_cli COMMAND ${CMAKE_SOURCE_DIR}/scripts/cli.sh --check)
set_tests_properties(rtimer_cli PROPERTIES ENVIRONMENT "RTIMER=$<TARGET_FILE:rtimer>;LC_ALL=C.UTF-8")

# The app itself starts and says its version.
add_test(NAME app_version COMMAND ghost-run-app --version)
set_tests_properties(app_version PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LC_ALL=C.UTF-8"
  PASS_REGULAR_EXPRESSION "(^|\n)ghost-run-next [0-9]+\\.[0-9]+\\.[0-9]+")
ghostrun_test(test_library_media LIBS ghostrun_cards)
target_compile_definitions(test_library_media PRIVATE GHOSTRUN_ROOT="${CMAKE_SOURCE_DIR}")
set_tests_properties(test_library_media PROPERTIES TIMEOUT 600)
ghostrun_test(test_library_shared LIBS ghostrun_library)
ghostrun_test(test_library_net LIBS ghostrun_library)
