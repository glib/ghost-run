# QtTest cases, one executable each, run by CTest. Widget tests use Qt's
# offscreen platform, so they need no display, and a UTF-8 locale, so Qt
# doesn't warn about the C locale (the devbox's default).
function(ghostrun_test name)
  cmake_parse_arguments(T "" "" "LIBS" ${ARGN})
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE Qt6::Test ${T_LIBS})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;TZ=America/Vancouver;LC_ALL=C.UTF-8")
endfunction()

ghostrun_test(test_version LIBS ghostrun_base)
ghostrun_test(test_mainwindow LIBS ghostrun_app)

# The app itself starts and says its version.
add_test(NAME app_version COMMAND ghost-run-app --version)
set_tests_properties(app_version PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen;LC_ALL=C.UTF-8"
  PASS_REGULAR_EXPRESSION "(^|\n)ghost-run-next [0-9]+\\.[0-9]+\\.[0-9]+")
