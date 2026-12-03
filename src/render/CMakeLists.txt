# Overlay frames and the ffmpeg encode (decision 0010, step 2; was crates/timer-render).
find_package(Freetype REQUIRED)

add_library(ghostrun_render STATIC encode.cpp frame.cpp job.cpp process.cpp)
target_include_directories(ghostrun_render PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_render PUBLIC ghostrun_timer PRIVATE Freetype::Freetype)
# JetBrains Mono, under the SIL Open Font License (fonts/OFL.txt).
qt_add_resources(ghostrun_render fonts
  PREFIX /ghostrun/render
  BASE fonts
  FILES fonts/JetBrainsMonoNL-Medium.ttf)
