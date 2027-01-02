cmake_minimum_required(VERSION 3.20)

# gws_playtest -- what a scenario presses and what it expects of the game: reading
# the lines, and judging them frame by frame. No scene, no renderer, no ImGui: the
# editor, `gws run --headless`, scenario_run and scenario_check all link this one.
add_library(gws_playtest STATIC play_test.cpp play_tape.cpp)

target_include_directories(gws_playtest PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(gws_playtest PUBLIC glm)   # (the sticks of a gamepad, input/gamepad.h)
target_compile_features(gws_playtest PUBLIC cxx_std_20)
