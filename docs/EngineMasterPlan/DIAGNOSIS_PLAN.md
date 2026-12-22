# Finding the cause -- plan

The tracking tool (TRACKING_PLAN.md) already records everything: every zone on
every thread, the GPU passes, CPU memory per zone, GPU memory per site, a ring
of the last 300 frames, issues, and comparing two captures. What it does not do
yet is **say why** a frame was slow or memory grew. Each investigation so far
was done by hand with throwaway scripts over a trace. The frame-pacing judder
of 0.9.41 is the example: the tool showed `wait_prev_frame_fence` growing from
5 to 25 ms, which blames the fence; the real cause (the GPU sat idle 25 ms
waiting for the display, our work took 3 ms) took four ad-hoc scripts to find.

Goal: for any slow frame, stall or leak, the tool names the cause class and the
place, and leads to the line of code, without stopping the program. Stepping
line by line in a debugger stays the last step, for the one spot it has found:
stopping the program changes the timing, so it cannot find a spike, and a leak
builds up over thousands of frames.

## What a cause looks like

| Class | Evidence (all of it already recorded or cheap to add) | Next step |
|---|---|---|
| CPU work | main thread busy; one zone grew against the median frame | D4: sample inside the zone, down to the line |
| GPU work | the GPU's own passes took the frame time | GPU work tab (0.9.37): which pass, how much work |
| Display / pacing | CPU and GPU both short; the GPU started late after the submit; frame-start intervals uneven | the pacing switch (0.9.41), vsync on/off A/B |
| Outside the engine | GPU started late with vsync off too; no zone grew | another process holds the GPU or CPU (OS, compositor, browser) |
| Stall / load | one zone ran > 50 ms; an event (scene load, travel, reload) in the frame | D3: what was open and loading |
| Memory growth | a zone's or site's live bytes rise steadily over minutes | D5: where it was allocated |

## Phases

### D1 Frame verdict -- why was this frame slow (done, 0.9.41)

- Per frame, recorded as counters: the interval since the last frame started
  (pacing), the main thread's work without its waits, each wait on its own
  (display, fence, swapchain image), the GPU's busy time, and the GPU's start
  delay (from the submit to its first timestamp; the GPU zones are on the CPU
  clock already).
- Each frame over budget (more than 1.5x the running median, or over an
  absolute budget) gets a class from the table and one line of text, for example:
  "frame 354, 35 ms: waited 25 ms, but our GPU work was 3 ms and started 28 ms
  after the submit -> the display, not the engine". For a CPU frame it names the
  zones that grew against the median frame (the comparison done by hand this time).
- Shown in the timeline as a coloured band under the frames, and as issues.
  `trace_check file.json` prints the same verdicts, so a trace is read in one
  command.
- Pacing: the spread of frame-start intervals as a figure of its own (the 0.9.40
  trace: change from one frame to the next, median 18.5 ms with vsync on).
- Check: `trace_check` builds a frame of each class synthetically and expects
  its class; the pacing scenarios (vsync on with pacing off and on) are
  classified as display / steady.

### D2 Spike catcher -- the moment is never missed (done, 0.9.42)

- The ring is there; what is missing is a trigger. A frame over budget, a run of
  hitches (k slow frames in 2 s), a stall over 250 ms or a memory jump writes
  the ring automatically (on a worker thread) to `diagnostics/spikes/`, with the
  D1 verdict in the file and a toast in the editor ("spike saved: 35 ms,
  display"). Thresholds and the trigger itself are live switches; at most N
  files are kept, oldest dropped.
- The frames after the trigger are kept too (half the ring before, half after),
  so what followed is visible.
- Check: `GWS_TEST_SPIKE=<frame>` sleeps on one frame; the scenario expects one
  file with that frame classified as CPU work in the test zone.

### D3 Stall naming -- a freeze says what it was doing (done, 0.9.43)

- The hang report (5 s) and every frame over 250 ms list the zones open on each
  thread at that moment (the zone stack is known: `current_zone`), how long each
  has been open, and the asset, scene or script being loaded. The 5.2 s freeze
  of 2026-12-22 would have read "scene travel > skinned models: 63 loaded, 5.2 s"
  instead of four unsymbolised addresses.
- Stacks symbolised in the report itself when the binary has symbols (on the
  dev machine; the release zip keeps its separate symbols file).
- Check: `GWS_TEST_STALL=<ms>` inside a named zone; the report names it.

### D4 Inside a zone, down to the line (done, 0.9.44)

- A sampler on demand: a thread that takes the main thread's stack every
  0.5-1 ms (SuspendThread, GetThreadContext, unwind) while a chosen zone or a
  caught spike runs. Samples are symbolised with the DWARF symbols to function
  and line, then counted.
- In the Tracking window: the zone split into functions, then its hot lines,
  each with "Open in VS Code" (`code -g file:line`). From there a breakpoint and
  the debugger (gdb through VS Code) for the one line, if the logic itself is
  the question.
- This is the line-by-line view the debugger gives, but measured while the
  program runs at speed.
- Check: a test function with a known hot loop; the sampler puts more than 80%
  of its samples on that line.

### D5 Memory over minutes -- leaks

- The ring holds 5 s; a leak needs minutes. A second, slow ring: once a second,
  live memory per zone, GPU memory per site, and counts (entities, textures,
  meshes, buffers), for an hour.
- A steady rise in one zone or site without a matching fall (slope over 10 min,
  not a single jump) becomes an issue: "zone `foliage_draws`: +2.1 MB/min for
  12 min, never freed". The allocation sites of that zone are then sampled
  (1 allocation in N records its stack) to name the line.
- Check: `GWS_TEST_LEAK` leaks a fixed amount per frame in a test zone; a
  10-minute scenario expects exactly that zone and rate. A flat heap gives no issue.

### D6 Events on the timeline (done, 0.9.41)

- Instant markers (`trace::instant` exists) for: scene load and travel, Play
  start and stop, swapchain recreated, shader / texture / material reloads, the
  wave readback switched, live switches flipped, window minimised or out of
  focus, asset loads. A spike then shows what happened in the same frame.
- Cheap; done first because D1 and D2 use the markers.

## How it is used

1. A hitch, a stutter or a freeze happens. It is already saved (D2), or a
   capture is taken.
2. The Tracking window, or `trace_check`, gives the verdict (D1): the class, the
   frame, the zone or pass, the event in the same frame (D6).
3. The class leads to the next step: CPU zone -> sampler, then the line (D4);
   GPU pass -> GPU work tab; display -> pacing switch, vsync A/B; stall -> the
   open zones (D3); growth -> the slow ring and allocation sites (D5).
4. The fix is measured the same way: a scenario that reproduces it, the
   verdict gone, and the before/after captures compared (T5).

## Order and size

D6 + D1 first (small, and they would have found both of today's problems), then
D2, D3, D4 (the largest: unwinding and DWARF symbols on MinGW), D5. Each phase
grows `trace_check` and gets a scenario, like T1-T5.

## Done so far (0.9.41)

- D1: `capture.h` `diagnose()` -- every frame over 1.5x the median (and 2 ms
  over it) gets a cause (CPU work, GPU work, display, outside the engine,
  stall) and a line naming the zones that grew, the GPU passes that ran while
  it waited, or the chain of the long zone, plus the events in that frame.
  The summary counts the slow frames by cause and reports uneven pacing (the
  median change of the frame time from one frame to the next). The counter
  `frame.vsync` tells display from outside. In the Tracking window the frame
  strip is coloured by cause (legend under it), its tooltip and the selected
  frame give the line. `trace_check file.json` prints them.
- On the 0.9.40 trace of 2026-12-22 it reads in one command: "9 slow frames:
  9 display -- waited 25 ms, the GPU ran our work 0-8 ms of it". On Play's
  start in MyGame: "stall: play.begin > play.start_playback > play.physics_world
  > physics.bodies 101 ms | in this frame: wave readback on".
- D6: markers (`trace::instant`, category "event") for Play started / stopped,
  a scene loaded or changed, scene travel, the swapchain recreated, shaders and
  textures reloaded, the wave readback switched, the window minimised /
  restored / focused, every debug switch flipped (with its value). Blue marks
  on the main thread's lane, with the text as tooltip.
- `trace_check` (56): a synthetic frame of each cause gets that cause and names
  the zone, the pass or the event; alternating 23 / 4 ms frames are reported as
  uneven pacing.

## Done: D2 (0.9.42)

- `trace.h` `set_spike_catcher(dir, on)`: on in the editor by default (Debug
  switches > Tracking > No spike catcher, or "Catch spikes" in the Tracking
  window; a game build only with `GWS_TRACE_SPIKES`), recording switched on
  with it. Triggers: a frame over 2x the running median of the last 120 (and
  8 ms over it), a stall over 250 ms (or the slow-frame limit), 6 hitches (1.5x
  the median) in 120 frames, the CPU heap +64 MB or GPU memory +128 MB in one
  frame. Not in the first 60 frames.
- The whole ring is written once half of it has passed (150 frames before the
  trigger, 149 after), on a thread of its own, to
  `diagnostics/spikes/spike_<time>_f<frame>.json`, with `spike_frame` and
  `spike_reason` in otherData. Then the file is read back, the trigger frame's
  verdict (D1) found, and the line goes to the log (`[spike]`) and the editor's
  status bar: "Spike saved: frame 251, 32.0 ms -- CPU work 31.8 ms (typical
  1.6): test_spike +30.00 ms". At most 10 a run, half a ring between two, the
  10 newest files kept (one is ~5-16 MB). The Tracking window lists them with
  the saved captures.
- Scenario runs keep theirs in `results/<name>/spikes`. Play's start in MyGame
  is caught on every run: "stall: play.begin > play.start_playback >
  play.physics_world > physics.bodies 110 ms" (D3 / a later fix).
- `GWS_TEST_SPIKE=<frame>,<ms>`: that frame works <ms> longer in the zone
  `test_spike`. `trace_check` (59): on the live recorder, one 12 ms frame among
  0.5 ms ones gives one file, one notice naming `spiky +12.00 ms`, the whole
  ring with the spike in its middle.
- Cost: recording, ~60 us a frame (`trace.record_us`), on whenever the catcher is.

## Done: D3 (0.9.43)

- Every open zone now keeps when it opened (`ZoneStack::starts`, one store).
  `Profiler::open_zones_report()` lists, for each thread with something open,
  its zones outermost first with how long each has been open -- read from
  another thread while the frame is stuck (under the profiler's lock if it can
  be had within 50 ms, so a thread that ends meanwhile cannot be freed under it).
- `trace::recent_events_report()`: the last 8 events, warnings and errors with
  how long ago, from the frame still running and the ring.
- The hang watchdog (`CrashConfig::hang_provider`, filled by the editor) puts
  both first in the hang report, under "what was running", and in the log at
  once -- before the stack samples, which take 4 s and need symbols:
  "main: test_hang 2.05 s > test_hang_inner 2.05 s ... 2.05 s ago test hang begins".
  The 5.2 s freeze of 2026-12-22 would have named its step instead of four
  addresses.
- A spike still waiting for its frames after is written when the editor
  closes, so a freeze just before closing is caught too: "frame 201, 3001.6 ms
  -- stall: test_hang 2999.60 ms > test_hang_inner | in this frame: test hang begins".
- `GWS_TEST_HANG=<frame>,<ms>`: that frame sleeps <ms> in `test_hang >
  test_hang_inner`. `trace_check` (62): a worker's open steps read from another
  thread, by name and with their time; a thread with nothing open left out.
- Stacks are still symbolised offline; the line-level view is D4.

## Done: D4 (0.9.44)

- `profiler/sampler.h/.cpp` (gws_trace, Windows): a thread of its own stops
  the main thread about every 1.6 ms (a high-resolution waitable timer; Sleep's
  15.6 ms tick gave 64 samples a second), reads its registers and walks its
  stack with `RtlVirtualUnwind`, looking each function up in the image's own
  `.pdata` by binary search -- not `RtlLookupFunctionEntry`, which can take the
  loader's lock the stopped thread may hold. Nothing in the stopped window
  allocates. Kept only while the chosen zone is open on it (its zone stack is
  read in the same window).
- Named afterwards from the build's line tables: Release is now built with
  `-g1` (function names and file:line, no variables; GCC's code is the same
  with or without it, the packages are stripped). addr2line (on PATH, a few
  usual MinGW places, or `GWS_ADDR2LINE`) runs once per sample run, without a
  window. Outside the executable: the DLL and offset.
- Tracking window > Lines: a zone (filled from the one clicked), seconds,
  Sample. Three tables: lines in our code (the line that ran, or the call it
  was in when a DLL ran), the innermost frame (driver and OS included), and
  functions (total and self). Each line has "open": `code -g file:line` in VS
  Code. "Copy as text".
- In the editor on the known loop (`GWS_TEST_HOTLOOP=1`, sampled with
  `GWS_TEST_SAMPLE=120,2,test_hot`): 1254 samples in 2 s, 391 with the zone
  open, 100% on `main.cpp:1571` -- the loop's line. Naming took 4.5 s
  (addr2line reading the 136 MB executable); the button says "Sampling..."
  until then.
- `trace_check` (68): a hot loop in its zone, a cold one outside it: samples
  kept only in the zone, over 80% in the hot function, its hottest line the
  loop's (the source line is read back and checked).
