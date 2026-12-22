# The tracking tool -- plan

Goal: one tool that tracks every computation's time, all memory (CPU and GPU)
and every issue, finely enough to take the engine's performance down to the
last microsecond and the last byte. Works in Release builds, switched on and
off at runtime, one branch when off; it measures and reports its own cost.

## What was there (0.9.31)

| Piece | State |
|---|---|
| CPU zones (`profiler.h`) | per-thread events, folded into per-tag totals each frame; the timeline thrown away. 45 zones in 3 files |
| GPU zones (`gpu_zones.h`) | ~10 timestamp zones (up to 64), durations only |
| Memory tracker (`memory_tracker.h`) | compiled out in Release; fed only by the engine's own allocators -- in practice nothing tracked |
| GPU memory | VMA, plus 77 raw `vkAllocateMemory` calls in 29 files; none of it counted |
| Clock | `steady_clock`: ~36 ns a read, steps of 100 ns on Windows (QPC at 10 MHz) |

## Phases

- **T1 Trace recorder** -- done (below).
- **T2 CPU memory** -- done (below).
- **T3 GPU memory and commands** -- done (below). Every `vkAllocateMemory`/`vkFreeMemory`
  through one wrapper (size, memory type, `__FILE__:__LINE__`), VMA's
  statistics, `VK_EXT_memory_budget` per heap, an "untracked" bucket. Per
  frame: draws, dispatches, bytes copied, barriers, pipeline binds. (ImGui's
  backend allocates on its own: said where it shows.)
- **T4 Coverage at the choke points** -- done (below). Job system tasks, render graph stages,
  every pass's `execute`, ECS systems, physics step, asset loads, scene sync;
  a GPU zone per pass; worker threads named.
- **T5 Viewer and comparison** -- done (below). An editor panel: timeline, memory graphs, top
  allocators, issues; save a capture and compare it zone by zone with
  another (another version, another setting).

Every phase: `trace_check` grows with it (synthetic data checked against what
was put in; real traces checked and summarised).

## T1 -- done

`engine/core/profiler/trace.h/.cpp` (`gws_trace`):
- The profiler hands each frame's raw events (all threads, threads that ended
  mid-frame included) to the recorder before folding them (`set_frame_sink`).
  A ring of the last N frames (`GWS_TRACE_FRAMES`, default 300): every zone,
  counters (`counter`, `add_counter`; `frame_ms` and `trace.record_us` built
  in), instants (warnings and errors from the log, via a spdlog sink, at most
  1000 a frame), thread names.
- GPU zones on the CPU's clock: `VK_KHR/EXT_calibrated_timestamps` (enabled
  when the GPU has it), recalibrated every frame while tracing; without it
  each frame's zones are anchored to when the frame was recorded (marked
  "approximate" in the file).
- Written as Chrome trace JSON (pid 1 CPU with a Frames track, pid 2 GPU,
  pid 3 counters), opened in https://ui.perfetto.dev. `otherData` carries the
  zone cost, the clock and whether the GPU was calibrated.
- Triggers: `GWS_TRACE=path` (record from the start, written at exit),
  `GWS_TRACE_SPIKES=dir` (a frame over `GWS_SLOW_FRAME_MS` writes 60 frames
  before and 30 after it, at most 5 a run), the Performance window's
  *Record trace* / *Save trace* (into the diagnostics folder's `traces/`).
- The clock: the CPU's invariant TSC scaled at startup against
  `steady_clock` (10 ms), ~9 ns a read and sub-ns steps; `steady_clock`
  elsewhere or with `GWS_PROFILE_STEADY_CLOCK=1`. One empty zone: 96 ns ->
  23 ns.
- `trace_check`: 15 checks on synthetic frames (two threads, nesting,
  counters, a warning, GPU zones inside their frames, the last frame's totals
  equal to the profiler's within 10 ns); `trace_check file.json` checks a real
  trace and prints frames (median, p95, max), the costliest CPU and GPU zones
  per frame, counters and warnings.

## T2 -- done

- `memhook.cpp` (object library `gws_memhook`, linked into the editor and
  `trace_check`): every form of the global `operator new` / `delete` (plain,
  array, nothrow, sized, aligned). Each block carries a 16-byte header -- its
  size with a mark, and the zone it was made in -- so a free, on any thread,
  is charged back to the zone that allocated. Blocks without the mark (another
  module's) are handed back untouched. `GWS_MEMTRACK=0`: plain malloc.
- `memtrack.h/.cpp` (in `gws_trace`): per zone, running totals only (two
  atomic adds an allocation, two a free); at each frame's end (a hook the
  profiler runs before the trace) live bytes and blocks, the frame's
  allocations and frees, the peak, and every 4th frame the process's private
  bytes and working set (`GetProcessMemoryInfo`; `/proc/self/statm` on
  Linux). "Not seen here" = private bytes less the tracked heap with headers:
  C libraries' malloc, the driver, the OS.
- The zone is the innermost profiler zone open on the thread. Each thread's
  zone stack and event buffer now live in `profiler.cpp`: on MinGW a
  `thread_local`'s storage is freed before its destructor runs at thread
  exit, so the profiler's own per-thread buffer was destroyed from freed
  memory (harmless until something allocated during the teardown; the hook
  made that happen). There they are in fiber-local storage with an exit
  callback; native `thread_local` elsewhere. `Profiler::instance()` is never
  destroyed.
- In the trace: counters `mem.heap_live_MB`, `mem.allocs`, `mem.frees`,
  `mem.alloc_KB`, `proc.private_MB`, `proc.working_set_MB`,
  `mem.untracked_MB`, and a stacked `mem.alloc_KB_by_zone` (the 8 zones that
  allocated most that frame, the rest together). The log lists the zones
  still holding memory twice: at close (before teardown) and after teardown
  (what the editor's teardown did not free; `main`'s own locals, such as the
  scene, are still alive there).
- Phases: `gws::profile::set_phase("startup.scene")` names what a thread is
  doing outside any zone, and memory made with no zone open is charged to it.
  The editor sets `startup`, `startup.device`, `startup.renderer`,
  `startup.meshes`, `startup.ui`, `startup.editor`, `startup.scene`,
  `frame (outside zones)` and `teardown`. Each `startup.*` phase is also a
  zone, and everything from `main` to the editor loop is one trace frame named
  `startup` (`gws::trace::label_next_frame`); the loop's frames start at
  `frame 1`. Every step of startup over a millisecond has a zone of its own
  (the Vulkan instance and device, the swapchain, each pass's `create`, the
  environment map and its IBL bakes, the water's FFT, audio, the job system
  ...), so nothing in the startup frame goes unnamed.
- `GWS_SELF_CHECKS=1` runs the startup self-checks (Play-mode physics,
  `parallel_for`, the ECS snapshot and a 100,000-entity draw benchmark), which
  every start ran before 0.9.36.
- One `operator new` in the process: the editor now links libstdc++ and
  libgcc statically (`-static-libstdc++ -static-libgcc`). With
  `libstdc++-6.dll` loaded, code inside the DLL frees with the DLL's own
  `delete`, which does not know the header: heap corruption at startup
  (0xC0000374). As a safeguard the hook stays plain malloc in any process
  that has `libstdc++-6.dll` or `libc++.dll` loaded.
- The Performance window's *Memory (CPU)* section: heap, peak, this frame's
  allocations and frees, the process, not-seen; zones by live memory or by
  this frame's allocations.
- Cost: +24 ns a new/delete pair (56 against malloc+free's 32), 16 bytes a
  block. `trace_check` (24 checks): a kept 1 MiB block charged to its zone,
  1000 blocks a frame made and freed, a block freed on another thread, an
  over-aligned type, the process holding the tracked heap, the counters in
  the trace.

## T3 -- done

- `profiler/gpumem.h/.cpp` (in `gws_trace`, no Vulkan): device memory by
  handle -- size, heap, and the site that made it -- live per site and per
  heap, this frame's allocations and frees, the peak; the heaps' sizes and
  the driver's usage and budget; VMA's used bytes against its blocks; the
  frame's commands. Rolled at the frame's end with the CPU memory (the same
  profiler hook), before the trace records the frame.
- `renderer/gpu/vulkan/gws_vk_track.h`, force-included (`-include`) into
  every C++ file of the renderer and into the editor's `main.cpp` and the
  ImGui Vulkan backend. After `<vulkan/vulkan_core.h>` it turns
  `vkAllocateMemory` / `vkFreeMemory` into counted calls carrying
  `__FILE__:__LINE__`, and `vkCmdDraw*`, `vkCmdDispatch*`, the copies, clears,
  `vkCmdPipelineBarrier` (and its items), pipeline and descriptor binds, push
  constants and render-pass begins into a counter bump followed by the real
  call. Function-like macros: a plain name (a function pointer, VMA's table)
  is left alone. It includes only `vulkan_core.h`, so `<vulkan/vulkan.h>` with
  `VK_USE_PLATFORM_WIN32_KHR` still brings its platform part later; the
  editor's other files (`terminal_panel.cpp` pins a Windows version before
  `<windows.h>`) do not get it. `gws_vk_untrack.h` takes the macros away again
  (VMA's implementation, the wrapper itself).
- VMA's device memory through `VmaDeviceMemoryCallbacks` (one site, "VMA
  (blocks and dedicated)"); its statistics (`vmaGetHeapBudgets`) every frame;
  the driver's usage and budget per heap (`VK_EXT_memory_budget`) every 4th
  frame. "Not seen here" = the driver's usage on the device-local heaps less
  what is tracked there: the swapchain, the driver's own.
- In the trace: `gpu.mem_live_MB`, `gpu.mem_device_local_MB`,
  `gpu.mem_allocations`, `gpu.allocs`, `gpu.frees`, `gpu.vma_used_MB`,
  `gpu.vma_blocks_MB`, `gpu.driver_usage_MB`, `gpu.budget_MB`,
  `gpu.untracked_MB`; `cmd.draws`, `cmd.draws_indirect`, `cmd.dispatches`,
  `cmd.copies`, `cmd.copy_KB`, `cmd.clears`, `cmd.barriers`,
  `cmd.barrier_items`, `cmd.pipeline_binds`, `cmd.descriptor_binds`,
  `cmd.push_constants`, `cmd.render_passes`.
- The log: `[gpu-mem] at close (before teardown)` (the sites holding the
  most) and `[gpu-mem] before the device goes` -- after VMA is destroyed,
  anything still listed was never freed, by file:line.
- The Performance window's *Memory and commands (GPU)* section: device
  memory, VMA, the driver's budget, this frame's commands, sites by live
  memory.
- `trace_check` (31 checks): GPU memory kept, freed and made again, by site;
  the not-seen sum; the commands rolled per frame; the leak list; the
  counters in the trace.
- First reading (MyGame, RTX 3060): 908 MB in 401 allocations (840 MB
  device-local), the driver counts 1015 MB of an 11.3 GB budget (175 MB not
  seen); VMA uses 100 MB of 256 MB of blocks. The caustics pass holds 257 MB
  in 13 images (`vulkan_caustics_pass.cpp:119`), the RT scene 155 MB in 271
  separate allocations (`vulkan_rt_scene.cpp:198`, past VMA), the shadow map
  64 MB. A frame: 404 draws (1 indirect), 22 dispatches, 61 barriers (70
  items), 25 render passes, 46 pipeline binds, 81 descriptor binds, 400 push
  constants, 12 copies. Nothing left at device shutdown.

## T4 -- done

- `trace_check file.json` reports coverage: the share of the main thread's
  frames inside zones, and of each GPU track from its first zone to its last
  (and of all GPU tracks merged), with the largest gaps by the zones on either
  side -- a frame's average and the longest single one. The gaps say where
  the next zone goes; the longest one tells a stall from a steady cost.
- GPU: the render graph's own stage timestamps (Shadow, Geometry, Lighting,
  Transparent, PostProcess) go to the trace on a second GPU track ("GPU render
  graph stages", `VulkanRenderGraph::take_stage_ticks` ->
  `GpuZones::trace_ticks`, calibrated clock only); new zones RT.Build,
  Foliage.Cull and ImGui. `GpuZones` now reads a ring only when every zone that
  ran in it is back (it took the first zone as proof, and dropped the later
  ones of a frame still running), and traces every complete ring not yet
  traced, oldest first (taking only the newest skipped every other frame).
  Within a GPU frame the untimed gaps are now ~0.3 ms; between frames the GPU
  idles (vsync / waiting on the CPU).
- Threads: every job-system worker ("job worker N"), the task worker, Jolt's
  workers ("physics worker N") are named (`gws::profile::set_thread_name`,
  now in the profiler so any library can name its threads). Each job is a
  zone named after the zone it was made in (`Job::zone`, from
  `current_zone_tag()`): the workers' time reads as `hzb.aabb`, not "job".
  Each task is a zone "task: <label>", its completion on the main thread
  "done: <label>" (`gws::profile::intern` for names made at run time).
- The profiler's per-thread buffers: a worker's zone (a task) can close while
  the main thread's `end_frame` collects every buffer; each buffer now has a
  spin lock around the append and the collection (+2 ns a zone, 30 ns), and a
  thread with zones open keeps its depth. In the trace a frame no longer
  stretches back to the start of a long task that ends in it.
- Zones added: ECS systems (each by its name, `ecs.systems`), `physics.step`,
  `scene.load`, `asset.texture`; in the editor's frame `play_weapons`,
  `scripts`, `net_tick`, `imgui_begin`, `game_ui`, `ui_menubar`,
  `ui_dockspace`, `ui_dialogs`, `play_camera`, `lights_setup`,
  `terrain_prune`, `material_reload`, `imgui_render`; entering and leaving
  Play `play.begin` / `play.end` and their steps, the physics world's build
  (`physics.bodies`, `physics.terrain_triangles`, `physics.terrain_mesh_body`,
  `physics.collider_triangles`, `physics.mesh_body`, `physics.convex_body`,
  `physics.rivers`, `physics.water_map`).
- `trace_check` (34): jobs on named workers carry their zone; an interned
  name is one copy; a zone held open on another thread across frames is
  recorded once and does not stretch the frames.
- Reading (MyGame): the main thread's frames are 97% in zones (the largest
  gap 0.06 ms), the GPU's 55% of wall time (the rest idle between frames).
  Entering Play stalls 2.6 s: 2.1 s of it the terrain made into a Jolt
  triangle mesh (`physics.terrain_mesh_body`; a height-field shape is the
  fix), 0.3 s collider triangles for 5 meshes.

## First fix from the readings: entering Play, 2.6 s -> 0.13 s

- The terrain's collision is a Jolt height field (`PhysicsWorld::add_terrain_body`,
  `TerrainGrid`): 70 ms for MyGame's terrain, where the triangle mesh took
  2.1 s. Its holes are per sample, so a carved cell takes the triangles round
  its corners with it; a small mesh patch gives back the uncarved cells next
  to holes, overlapping the field by one ring of cells so no edge between
  the two is a seam. `physics_check` [7] casts 4000+ rays (dense round the
  holes) against both and wants the same hit within 2 cm (worst 0.4 mm);
  [8] times a 512 grid (mesh 450 ms, field 60 ms). The patch body maps back to
  the terrain entity (`EntityForBody`).
- Mesh colliders: the renderer parses its models on a worker and keeps no CPU
  copy, so every Play parsed each collider's file again on the main thread
  (205 ms for 4). The OBJ reader now reads the file in one go and parses
  with `from_chars` (building_04 206 -> 5 ms, a 1.4 M-vertex city 3.3 s ->
  79 ms, the same triangles bit for bit); the files parse side by side on the
  job workers; their triangles are kept from one Play to the next and parsed
  again only when the file changes.
- Zones: `physics.terrain_heightfield`, `physics.collider_meshes`,
  `physics.collider_parse` (in place of `physics.terrain_triangles` /
  `terrain_mesh_body`).

## T5 -- done

- `profiler/capture.h` (gws_trace): a capture is the recorder's ring copied
  out (`snapshot`) or a written trace read back (`load`, a small JSON reader
  that walks the file once: two 6 MB traces in 0.16 s). The same shape for
  both: frames, a track per thread and GPU track (zones with their nesting),
  counters per frame, warnings and errors.
- `summarize`: frame times (median, p95, p99, max), each zone's cost a frame
  (calls, p95 of its frame total, longest call), the main thread's share in
  zones, the GPU's busy time; and the issues found:
  spikes over twice the median, each with the chain of longest zones that ran
  in it (`hot_path`: "play.begin 656 ms > play.start_playback > ...");
  uneven frames (p99 against the median); warnings and errors, the same
  message with other numbers counted as one; the heap, GPU memory or the
  process growing over the capture (a least-squares trend); the GPU budget
  past 80 %; GPU memory the tracker does not see; heap allocations a frame;
  time in no zone; what the zones themselves cost; and where the frame goes
  (GPU-bound, CPU-bound, or waiting: vsync / the previous frame's fence).
- `compare(a, b)`: both summaries and every zone's ms a frame side by side,
  the largest change first; counters that changed. `trace_check --compare
  a.json b.json` prints it; `trace_check file.json` now ends with the issues.
- The editor's **Tracking** window (View > Tracking, or "Tracking..." in
  Performance): Record / Capture / Follow (a capture a second) / Save (into
  the diagnostics folder's `traces`), the saved captures listed, Open as A /
  Open as B / Keep as B. Tabs: Timeline (the frames as bars -- click one; every
  thread and GPU track as lanes, zones nested, labelled; wheel zooms about
  the cursor, drag pans, double-click fits the frame; a zone clicked is
  marked everywhere; warnings as markers; the tooltip gives the zone's cost
  over the whole capture), Zones (sortable, filtered), Memory (heap, the
  process, allocations, GPU memory, draws, barriers, copies over the capture;
  who holds the CPU heap by zone and the GPU's by file:line, live), Issues
  (click one to see it in the timeline), Compare (A against B, zone by zone,
  "Copy as text").
- `GWS_TEST_TRACKING=<timeline|zones|gpu_work|memory|issues|compare>` opens the window
  and captures at frame 350 (and again at 450 for compare) for screenshots.
- `trace_check` (46): the ring and its file read back agree frame for frame,
  zone for zone, counter for counter, nesting included; compared with itself
  nothing differs; a hand-made capture: the spike is found with the zones in
  it, one error logged twice is one issue, a flat heap is no leak and a
  growing one is, the comparison orders zones by their change.

## GPU work per pass (0.9.37)

Time says a GPU pass is slow; its work says why. With **Count GPU work** ticked
in the Tracking window (the live switch `GWS_GPU_STATS`, off by default: the
queries can cost GPU time on some drivers, and scenario timings must not move),
every GPU zone and every render-graph stage is wrapped in a Vulkan
pipeline-statistics query (`PassStats`, `gpu_zones.h`; the device enables
`pipelineStatisticsQuery` where it is offered).

- Counted: vertices and primitives fed in, primitives left after clipping,
  vertex, pixel (fragment) and compute shader runs. In the trace they are the
  GPU zone's args (`ia_vertices`, `ia_primitives`, `clip_primitives`,
  `vs_invocations`, `fs_invocations`, `cs_invocations`, ...); the counter
  `gpu.scene_pixels` is the scene's size that frame.
- The **GPU work** tab: each pass's counts a frame, and pixel shader runs per
  scene pixel (over 1 for a full-screen pass is overdraw, or a target larger
  than the scene: the shadow map, the window for ImGui). The timeline's
  tooltip gives one zone's counts.
- Vulkan allows one statistics query open at a time, so a zone opened inside
  another counted one is timed but not counted; the whole-frame zone
  (`GWS_GPU_FRAME_ZONE`) is never counted, so the passes inside it are.
- `GWS_TEST_TRACKING=gpu_work` shows the tab for screenshots. `trace_check`
  (48): a pass's counts are written, read back and averaged per frame, the
  same from the file and the live capture.
- First reading (scratch overview, 1169x454 scene): the shadow pass runs 13.4 M
  pixel shader invocations a frame for a depth-only pass, ImGui 5.7 M for the
  window, Caustics 3.4 M; Geometry shades 0.67 of the scene's pixels.
- Acted on: opaque shadow casters now draw with a depth-only pipeline (no
  fragment shader; only materials with an alpha cutoff keep the alpha test),
  13.4 M -> 0 pixel shader runs. The pass went 1.15 -> 1.12 ms: it is bound by
  geometry -- 1.19 M of its 1.25 M triangles are terrain at full detail (Detail
  distance x2.5 keeps the first coarser terrain tier out to ~960 m).
- Then (0.9.38): each terrain chunk tier measures its own error (the farthest a
  full-density vertex lies from the tier's triangles; a hole's rim moving
  counts) and switches in where that is under half a pixel from the chunk's
  nearest point (primitive_lod's bound), capped at the old distance rule so no
  chunk ever gets more triangles. Shadow / Geometry, before -> after (GPU ms,
  primitives): overview 1.10 -> 0.46 ms (1.24 M -> 0.25 M) / 0.55 -> 0.29 ms;
  river_lake 0.97 -> 0.65 / 0.28 -> 0.21; play 1.39 -> 0.71 / 0.43 -> 0.22. The
  pictures: unchanged but for a ground plane's z-fighting with the terrain,
  whose stripes moved (0.17 % of overview's view).
- Then (0.9.39), the caustics: the one "Caustics" GPU zone is now one per step
  -- `Caustics water`, `casters`, `backs`, `receivers`, `photons`, `splats`
  (`VulkanCausticsPass::record`'s step callback; main.cpp opens the zones). At
  the scratch project's 2048 map the casters step was 0.5-1.4 ms for 30 K
  triangles: the sea's plane (y -1) covers the whole box, and under the land
  every texel ran the full wave normal. `water_caustic.frag` now discards still
  water where the water field says land (shore distance under -2 m) -- the
  photons skipped those texels already. The receivers ran the shadow caster's
  alpha test 6-9 M times for surfaces that are never cut-outs: depth-only now.
  The splats drew 2 M vertices per branch over the whole box even when no
  photon landed; the photon pass now gathers where each branch's photons
  landed (per workgroup, then one atomic each), `caustic_splat_args.comp`
  writes the draw, and the splats are drawn indirectly over that rectangle
  (only triangles of three landed photons were ever drawn, so the picture is
  the same). Caustics total, before -> after (GPU ms): overview 1.18 -> 0.33,
  river_lake 2.38 -> 1.07, play 2.15 -> 0.64. Pictures unchanged in every
  scenario under validation. Still open: under the sea (Big's sea_under) the
  map is all water -- casters 1.2 ms and photons 1.15 ms are real work there.
- Then (0.9.40), the water: its two GPU zones are now one per step --
  `WaterWaves spectrum / ifft / final / readback` and `Water copy / depth / wet
  / surface / under` (step callbacks on VulkanWaterWaves::update and
  VulkanWaterPass::execute). The FFT itself is ~0.2 ms; copying its 1.5 MB
  shift back to the CPU every frame was 0.27 ms, for Play's floating and
  swimming only -- now copied while Play runs, or for 240 runs after
  surface_offset last asked (a slot that was not copied is never read). The
  water's depth phase ran the full water.frag with its colour masked off: it
  now runs water.frag built with WATER_DEPTH_ONLY (its discards, then nothing;
  a row of its own in the shader table, so hot reload keeps both in step) --
  0.25 -> 0.07 ms at the river, 0.15 -> 0.07 ms from above. The procedural
  grids (water.vert) draw indexed, each lattice point shaded once instead of
  six times (vertex shader runs halved; the step was not vertex-bound). Water
  and waves together (GPU ms, sums of the split zones, which read a little
  high): overview 0.69 -> 0.44, river_lake 0.93 -> 0.66; play keeps its
  readback (Play). Still open: the surface shading itself, ~2.4 ns a pixel
  (0.28 ms for 0.12 M pixels at the river).

## Frame pacing and frame verdicts (0.9.41)

- With vsync on, a loop that runs ahead of the display was held back in uneven
  pairs -- 23, 4, 22, 4 ms at 75 Hz (13.3 on average), in some runs and not
  others -- and the simulation, stepping by the time between frames, moved
  unevenly while the screen refreshed evenly. Each frame now starts once the
  frame before last is on screen (`VK_KHR_present_id` + `VK_KHR_present_wait`,
  zone `wait_for_display`): 7 runs of 7 steady (frame to frame 0.3-0.5 ms),
  against 2 of 4 alternating without it (18.8 ms). Live switch Rendering >
  Frame pacing: steady (default), off, low latency (waits for the last frame).
  Without the extension the frame time is averaged over the last 4 frames.
  `GWS_NO_PRESENT_WAIT=1` leaves the extension off.
- The frame verdicts and the event markers: DIAGNOSIS_PLAN.md D1 and D6.

