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
| `frames` | frames to render | 300 |
| `camera` | eye x,y,z, then target x,y,z | the scene's own view |
| `shots` | frames to keep and compare | the last frame |
| `play` | enter Play at this frame | 0 (no Play) |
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
- `scenarios/results/report.txt` and `report.html`, which shows baseline, now
  and diff side by side.
- `scenarios/baselines/<name>/`: the kept shots, trace, error list, render
  settings and layout.

Baselines belong to one machine. A different GPU or driver draws slightly
differently and has different timings. The runner writes
`scenarios/.gitignore` to keep `results/` out of git. Whether to commit the
baselines is up to you.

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

`scenario_check` tests the comparing itself on made-up inputs with known answers: reading
scenario files, TGA and BMP files, picture diffs (noise under the tolerance, a moved block found
and boxed, a size change), log problems grouped by shape, and timings (one slow zone, a tiny zone
that doesn't count, the whole machine slower, a slower frame, the warm-up cut).
