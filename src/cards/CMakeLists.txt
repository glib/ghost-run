# A video's cards and captions, drawn with QPainter and made into ProRes clips
# (decision 0010, step 7; was crates/app/src/cards.rs).
add_library(ghostrun_cards STATIC cards.cpp)
target_include_directories(ghostrun_cards PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ghostrun_cards PUBLIC ghostrun_library Qt6::Gui PRIVATE ghostrun_render Qt6::Svg)
