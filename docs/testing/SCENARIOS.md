# Scenarios: views that must keep looking and running the same

`scenario_run` renders a project's scenarios with the editor and compares each
one to its baseline. A scenario is a view of a scene, such as the lake from the
south shore, the sea from below, or the first seconds of Play. The runner
compares three things against the baseline:

- **The picture.** It compares the viewport pixel by pixel, without the panels
  around it. A pixel counts as changed when a channel moves by more than
  `pixel_delta`. A shot fails when more than `max_changed` of the view changed.
  For each failing shot, the runner writes a diff picture with the changed
  pixels in red.
- **The timings.** It compares the frame median and every zone's cost per
  frame, CPU and GPU, from the tracking tool's trace. Loading frames are not
  judged (see `warmup`).
- **The log.** An error that wasn't in the baseline fails the scenario. Errors
  the baseline already had (for example a missing mesh file) don't.

Optionally, a second run uses the Vulkan validation layers, so any validation
message fails the scenario.

A scenario can also play the game and say what must come of it: see
[Tests that play](#tests-that-play).

## Writing one

Put a `.scenario` file in `<project>/scenarios/`:

```
# Where the river runs into the lake.
scene  = scenes/main.scene
frames = 200                      # render this many, then exit
camera = 38,15.5,66, 47,12,79     # eye x,y,z, then what it looks at
shots  = 120, 200                 # frames to keep (default: the last)
```

To get a view, use **View > Copy camera for a scenario** in the editor. It puts
the `camera = ...` line for where the editor camera is now on the clipboard.

| key | meaning | default |
|---|---|---|
| `scene` | the scene, relative to the project | required |
| `frames` | frames to render | 300; with `press` or `expect`: as many as they need |
| `camera` | eye x,y,z, then target x,y,z | the scene's own view |
| `shots` | frames to keep and compare | the last frame |
| `play` | enter Play at this frame | 0 (no Play); with `press` or `expect`: 10 |
| `press`, `expect`, `never` | play the game and judge it, see [Tests that play](#tests-that-play) | none |
| `settings` | render settings for this run (`FROXEL=1;DDGI=0`) | none |
| `env` | any switch, `NAME=value`; one per line, as many as needed | none |
| `vsync` | on: frames wait for the display | off |
| `warmup` | timings are judged from this frame on | half of `frames` |
| `fixed_dt` | seconds a frame; 0 means real time | 1/60 |
| `timeout` | seconds before the run is stopped and fails | 300 |
| `validation` | also run with the validation layers | off |
| `pixel_delta` | per-channel change that counts a pixel as changed (0..255) | 16 |
| `max_changed` | share of the view allowed to change | 0.5% |
| `perf` | `warn` reports slower zones, `fail` fails on them, `off` skips timings | warn |
| `budget` | what it may use: a counter of the trace, how much, and from how many times that on it fails: `cmd.draws 200 2x`. One per line | none; 4x |
| `perf_change`, `perf_floor` | a zone is slower when it costs this much more *and* this many ms more | 15%, 0.2 |

A typo in a key is an error rather than being ignored, so a scenario never
tests less than it says.

## Running

```
scenario_run <project folder | file.scenario>... [--only name] [--accept] [--accept-last] [--validation] [--strict] [--editor exe]
```

- With no baseline yet, a scenario reports **NEW**. Look at
  `scenarios/results/<name>/` (or `results/report.html`), then keep the result
  with `--accept-last`. `--accept` runs the scenarios and keeps what comes out
  as the baseline.
- `--editor` runs a different build, such as an installed release
  (`%LOCALAPPDATA%/GameWorldshaper/Engines/0.9.xx/editor.exe`), against the
  same baselines. This shows what changed between two versions. It works with
  editors from v0.9.33 on. Older ones write no `<shot>.rect` and don't read
  `GWS_RENDER_SETTINGS_FILE`.
- Exit code: 0 when everything passed or is new, 1 when something failed, 2 for
  bad input.

### Two versions beside each other

```
scenario_run <project folder> --against <older editor.exe> [--rounds 3] [--only name]
```

runs the older editor and ours by turns and says which zones became slower or faster. There are
no pictures and no baseline in this. Timings from two days or two machines say little about each
other, because everything else on the machine moves them too; run by turns, both versions meet the
same machine. The middle value of the rounds counts, so one round beside a busy program does no
harm. The result is in `scenarios/results/against.txt`, every zone in
`results/<name>/against/compare.txt`. A slower zone is reported and does not fail.

### Budgets

A `budget` line names a counter of the trace (`cmd.draws`, `gpu.mem_live_MB`,
`gpu.kind.textures_MB`, `mem.heap_live_MB`, `frame_ms`; the Tracking window lists them all). Its
mean from `warmup` on is shown with every run, and the scenario fails when it is more than so many
times the budget. The distance is wide on purpose: the limit catches a jump, and the numbers in
every run show slow growth. A counter that no longer exists fails too.

The runner writes these outputs:

- `scenarios/results/<name>/`, with the following files:
  - `shot_<frame>.tga`: the viewport;
  - `diff_<frame>.tga`;
  - `raw/`: the whole window;
  - `trace.json`;
  - `editor.log`;
  - `problems.txt`;
  - `compare.txt`: zone by zone against the baseline;
  - `render_settings.txt` and `editor.ini`.
  - `play_result.txt`: for a test that plays, what came of each line. `play_test.txt`, `save/` and
    `settings/` are what the editor was given for it.
- `scenarios/results/report.txt` and `report.html`, which shows baseline, now
  and diff side by side.
- `scenarios/baselines/<name>/`: the kept shots, trace, error list, render
  settings and layout.

Baselines belong to one machine. A different GPU or driver draws slightly
differently and has different timings. The runner writes
`scenarios/.gitignore` to keep `results/` out of git. Whether to commit the
baselines is up to you.

## Tests that play

A scenario can press keys and say what must happen. This one is in `tests/play`:

```
# The player takes the key and walks onto the doorstep: the door goes up.
scene  = scenes/door.scene
press  = interact @ 5
press  = move_forward @ 20 for 90

expect = item Player.door_key >= 1 by 10
expect = position Door.y < 2 at 15            # still shut
expect = flag door_open by 120
expect = position Door.y > 4 by 120
never  = event died
```

Each line stands for itself, and there can be as many as needed.

| line | meaning |
|---|---|
| `press = E @ 60` | hold a key for one frame of Play, here the 60th |
| `press = move_forward+sprint @ 1 for 120` | hold keys or actions together, for that many frames |
| `expect = ... by 200` | it must be true in some frame up to that one; what it is later does not matter |
| `expect = ... at 200` | it must be true in exactly that frame |
| `never = ...` | it must not be true in any frame of the run |

A press names an action of the project (`interact`, `jump`; Project Settings > Controls) or a key
(`E`, `Space`, `Mouse Left`). What can be asked about:

| condition | value |
|---|---|
| `flag door_open` | a flag of the world; without a comparison: it is not 0 |
| `event door.opened` | how often this gameplay event has come so far; without a comparison: it came |
| `attribute Player.Health > 50` | an attribute's current value |
| `item Player.door_key >= 1` | how many of an item somebody carries |
| `position Door.y > 2.5` | where an object is in the world, in metres: `.x`, `.y` or `.z` |
| `active Lamp == 0` | whether an object is switched on (1) or off (0) |

The comparisons are `==`, `!=`, `<`, `<=`, `>` and `>=`. An object goes by its name in the hierarchy. The
event of a death is `died`, with `respawned` after it.

- **Frames are those of Play.** The first one is 1, and each takes `fixed_dt` seconds (1/60 when nothing
  is said). `shots` still count the editor's frames from its start.
- **What is not there is not 0.** `attribute Goblin.Health < 1` fails when there is no Goblin, and says so.
  So does a `never` about something that was never there.
- **A run that ends early fails**, also for its `never` lines.
- **A script that does not run fails the test**, whatever else came true.
- **Chance is the same every time**, and saved games and the player's own settings are left out: the run
  has empty folders of its own for both.

A scenario with only such lines compares no pictures and needs no baseline. With `shots` or `camera` it is
compared as well. A failure says what was asked for and what was there instead:

```
FAIL  nobody_walks: 60 frames of Play in 0.0 s
      x FAILED  flag door_open by 60: at frame 60 it was 0
      x FAILED  position Door.y > 4 by 60: at frame 60 it was 1.5
```

### Without a window

```
gws run --headless <project> --scenarios            # every scenario that expects something
gws run --headless <project> --scenario <file>      # this one
```

`--log` shows what the engine and the scripts say. The exit code is 0 when everything passed.

The same scenario files are played with the same code as in the editor, as fast as the computer can: the
scene and its gameplay components, physics, the player, NPC agents and their abilities, triggers,
attributes, death and loot, and scripts of every kind. The same function reads the values and the same judge decides.

These parts belong to the editor's main loop or to the picture and are **not simulated**:

- the player's weapon, abilities, blades and parries, and quick save;
- what a blast throws about and knocks down (its damage counts);
- animations of characters, with the events of their clips and the bones that scripts ask for;
- clicks on UI documents;
- online play, a streamed world, walking into another biome, effects and sound.

A scenario that presses an action of such a part (`fire`, `ability_1`, `quick_save`), or asks about an event
that only such a part sends (`melee.hit`, `ui.click`, `biome.enter`), **fails and says which**. So does one
with a `GWS_TEST_` switch in `env`, and a `never = event weapon.fire` when the player has a weapon. When the scene has such a part and the scenario does not name it, the result has
a line `not simulated here: ...`. Play those with `scenario_run`, which has everything.

### In the editor

`scenario_run` plays the same files in the editor. It hands the lines over in a file (`GWS_PLAY_TEST`), the
editor writes the result into another (`GWS_PLAY_TEST_RESULT`), and an editor that ends without one has
failed the test.

## What makes a run repeatable

These were measured on MyGame: across two runs, every shot was identical to
within 1/255, and timings moved by under 8%.

- **Time is fixed per frame** (`GWS_FIXED_DT`), so the waves, clouds and
  anything else animated are at the same point in frame N on every run.
- **The render settings are the baseline's.** `GWS_RENDER_SETTINGS_FILE` points
  the editor at the copy kept with the baseline. The first run writes this
  machine's settings into that copy. The run never saves into the machine's own
  file.
- **The panel layout is the baseline's.** `GWS_EDITOR_INI` points the editor at
  a copy of the project's `editor.ini` kept with the baseline, so moving a
  splitter later doesn't change the viewport's size. A `--frames` run never
  writes the project's own `editor.ini`.
- **The camera is placed exactly** (`GWS_TEST_CAMERA`), and only the viewport is
  compared. The editor writes `<shot>.rect` beside each screenshot with where
  the viewport sits in the window.
- **Vsync is off** (`GWS_VSYNC=0`). With vsync on, the frame time is the wait
  for the display: 7 ms or 13 ms, depending on where the refresh landed.
- **Loading is not judged.** The trace is cut to the frames after `warmup`
  before it's compared.
- **The shell's switches are cleared.** Any `GWS_` variable inherited from the
  shell is removed, so a scenario renders with exactly what its file says.
- **Machine slowdowns are called out.** When every zone got slower by the same
  factor (power saving, another program, the display asleep), the report says
  the machine was slower instead of listing every zone as a regression.

## In CI

The Linux job of CI has no graphics card, so it draws with Mesa's software driver
(lavapipe), which is Vulkan on the CPU, ray queries included. It runs the checks that need a
card (`gws test --gpu`) and then three small scenes in `tests/pictures`:

| scene | what it covers |
|---|---|
| `shapes` | every built-in shape, metals from smooth to rough, glass, bounced light, rays |
| `night` | lamps and a spot light with shadows, glowing bulbs, reflections, rays |
| `ground` | a painted terrain, a lake and shadow maps, without rays |

Each is compared with the picture kept in `tests/pictures/scenarios/baselines`, and drawn once
more with the validation layers, which must have nothing to say. CI turns red when a scene looks
different. The run's artifact **pictures** has the report with before, now and the difference.

**When a change is meant to look different:** download the artifact, look at the pictures, copy
`shot_60.tga` of each changed scene over the one in `baselines/<scene>/`, and commit it with the
change. Do not make these baselines on a card of your own: it draws slightly differently.

`--strict` makes a scenario without a baseline fail, so a new scene cannot be forgotten.

Each scene also has budgets for draws, memory, textures and the frame's time. The run summary
shows what was used. The time of a clean build and the size of the package have budgets of their
own, in `ci.yml` (`innerloop_check --given`) and `package-linux.yml`.

**Every release is measured against the last one.** The Linux package job downloads the last
release and runs it and the new one by turns (`--against`). The result is in the run summary, and
`engine-<version>-speed.txt` lies beside the release's downloads. It is drawn on the processor, so
it shows how the engine's own work changed, and not how fast a graphics card would be.

It also plays `tests/play` without a window, and then `tests/play/shut/nobody_walks.scenario`, in which the
door stays shut: that one has to fail.

`scenario_check` tests the comparing itself on made-up inputs with known answers: reading
scenario files, TGA and BMP files, picture diffs (noise under the tolerance, a moved block found
and boxed, a size change), log problems grouped by shape, and timings (one slow zone, a tiny zone
that doesn't count, the whole machine slower, a slower frame, the warm-up cut), the middle of several
rounds, and each kind of budget going over its limit. It also plays a game whose every frame is known and asks
the judge of `expect` and `never` about it.
