# Ghost Run in C++ (decision 0010). Until the switch (step 16) the app builds
# as ghost-run-next beside the Rust app, which is still what releases ship.
cmake_minimum_required(VERSION 3.25)
project(ghost-run LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_AUTOMOC ON)

option(GHOST_RUN_WERROR "Treat compiler warnings as errors" OFF)
option(GHOST_RUN_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
if(GHOST_RUN_WERROR)
  add_compile_options(-Werror)
endif()
if(GHOST_RUN_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

# Qt 6.8: the oldest of Debian 13 and Fedora 44.
find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Network Svg Widgets Test)
set(CMAKE_AUTOMOC ON)
find_package(ECM 6 REQUIRED NO_MODULE)
list(APPEND CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
find_package(KF6 6 REQUIRED COMPONENTS ColorScheme ConfigWidgets CoreAddons DBusAddons WidgetsAddons XmlGui)
find_package(SQLite3 REQUIRED)
find_package(tomlplusplus 3 REQUIRED CONFIG)

include(cmake/Version.cmake)

add_subdirectory(src/base)
add_subdirectory(src/timer)
add_subdirectory(src/render)
add_subdirectory(src/align)
add_subdirectory(src/ingest)
add_subdirectory(src/library)
add_subdirectory(src/cards)
add_subdirectory(src/cli)
add_subdirectory(src/app)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests/cpp)
endif()
