cmake_minimum_required(VERSION 3.20)

# gws_world: floating_origin.h (positions stay exact far out) and near_first.h (which models the
# card has). Headers only.
add_library(gws_world INTERFACE)
target_include_directories(gws_world INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(gws_world INTERFACE glm)
