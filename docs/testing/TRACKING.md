# Tracking: where the time and the memory go

One tool records every zone on every thread, every GPU pass, all CPU and GPU
memory, and every warning. When a frame is slow it says why. It works in Release
builds, is switched on and off while the editor runs, and reports its own cost.

The code is in `engine/core/profiler/`, the window in
`editor/src/tracking_panel.cpp`, and the check is `trace_check`.

## When something is slow

1. **Something hitched, stuttered or froze.** It is probably saved already: the
   spike catcher is on by default and writes to `diagnostics/spikes/`. Otherwise
   press **Capture** in the Tracking window (**View > Tracking**).
2. **Read the verdict.** The Issues tab, the coloured frame strip and
   `trace_check file.json` all name the cause, the frame, the zone or pass, and
   what happened in that frame (Play started, a scene loaded, a switch flipped).
3. **Take the next step for that cause:**

| Cause | What it looks like | Next step |
|---|---|---|
| CPU work | the main thread was busy, and one zone grew against the typical frame | **Lines** tab: sample inside that zone, down to the source line |
| GPU work | our own GPU passes took the frame | **GPU work** tab: which pass, and how many vertices and pixels it shaded |
| Display | CPU and GPU both short, vsync on, the GPU started late | Debug switches > Rendering > Frame pacing; compare with vsync off |
| Outside the engine | the GPU started late with vsync off too, and no zone grew | another program is using the GPU or CPU |
| Stall | one zone ran for more than 50 ms | the line names the chain of open zones |
| Memory growth | a zone or a GPU allocation site rises steadily for minutes | **Memory > Over minutes**, then **Find where** |

4. **Measure the fix the same way.** Keep the capture from before as B, take a
   new one as A, and read the **Compare** tab, or run
   `trace_check --compare a.json b.json`.

GPU times are only comparable inside one session, at the same temperature. Run
A, B, A, B rather than A once and B once.

## The Tracking window

**Record** keeps the last frames, **Capture** takes them now, **Follow** takes a
capture every second, and **Save** writes one to the diagnostics folder's
`traces/`. Saved captures and caught spikes are listed and can be opened as A or
B.

- **Timeline.** The frames as bars, coloured by cause. Click one to see every
  thread and GPU track with its zones. The wheel zooms, dragging pans and a
  double-click fits the frame. Blue marks are events and carry their text.
- **Zones.** Every zone's cost per frame: calls, average, p95 and longest call.
- **GPU work.** Vertices, primitives, and vertex, pixel and compute shader runs
  per pass, and pixel shader runs per scene pixel. More than 1 for a full-screen
  pass means overdraw. Tick **Count GPU work** first; it is off by default
  because the queries can cost GPU time on some drivers.
- **Memory.** The heap by zone and GPU memory by file and line, live, with
  curves over the capture, and what the GPU memory is for. *Over minutes* is the
  leak finder.
- **Issues.** Spikes, uneven pacing, frames that take turns (*alternating
  frames: 14 ms / 25 ms*), missed refreshes, warnings and errors, memory growth,
  a GPU budget past 80 %, time in no zone. Click one to see it in the timeline.
- **Compare.** A against B, zone by zone, the largest change first.
- **Lines.** Where inside a zone the time goes. "open" jumps to the line in VS
  Code.

A trace file is Chrome trace JSON and also opens in https://ui.perfetto.dev.

## A program on another computer

A dedicated server, or a game on a computer where it runs badly, can be looked at from your editor.

1. Start it there with `--watch`: `dedicated_server --watch`, `"My Game.exe" --watch`. Its log says
   `[watch] this program can be looked at from another computer: ... port 7788, code 493817`.
   (`--watch 7900` takes another port, `--watch-code <code>` a code of your own: the
   easier way with an exported game, which has no window for its log.)
2. In your editor, **View > Tracking**, choose **another computer**, give its address and the code,
   and press **Connect**.
3. Everything in the window is then about that program: **Capture**, **Follow**, the timeline, the
   costs, the issues, comparing. **Save** writes what you see to your own disk.

Recording goes on with the connection and is as it was before when you leave. One editor can look at a time.

A server shows each step as a frame: `server.tick`, in it `server.physics`, and `server.wait` until the next
step is due. The counters `server.clients` and `server.entities` say how much there was to do.

Without `--watch` no port is open. What goes through is what stands in a capture: zones, counters, and
warnings from the log. It is **not encrypted**. Use it in your own network; over the internet, through a
tunnel: `ssh -L 7788:localhost:7788 you@server`, then connect to `localhost`. Windows asks once whether the
program may be reached from the network. Not shown from afar: **Lines**, and who holds the memory.

The code is `engine/core/profiler/watch.h`, the check `watch_check`.

## The Performance window

**View > Performance** shows what a frame costs right now. Its numbers are averages of
half a second and change twice a second, so that they can be read; **Hold the numbers**
keeps them as they are. A row that stands further in is a part of the row above it:
`draw.emit` is inside `build_draw_items`, its time is not on top. Its tooltip says what
the row costs without its parts. What the other cores did is a list of its own.

## What each part does

### Zones

`GWS_PROFILE_ZONE("name")` times a scope. Workers, tasks and physics threads are
named, and a job carries the zone it was started from, so a worker's time reads
as `hzb.aabb` and not as "job". `gws::profile::set_phase("startup.scene")` names
what a thread is doing outside any zone. Everything from `main` to the first
frame is one trace frame called `startup`.

GPU zones are on the CPU's clock (`VK_KHR/EXT_calibrated_timestamps`). Without
that extension they are placed by when the frame was recorded, and the file says
"approximate".

### Verdicts

A frame counts as slow when it is over 1.5 times the median and at least 2 ms
over it. Each slow frame gets one of the causes above and one line, for example:

```
stall: play.begin > play.physics_world > physics.bodies 101 ms | in this frame: wave readback on
```

### The spike catcher

On by default in the editor. A game build has it only with `GWS_TRACE_SPIKES`.
It saves the whole ring, half before the moment and half after, when:

- a frame takes over twice the running median and at least 8 ms more;
- a frame takes over 250 ms;
- 6 of the last 120 frames were slow;
- 60 frames in a row were short and long in turn (one file, until that stops);
- the CPU heap grows by 64 MB, or GPU memory by 128 MB, in one frame.

The first 60 frames do not count. At most 10 files are written in a run, and the
10 newest are kept. The verdict appears in the status bar and the log
(`[spike]`). Scenario runs keep theirs in `results/<name>/spikes`.

To switch it off: Debug switches > Tracking > No spike catcher.

### Freezes

After 5 seconds without a frame (a minute while the program starts, a scene is loaded or
Play begins, and in the 30 frames after that) the hang report starts with "what was running":
each thread's open zones with how long each has been open, then the last events,
warnings and errors. It is readable without symbols and is in the log before the
stack samples are taken. Then come three stacks of the main thread, two seconds
apart, and one of each other thread.

Crash and hang reports are text files in
`%LOCALAPPDATA%/GameWorldshaper/diagnostics`; the newest 50 of each kind are kept.
The last line of a stack is a command for `addr2line` that names its functions. There
is no memory dump beside them any more: writing one could freeze the editor for good.

### Down to the line

The **Lines** tab stops the main thread about every 1.6 ms for a few
microseconds, but only keeps samples while the chosen zone is open, and walks its
stack. `addr2line` names the addresses afterwards, so the result takes a few
seconds to appear. Release builds carry line tables (`-g1`) for this; packages
are stripped. Windows only.

Nothing in the stopped window may allocate or take a lock the stopped thread
could hold. That is why the stack is walked from the image's own `.pdata` and not
with `RtlLookupFunctionEntry`.

### CPU memory

The global `operator new` and `delete` put a 16-byte header before each block
with its size and the zone it was made in, so a free on any thread is charged
back to the right zone. "Not seen here" is the process's private memory minus
that: C libraries, the driver, the OS.

The editor links libstdc++ statically because there must be exactly one
`operator new` in the process. With `libstdc++-6.dll` loaded, code in the DLL
frees blocks with its own `delete`, which does not know the header. In a process
that has that DLL loaded the hook therefore stays plain `malloc`.

### GPU memory and commands

`gws_vk_track.h` is force-included into the renderer and turns
`vkAllocateMemory`, draws, dispatches, copies, barriers and binds into counted
calls that carry file and line. Anything still listed after the device's teardown
was never freed.

The renderer takes all its memory from one allocator, VMA, which hands out parts of
large blocks. A picture or a buffer gets its memory with `memory_for`, and gives it
back with `give_back` (`gpu_memory.h`):

```cpp
vkCreateImage(vk, &info, nullptr, &image_);
if (!memory_for(image_, memory_)) return false;                       // the card's own
if (!memory_for(buffer_, buffer_memory_, MemoryFor::Writing, &at_)) return false;   // written at at_
```

VMA's blocks are one row in the list of places. What `memory_for` took has a row of
its own beneath it, with the line that asked: a part of a block, not more memory.
Nothing in the renderer or the editor calls `vkAllocateMemory` itself;
`includes_check` fails if something does.

Each piece also has a kind, which says what it is for: vertices, indices, ray
tracing, ray tracing scratch, textures, terrain, plants, render targets, written
by the CPU, other. VMA's pieces are told apart in one place (`vma_impl.cpp`), by
what their buffer is used for; what `memory_for` takes by the file that asked for it
(`gpu_memory.cpp`). Where neither says enough, code that takes memory names the
kind itself:

```cpp
const gws::gpumem::KindScope kind(gws::gpumem::Kind::Terrain);
```

All kinds and what is unused in VMA's blocks add up to all the memory there is. It
shows in the Performance panel (Memory and commands), in this window's **Memory**
tab, in the trace as `gpu.kind.<name>_MB`, and in the log at close:

```
[gpu-mem] at close, by kind: vertices 812.4 MB | textures 640.0 MB | ... | driver: 2310 of a budget of 11200 MB
```

### Memory over minutes

Once a second, for an hour, a slow ring keeps every zone's heap, every GPU
allocation site, the totals and the entity count. A series is reported as growing
when, over the last 10 minutes, it rises by at least 0.5 MB a minute, gives almost
nothing back, and rises in every third of that window. A cache that fills or a
scene that loads therefore is not reported.

**Find where** then records the call stack of one allocation in 16 made in that
zone and names the lines by the bytes they still hold.

### From the hand to the screen

View > Performance shows how long it takes from a key, a click or a movement of the mouse to the
picture that shows it, and a capture has it as the counter `frame.input_ms`. It is measured, not
estimated: each picture is followed from the moment its input was read until the screen shows it
(with vsync, `VK_KHR_present_wait`) or the card has finished it (without). Half the time between two
readings is added, because a key that is pressed waits for the next one. What the mouse and the
screen take themselves comes on top. With vsync it is known only while the loop is paced (see below).

A frame first waits, for the screen and for the card, and reads the input after that
(`frame_start.h`), so the wait does not make the input older. Debug switches > Rendering > **Input
before the waits** (`GWS_INPUT_FIRST=1`) turns that round, to compare.

### Frame pacing

With vsync on, a loop that runs ahead of the display used to be held back in
uneven pairs (23 ms, 4 ms, 23 ms ...), and motion looked jerky at a steady
average. A frame now starts once the frame before last is on screen
(`VK_KHR_present_wait`).

That gives a frame two refreshes from its start to the screen. The main thread's
work, the card's work and about 6 ms more have to fit: the image must be ready
2 to 3 ms before the refresh, and some frames take longer than others. When they
do not fit, frames take one refresh or
two (13, 27, 13, 27 ms at 75 Hz), although neither part is that long. Then the
loop waits for the frame before that one instead, which costs one refresh more
delay (`frame_pacing.h`). The counter `frame.behind` in a capture says which: 1
or 2.

When the card alone needs longer than a refresh, some frames stay on screen for
two whatever the loop does. Only less work for the card helps there.

Debug switches > Rendering > Frame pacing has steady (the default), off, low
latency, and two at a time (always the frame before last, to compare). Without
the extension the frame time is averaged over the last four frames.

## What it costs

| | |
|---|---|
| one zone | 23 to 30 ns |
| one `new` and `delete` | 24 ns more than `malloc` and `free`, and 16 bytes |
| recording | about 60 µs a frame (the counter `trace.record_us`) |
| switched off | one branch |

## From the command line

```
trace_check                         # the tool's own tests
trace_check file.json               # frames, costliest zones, coverage, verdicts, issues
trace_check --compare a.json b.json # every zone side by side
```

## Switches

Set as environment variables before the start. Those marked *live* are also in
**View > Debug switches**.

| | |
|---|---|
| `GWS_TRACE=<file>` | record from the start and write the file at exit |
| `GWS_TRACE_FRAMES=<n>` | how many frames the ring holds (300) |
| `GWS_TRACE_SPIKES=<folder>` | the spike catcher on, writing there |
| `GWS_NO_SPIKE_CATCHER=1` | the spike catcher off (*live*) |
| `GWS_SLOW_FRAME_MS=<ms>` | the limit for a stall, and for the profiler's `[slow-frame]` lines |
| `GWS_SLOW_FRAME_MAX=<n>` | how many `[slow-frame]` lines a run may write |
| `GWS_HANG_SECONDS=<s>` | how long without a frame counts as a freeze (5); twelve times as long while loading |
| `GWS_GPU_STATS=1` | count each GPU pass's work (*live*) |
| `GWS_GPU_FRAME_ZONE=1` | one GPU zone round the whole scene (*live*) |
| `GWS_FRAME_PACING=0/1/2/3` | steady, off, low latency, two at a time (*live*) |
| `GWS_NO_PRESENT_WAIT=1` | the present-wait extension left off |
| `GWS_MEMTRACK=0` | `operator new` is plain `malloc` |
| `GWS_MEMWATCH_MS=<ms>` | how often the slow memory ring samples (1000) |
| `GWS_LEAK_WINDOW_S=<s>` | the window growth is judged over (600) |
| `GWS_ADDR2LINE=<path>` | which `addr2line` names the stack addresses |
| `GWS_PROFILE_STEADY_CLOCK=1` | `steady_clock` instead of the CPU's time-stamp counter |
| `GWS_SELF_CHECKS=1` | run the startup self-checks |

### The editor at rest

Behind another window for two seconds the editor draws 10 pictures a second, and 30 when
nothing has been touched for ten seconds (`editor_rest.h`; **View > Rest while nobody works
with it**). Not in Play, while a task runs, in an exported game, or in a measured run
(`--frames`, `GWS_FIXED_DT`, `GWS_TRACE`; `GWS_TEST_REST=1` lets a `--frames` run rest). The
time it waits is the zone `rest`. The Performance window and the `[health]` line leave it out:
they say how fast the editor can go, and that it rested.

### Faults of known cause

These make a problem on purpose, to show that the tool finds it.

| | |
|---|---|
| `GWS_TEST_SPIKE=<frame>,<ms>` | that frame works longer, in the zone `test_spike` |
| `GWS_TEST_HANG=<frame>,<ms>` | that frame sleeps in `test_hang > test_hang_inner` |
| `GWS_TEST_HOTLOOP=1` | a hot loop in the zone `test_hot` every frame |
| `GWS_TEST_SAMPLE=<frame>,<s>,<zone>` | sample that zone; the lines go to the log |
| `GWS_TEST_LEAK=<KB>` | that much is kept every frame, in the zone `test_leak` |
| `GWS_TEST_SITES=<frame>,<s>,<zone>` | record where that zone allocates; the sites go to the log |
| `GWS_TEST_TRACKING=<tab>` | open the window on a tab (`timeline`, `zones`, `gpu_work`, `memory`, `issues`, `compare`, `lines`) and capture |

## See also

- [SCENARIOS.md](SCENARIOS.md): scripted runs that record traces and compare pictures
- [DEBUG_SWITCHES.md](DEBUG_SWITCHES.md): flipping switches while the editor runs
- [PERFORMANCE_PROBES.md](PERFORMANCE_PROBES.md): narrower probes for motion, animation and the GPU
- [PERFORMANCE_AUDIT.md](../research/PERFORMANCE_AUDIT.md): what has been measured and fixed so far
