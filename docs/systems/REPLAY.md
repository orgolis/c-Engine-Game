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
- While one plays, the line shows where it is. **Click the line** to go to another place;
  **The last 20 s** is where a bug usually is. On the way nothing is drawn and nothing is heard.
- **Play on from here** ends the recording there and gives you the game, as it stands.
- **Delete** removes one.

Going back starts the recording once more and hurries to the place. So it takes longer the later
the place is, and it is the very same game there, scripts and all.

The files (`.play`) lie in the player's folder for the project, `games/<project>/recordings`. A
minute takes about 100 KB, next to the scene, which is in each file as it stood.

From the command line:

```
editor --project p/project.schizo --scene scenes/a.scene --record run.play
editor --project p/project.schizo --scene scenes/a.scene --replay run.play
```

`--replay` ends by itself: 0 when it was the same game, 5 when it was another one, 6 when it
could not be played to its end. That makes an old recording a test for a new version.

## After a crash

If a Play was being recorded, a copy of the recording lies beside the crash report, under the
same name: `crash_report_….txt` and `crash_report_….play`, in
`%LOCALAPPDATA%\GameWorldshaper\diagnostics\`. It goes up to the frame the game crashed in. Put
it into the project's `recordings` folder, play it back, and the crash comes again.

An exported game records nothing until its player wants it: in the pause menu of the engine
(**Record the next games for error reports**), or in a menu of your own with the setting
`record_play` ([GAME_UI.md](GAME_UI.md)). Nothing is sent by itself. The player sends both
files, and you need the project as it was in that version.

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
- Nothing may be left from the Play before. Whatever lasts longer than one is emptied in
  `BeginPlayMode` ([play_mode.cpp](../../editor/src/play_mode.cpp)). A recording begins with a fresh gameplay world
  (`number_anew`), and its objects have the numbers they had: enemies choose their ways by them.

When a replay is another game and should not be, `GWS_TEST_SUM_PARTS=<file>` writes down what was compared each
second, object by object and component by component. Do that in two runs and compare the files.

Why no saved states to jump to: a saved game leaves out bodies in motion, what a script holds in
its variables, sounds, timers of the engine. A state with one of these missing goes on as another
game. Going there by playing cannot miss anything. Only the card's waves have to be worked out on
the way, because what swims goes by them (`on_the_way()` in `main.cpp`). `GWS_TEST_GO_TO=590@60`
goes to a second in a given frame of a `--replay`.

`GWS_TEST_INPUT=W@20-200,Space@60-63,look:4:-1@30-90` presses keys in these frames of a Play, in
an automated run. [play_record.h](../../editor/include/play_record.h) begins and ends both,
[play_tape.h](../../engine/core/playtest/play_tape.h) is the file.
