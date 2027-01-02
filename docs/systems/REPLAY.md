# Recordings of Play

What is pressed between Play and Stop can be written down, and the same game happens again from
it: every enemy, every roll of the dice, every shot. It is no video. Somebody who finds a bug in
the twentieth minute has it again as often as they need it, with the Inspector and the profiler
open.

## In the editor

**View > Recordings of Play** (also in the command palette).

- **Record every Play** writes each Play to a file of its own. The newest 20 are kept, and no more
  than 1 GB of them.
- **Play back** plays one again. The mouse stays yours meanwhile; F5 stops it. At its end the
  window says whether it was the same game.
- **Delete** removes one.

The files (`.play`) lie in the player's folder for the project, `games/<project>/recordings`. A
minute takes about 100 KB, next to the scene, which is in each file as it stood.

From the command line:

```
editor --project p/project.schizo --scene scenes/a.scene --record run.play
editor --project p/project.schizo --scene scenes/a.scene --replay run.play
```

`--replay` ends by itself: 0 when it was the same game, 5 when it was another one, 6 when it
could not be played to its end. That makes an old recording a test for a new version.

## What is in a recording

- the scene and its gameplay as they stood, saved or not; the project's saved games; the player's
  keys and settings
- the number chance starts from
- for each frame: how long it was, what was pressed, where the mouse went, whether the game had
  the keyboard, the letters typed into a text field
- once a second a sum of the world: where each object stands, and what its gameplay components
  hold

A replay compares the sums as it goes. Where one differs, the window and the log name the second
and say whether places or gameplay differ.

A replay has folders of its own for what the game saves: it never writes over a saved game, and
changed settings are not kept. Stop brings back the scene that was open.

## What makes it another game

- a changed file below `assets/gameplay` or `assets/scripts`. It is still played, and the window
  names the files
- another version of the engine, for the same reason
- a script that reads the clock, a file or the network. `random` in Python, the random nodes of a
  logic graph and `rand()` in C++ start from the recording's number; C#'s `Random` does not,
  unless it is given a seed
- another graphics card, where something swims: the height of the waves comes from the card

Games with others over the network are not recorded: what they do is not on this computer. A
recording that is running ends when somebody joins.

While something is recorded or played back, the game waits for what is made beside the picture
(models, plants, paths round a new wall) and takes it in a fixed order. On a large map that
stutters more than usual. Every other Play is as before.

## For whoever extends the engine

- What the player does is asked for from `play_input()` ([play_input.h](../../editor/include/play_input.h)),
  never from GLFW or ImGui. Its `is()` takes what is so now and gives back what counts.
- Dice start from `chance_seed()`, or from `playtest::Chance` ([chance.h](../../engine/core/playtest/chance.h)).
- Time is the frame's `dt`. Nothing in the game may ask the clock.
- Work on other threads goes through a `TaskRunner`, whose `poll()` then waits and keeps the order.
- Lists the game goes through have an order of their own, not one of addresses or hashes.

`GWS_TEST_INPUT=W@20-200,Space@60-63,look:4:-1@30-90` presses keys in these frames of a Play, in
an automated run. [play_record.h](../../editor/include/play_record.h) begins and ends both,
[play_tape.h](../../engine/core/playtest/play_tape.h) is the file.
