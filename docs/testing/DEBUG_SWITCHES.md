# Debug switches (live)

The engine's debug views, A/B switches, tunables and logs, which used to be
set only by environment variables at start (`GWS_NO_SSR=1`, `GWS_WATER_DEBUG=3`
...), are now in one list. You can change each one while the editor runs.

## Use

**View > Debug switches** opens the window.

- **The list.** The switches are grouped: Effects, Water, Foliage, Rendering,
  Animation, Play view, ECS, Logging.
  - A flag is a checkbox, a view is a drop-down, and a tunable is a slider with
    an "override" box. With the box clear, the engine's own value is used.
  - A switch that differs from its value at start is shown in yellow.
  - Hover over a switch to see what it does and the name of its variable.
- **Search, Changed only.** These filter the list.
- **Back to start values.** Returns every switch to what its variable said
  when the editor started.
- **Copy as scenario lines.** Copies the switches now set as `env = NAME=value`
  lines, ready to paste into a `.scenario` file (see SCENARIOS.md).
- **Set at start.** This group lists the switches that are read once while the
  engine starts (validation, vsync, ray tracing off, half-size reflections ...).
  They are shown read-only: set the variable and restart to change one.

### Before and after

With **Picture before each flip** on (the default), flipping a switch first
keeps a picture of the viewport as it was. The switch changes one frame later.
With **Split view** on, the viewport then shows:

- the picture left of a divider, labelled with what was flipped
  ("before: Water view was off");
- the live view right of it ("now").

Drag the divider across the viewport to move it. **Hold: show before** shows the
whole picture for as long as it is held. **Take before picture** keeps one by
hand, for example before several changes. **Drop it** removes the picture.

The picture is a still: move the camera and it no longer matches, so take a new
one. A change of the viewport's size drops it.

The window also shows the frame's cost now and when the picture was kept, and
the change in percent:

- **CPU** is the main thread's own work, without the time it spends waiting
  for the GPU, a swapchain image or vsync.
- **GPU** is every timed pass.

Both are smoothed over about a third of a second.

## For code

The list is `engine/core/profiler/live_switches.h`, one `X(...)` line per switch:
its id, variable, group, kind, when it is read, range, label, help and, for a
view, the names of its values.

```cpp
#include "profiler/live_switches.h"
if (::gws::live::on(::gws::live::NoSsr)) ...                    // a flag
int v = ::gws::live::int_or(::gws::live::WaterDebug, 0);         // a number, or the default
float px = ::gws::live::float_or(::gws::live::FoliageNearPx, 300.0f);
```

- A read is one relaxed atomic load, so it is fine inside a loop over every
  entity.
- **Read a switch where it is used.** Never cache it in a `static const`: then
  it only ever has its value at start.
- Every switch still starts from its variable, read the same way as before (a
  flag is on whenever its variable is set). Scripts and scenarios that set
  variables work unchanged.
- A new switch is one line in the list plus its read. A switch that can only
  be read once at start gets `Start`; the panel then shows it read-only.

## Tests

`GWS_TEST_LIVE=<frame>:<VAR>=<value>[,...]` flips switches at those frames the
same way the panel does: the picture first, then the flip. `GWS_TEST_LIVE_OPEN=1`
opens the window. For example, a scenario with

```
env = GWS_TEST_LIVE=150:GWS_WATER_DEBUG=3
env = GWS_TEST_LIVE_OPEN=1
```

ends with the split: the lake as drawn on the left, its depth view on the right.
