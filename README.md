# GameWorldshaper

A Vulkan game engine and editor for Windows and Linux, written in C++20.

```bash
cmake --build build/linux-debug --target editor --parallel && ./build/linux-debug/bin/editor
```
Deferred renderer, ECS gameplay layer, Jolt physics, spatial audio, and an editor
you can extend in Python, C++ or C# without rebuilding it. Projects are launched and
kept up to date through the [GameWorldshaper Hub](https://github.com/orgolis/WorldShaper-Hub).

> **Licence:** source-available, not open source. Free to use, learn from and ship
> with; attribution required; a 3% royalty applies only above EUR 250,000 lifetime
> revenue per product. See [Licence](#licence).

---

## Status

**v0.9.54.** Usable and under active development by a small team.

| | |
|---|---|
| Platforms | Windows (installable through the Hub) · Linux (release package or source — see [Linux](#linux)) |
| Renderer | Vulkan 1.3, deferred, PBR, optional hardware ray tracing |
| Physics | Jolt |
| Audio | miniaudio, spatialised, with a mix-bus mixer |
| Scripting | Python (pocketpy), C++ (compiled to a DLL), C# (.NET) |
| Tests | 100+ check binaries run through `gws test`, on Windows and Linux CI |

What exists, what is missing and what comes next is in
[`docs/ENGINE_PLAN.md`](docs/ENGINE_PLAN.md). [`docs/README.md`](docs/README.md) lists
all documentation.

---

## What is in it

**Rendering** — deferred G-buffer, an energy-conserving PBR surface model
(clearcoat, sheen, HDR emission), sun, point, spot and area lights, shadow-mapped or
ray-traced shadows, ambient occlusion and reflections in screen space or ray traced,
DDGI probe GI, glass that refracts (absorption, dispersion), caustics from glass,
water and mirrors, volumetric fog with fog volumes and coloured light shafts,
raymarched clouds, auto-exposure, bloom, ACES tone mapping, FXAA, occlusion culling.

**Worlds** — terrain with sculpting, erosion and eight layers, whole worlds from
presets, rivers, lakes and a sea with waves, forests and grass drawn by the GPU, a
floating origin for large maps. See
[`docs/systems/WORLDS_AND_WATER.md`](docs/systems/WORLDS_AND_WATER.md).

**Editor** — docked panels, transform gizmos, undo for whatever changes the scene, copy
and paste, autosave with recovery after a crash, an asset browser with drag-and-drop,
terrain sculpting, a node-based material graph that compiles to SPIR-V, a VFX module
stack, a timeline sequencer, an animation state-machine graph, curve and gradient
editors, level-design tools (snapping, arrays, splines, scatter), a command palette, and
an audio mixer.

**Gameplay** — movement from walking to wall runs and swimming, guns, melee,
abilities, statuses and perks, skill trees, inventory and loot, NPCs that patrol, see,
hear and fight, survival and stealth, logic graphs, game UI, saving with slots and
checkpoints. Rules for quests, crafting, shops, vehicles and building are in the code
and cannot be used from a project yet
([plan](docs/ENGINE_PLAN.md#gameplay)).

**Online play** — co-op, raids and duels hosted by a player: friends join with a
six-character **lobby code** -- found on the local network or over the internet
(the public BitTorrent DHT, then a direct connection through most home routers: no
server, no account), or through `lobby_server` (shipped with the engine, run on any
reachable machine; it relays, so it gets through every network) -- or by address on
a LAN. See [`docs/systems/ONLINE_PLAY.md`](docs/systems/ONLINE_PLAY.md).

**Shipping** — **Project → Export Game…** makes the project into a game: on Windows
a folder with the game's own program (its name, icon and version; no console), its
C++ and C# scripts built ahead so players need no compiler, the player's settings and
saves kept per player, and a `.zip` to share; a single `.run` file on Linux. See
[`docs/EXPORTING_A_GAME.md`](docs/EXPORTING_A_GAME.md).

**Tooling** — `gws`, a CLI covering `test`, `cook`, `validate`, `docs`, `project`,
`run`, `build`, `crash`, `shaders`, `world` and `screenshot`. A
[tracking tool](docs/testing/TRACKING.md) that names what made a frame slow, and
[scenarios](docs/testing/SCENARIOS.md) that play a scene and compare its pictures and
times with the last run. Crash reports symbolise against published debug symbols.

---

## Getting started

### Just want to use it

Install the [Hub](https://github.com/orgolis/WorldShaper-Hub), then
**Engine Versions → Check for Updates**. It downloads a release, manages versions and
launches the editor. You do not need to build anything. It needs Windows 10 or 11, a
64-bit processor from about 2012 or later (SSE4.2) and a graphics card with Vulkan 1.3.

On Linux the Hub cannot download engines yet. Take
`engine-vX.Y.Z-linux-x86_64.tar.gz` from a
[release](https://github.com/orgolis/c-Engine-Game/releases) instead, extract it
anywhere and run `./editor`. Its `README-LINUX.txt` lists the requirements
(glibc 2.39 or newer, which means Ubuntu 24.04, Debian 13, Fedora 40, Arch or later,
plus a Vulkan driver).

### Building from source on Windows

**Requirements**

- Windows 10/11
- [Vulkan SDK](https://vulkan.lunarg.com/) 1.3+
- CMake 3.20+ and Ninja
- A C++20 compiler. The canonical toolchain is **Strawberry Perl's MinGW g++**, which
  the presets pin by absolute path so the build cannot silently fall back to MSVC.

```sh
git clone --recurse-submodules https://github.com/orgolis/c-Engine-Game.git
cd c-Engine-Game
cmake --preset windows-debug
cmake --build --preset windows-debug
```

`--recurse-submodules` is not optional — ten submodules must populate or configure
fails.

**Run the editor**

```sh
./build/windows-debug/bin/editor.exe
```

**Run the checks** — from the repository root; several checks locate assets relative
to it.

```sh
./build/windows-debug/bin/gws.exe test
```

The checks that need a graphics card are skipped unless you pass `--gpu`. On GitHub they
run on Linux, with a driver that draws on the CPU, and so do three small scenes that are
compared with [kept pictures](docs/testing/SCENARIOS.md#in-ci).

### Building from source on Linux

**Requirements** — the same packages CI installs on Ubuntu 24.04:

```sh
sudo apt-get install build-essential cmake pkg-config \
  libvulkan-dev glslang-tools libgl1-mesa-dev \
  libwayland-dev wayland-protocols libxkbcommon-dev \
  xorg-dev libx11-xcb-dev
```

plus a Vulkan driver for your GPU — on Ubuntu, `mesa-vulkan-drivers` covers Intel
and AMD.

```sh
git clone --recurse-submodules https://github.com/orgolis/c-Engine-Game.git
cd c-Engine-Game
cmake --preset linux-debug          # once
cmake --build build/linux-debug --target editor --parallel
./build/linux-debug/bin/editor
```

Run the checks with `./build/linux-debug/bin/gws test`, from the repository root.

---

## Linux

Linux support is real but younger than Windows. Precisely:

**Verified** — every push builds the editor, `gws` and the full check suite on
Ubuntu 24.04 and runs them headlessly, alongside the Windows job. It also builds the
release package and smoke-tests it: every linked library resolves, the binaries
keep their executable bit, the headless runtime runs from the package, and the
packaged editor is started on Mesa's software Vulkan driver. The editor itself has
been run on Intel Iris Xe under Mesa.

**Not verified yet** — other GPUs and drivers (NVIDIA's proprietary driver in
particular), and distributions other than Ubuntu. Reports are welcome.

**Windows-only for now**

- **C++ and C# scripting.** Python scripts and editor extensions work everywhere;
  the C++ host builds a DLL and the C# host loads .NET from `Program Files`.
- **Crash reports** are written, but without a stack trace.
- **Installing through the Hub.** Releases from 0.8.5 on carry a Linux package, but
  the Linux Hub cannot download it yet; extract it by hand.

The folder picker uses `zenity`, falling back to `kdialog`; with neither installed it
does nothing.

**Where files go** — settings and recent projects in `~/.config/gameworldshaper`, the
shader pipeline cache in `~/.cache/gameworldshaper`, logs and crash reports in
`~/.local/state/gameworldshaper/diagnostics`. Each respects its `XDG_*_HOME`
override. (On Windows: `%APPDATA%\GameWorldshaper` and
`%LOCALAPPDATA%\GameWorldshaper`.)

---

## Performance on weaker hardware

If the editor is slow, open **Post-Processing → Quality** and pick **Low**. It
disables the passes whose cost does not depend on scene complexity — ray-traced
shadows, SSAO, SSR, clouds, volumetric light and fog, caustics — and halves the
render scale. On
integrated graphics the first launch selects Low automatically.

**View → Performance (Stage 14) → GPU (N2)** shows per-pass GPU timings sorted by
cost, with a **Copy breakdown** button that puts the numbers on the clipboard. If you
report a performance problem, that paste is the useful thing to include.

The full analysis — what costs what, and why a near-empty scene can still be slow —
is in [`PERFORMANCE_AUDIT.md`](docs/research/PERFORMANCE_AUDIT.md).

---

## Extending the editor

Drop a script in `<project>/editor_scripts/` and it adds commands to the editor:

```python
import engine

def on_start(e):
    engine.register_command("Count Entities", "Script", "count_entities")

def count_entities():
    engine.set_status("This scene has " + str(engine.entity_count()) + " entities")
```

Commands appear in the palette (Ctrl+P) and in **View → Extensions**, and the file
hot-reloads when you save it. **Reload All** in that window also finds new files. The same
works in C++ and C# on Windows. Use **View → Extensions → New Extension…** for a working
starting point.

If an extension brings the editor down, the next start of the project offers to open it
without its scripts and extensions
([Autosave, and what is left after a crash](docs/systems/SCENE-MANAGEMENT-SYSTEM.md#autosave-and-what-is-left-after-a-crash)).

---

## Contributing

Issues and pull requests are welcome. [LICENSE](LICENSE) section 10 covers
contributions, and the short version is that **contributing costs you nothing**: you
keep the copyright in what you write, and you keep every right the licence grants
anyone else — use, modify, and publish and sell your own products on the same terms.
What you grant back is permission for the Licensor to ship your contribution as part
of the Engine, including under future licence versions, which is what makes the
Engine relicensable as a whole without tracing every past contributor.

Conventions worth knowing:

- **Every behavioural change ships with a check.** There are more than 100 of them and
  they run headlessly; a fix without one tends to come back.
- **Assertions target the failure mode, not the happy path.** The bugs that survive
  here are the quiet ones — a pass that reports a plausible wrong number, a document
  that saves without one field. Several checks exist specifically because a green
  test once certified something broken.
- **Green CI is not every card.** The checks that need one, and three small scenes, run
  there with a driver that draws on the CPU. A change to the renderer or device setup
  should also be checked on a real card with `gws test --gpu` before it merges.
- **Runtime files do not belong in the repository.** Settings, caches, logs and crash
  reports go to per-user directories (see [Linux](#linux)); if one appears in
  `git status`, something resolved a path against the working directory.

---

## Licence

**Source-available. Not open source.** See [LICENSE](LICENSE) for the terms; in short:

- Free to read, build, modify and ship products with, commercially or otherwise.
- **Attribution required** — "Made with GameWorldshaper" and "Engine by orgolis" in a
  splash, credits or About screen of any publicly distributed product.
- **3% royalty** on gross revenue **above EUR 250,000 lifetime, per product**. The
  first €250,000 is always free and is never clawed back; non-commercial use always is.
- **Contributors keep every right everyone else has** — contributing costs you nothing
  and does not narrow what you may build, publish or sell (licence section 10).
- You may not sell the Engine itself, or a fork of it, as an engine or tool.

Third-party components keep their own licences —
see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), which must be distributed with
the Engine or with anything embedding it. Nothing bundled is copyleft.

Licensing questions and royalty waivers: orgolis123@gmail.com
