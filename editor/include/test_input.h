#pragma once

// ============================================================================
// Input for a test run: what GWS_TEST_KEYS says is pressed, typed and dragged as if a
// person did it. With GWS_TEST_ASSUME_FOCUS=1. Its entries are separated by commas, and
// each one says the frame it comes in:
//
//     Ctrl+S@60                    keys, for one frame
//     Click:<x>:<y>@60             the left mouse button there; RClick is the right one
//     Alt+Click:<x>:<y>@60         both
//     Drag:<x>:<y>:<x2>:<y2>@60    held from there to there, which takes 20 frames
//     Type:<text>@60               into the field that has the keyboard
//     Run:<name>@60                a command of the palette (Ctrl+P)
//     Open:<scene>@60              another scene, as File > Open does
//     Change@60                    an edit that nobody has saved
//     Streaming@60                 World Streaming on or off
//     Close@60                     the X of the window
// ============================================================================

struct EditorState;
struct GLFWwindow;

/// Once a frame, before ImGui begins it.
void PressTestKeys(EditorState& st, GLFWwindow* window, int frame);
