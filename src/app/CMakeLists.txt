# The desktop app. Until the switch (decision 0010, step 16) it is
# ghost-run-next, installed beside the Rust ghost-run.
set(GHOST_RUN_APP_NAME ghost-run-next)
set(GHOST_RUN_DESKTOP_ID io.github.glib.GhostRun.Next)

add_library(ghostrun_app STATIC mainwindow.cpp shared.cpp appearance.cpp jobsdrawer.cpp settingsdialog.cpp librarystate.cpp libraryworker.cpp librarypage.cpp timestate.cpp timeworker.cpp timepage.cpp runner.cpp importstate.cpp importworker.cpp importpage.cpp renderqueue.cpp resolvebridge.cpp resolvesend.cpp tracksstate.cpp trackchart.cpp trackspage.cpp videosstate.cpp videospage.cpp updates.cpp integrationsettings.cpp flowlayout.cpp dialogs.cpp resolveprojects.cpp app.qrc)
target_include_directories(ghostrun_app PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_app PUBLIC ghostrun_base ghostrun_library ghostrun_render ghostrun_cards Qt6::Widgets KF6::CoreAddons KF6::XmlGui KF6::WidgetsAddons
                      PRIVATE KF6::ColorScheme)
target_compile_definitions(ghostrun_app PUBLIC GHOST_RUN_APP_NAME="${GHOST_RUN_APP_NAME}" GHOST_RUN_DESKTOP_ID="${GHOST_RUN_DESKTOP_ID}")
set_target_properties(ghostrun_app PROPERTIES AUTORCC ON)

add_executable(ghost-run-app main.cpp)
set_target_properties(ghost-run-app PROPERTIES OUTPUT_NAME ${GHOST_RUN_APP_NAME})
target_link_libraries(ghost-run-app PRIVATE ghostrun_app KF6::DBusAddons KF6::ConfigWidgets)
install(TARGETS ghost-run-app RUNTIME DESTINATION bin)
