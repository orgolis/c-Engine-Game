# Occlusion culling

What stands behind something else is not drawn. In a city that is most of it: from the
street a few houses hide the rest of the town.

It works by itself, for every solid object and for every plant. There is nothing to set up,
and it stays on while the camera turns, runs and flies.

## How it works

1. When a frame's solid things are drawn, the card makes a small picture of how far away
   everything is: 60 x 33 points for a window of 1920 x 1080, each holding the **furthest**
   distance in its part of the screen. (It is one level of a pyramid of such pictures, the
   "hierarchical Z-buffer", HZB. The camera's depth is 1 near and 0 far, so the furthest is
   the smallest.)
2. The processor gets that picture a frame or two later. Every object is a box to it. It asks
   where the box was in that frame's picture, seen by **that frame's** camera, and whether
   all of the box lies behind what was seen there.
3. An object that was hidden in two frames in a row is left out of the next.

Plants do the same on the card itself, with the same picture, one by one.

Shadows, glass and water have lists of their own: a house behind you still throws its shadow
into the street.

## When the camera moves

The picture is a frame or two old, so the camera has gone on since. Two cases:

- **It turned.** That uncovers nothing: what was behind a wall still is. What was outside
  that picture is another matter; nothing is known about it, so it is drawn.
- **It moved.** A line from the new place to a box passes the wall that hid it a little
  further over, the more the nearer the wall is. So the test asks a second time, for the part
  of the picture that these lines pass: is everything there in front of the box too? If the
  wall ends before that, the box is drawn.

After a jump of more than 50 metres, on a new window size and when the world's origin moves,
the old picture is not used at all.

Until v0.9.52 the picture was put aside as soon as the camera had turned by 5 degrees or
moved by a metre. Flying over a map or looking round quickly drew everything.

## What can go wrong

Something hidden may show a frame or two late: behind a door that opens, or in the gap beside
something near that you run past. In 150 made-up streets with a camera that moves half a
metre a frame, 7 of 8,070 boxes left out should have been there, each for a frame.

What is never left out: a box that reaches beyond the edge of the old picture, that surrounds
the camera, or that is in front of anything in its part of the picture.

## Looking at it

| | |
|---|---|
| `GWS_NO_HZB=1` | off, to compare (read when the editor starts) |
| `GWS_CULL_LOG=1` | a line for each frame: how many things there were, how many were drawn, how far the camera had moved since the picture, why the others were left out, and how many of an earlier frame's were not hidden in their own frame after all |
| `GWS_TEST_SHOTS_ASYNC=1` | test pictures without waiting for the card (waiting hides whatever depends on the timing) |

The log can also be switched on while the editor runs, under View > Debug switches. See
[Flicker hunting](../testing/FLICKER_HUNTING.md) for something that shows for a frame.

## In the code

| | |
|---|---|
| `engine/renderer/gpu/vulkan/hzb_test.h` | the question for one box: `hzb_test_box`, `HzbMoved`. No Vulkan in it |
| `vulkan_hzb_culler.h/.cpp` | makes the pyramid (`tools/hzb_downsample.comp`), reads one level back, asks for all boxes on several threads |
| `hzb_streak.h` | which object was hidden for how many frames |
| `tools/gpu_instances_cull.comp` | the same question for plants, on the card |
| `editor/src/main.cpp`, zone `hzb_cull` | picks the newest picture the card has finished, together with its camera |

`cameradepth_check` asks for made-up scenes and compares with what a ray finds: standing,
turning, walking and flying. `hzbstreak_check` holds the table of the streaks.
