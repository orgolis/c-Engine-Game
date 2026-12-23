# Implementation plan

The open issues in the order to work through them, and below that how each one gets built.
[ENGINE_PLAN.md](ENGINE_PLAN.md) says what is missing.

It covers all 166 issues that were open on 2026-12-22 (v0.9.47). Nine more things turned up,
five while it was written and four while 1a was built. They are called **NEW-1** to
**NEW-9** here and have no issue. The last four stand in their block without a number, so
that the numbers of the others stay.

## The order

Work through it from top to bottom. Nothing in it needs something that comes later. Each
step has blocks with short names, such as 1a. S, M and L are the sizes from the issues: one
place in the code, one system, several systems or a new one. [SHP-3] and [UI-2] are in it
twice, because one part of them is needed early.

| Step | Numbers | What you have afterwards |
|---|---|---|
| [Step 1: Bugs and dead controls](#step-1-bugs-and-dead-controls) | 1–24 | Saving, copying, prefabs and **Stop** lose nothing any more. No control is left that does nothing. |
| [Step 2: Small and certain](#step-2-small-and-certain) | 25–44 | A crash costs a few minutes of work at most. Every change in the Inspector can be undone. The editor needs less time and memory. |
| [Step 3: What a game cannot do without](#step-3-what-a-game-cannot-do-without) | 45–55 | A game can have several levels, a gamepad, enemies that appear while playing, things that react to a hit, and a saved world. |
| [Step 4: Rendering speed](#step-4-rendering-speed) | 56–71 | The same picture from fewer pixels, many small lights, good shadows without ray tracing, less GPU memory, and no freeze while loading. |
| [Step 5: Finish what is half there](#step-5-finish-what-is-half-there) | 72–82 | Quests, shops, crafting, dialogue, cutscenes and joints come from files and nodes, without C++. |
| [Step 6: Recording and replaying a session](#step-6-recording-and-replaying-a-session) | 83–85 | A bug that happened once can be played again. |
| [Step 7: Trust in the editor](#step-7-trust-in-the-editor) | 86–99 | Several objects can be edited together, placed prefabs follow their file, and old projects open in newer versions. |
| [Step 8: Shipping](#step-8-shipping) | 100–110 | Translated menus, a first hour that works, Linux with everything Windows has, small updates, Steam. |
| [Step 9: A bigger, living world](#step-9-a-bigger-living-world) | 111–126 | Worlds larger than the memory, with day, night and weather, and many more objects and characters. |
| [By kind of game](#by-kind-of-game) | 127–158 | What only one kind of game needs. |
| [Step 10: Later](#step-10-later) | 159–169 | 2D, split screen, XR, other systems, modules and mods. |

Steps 1 to 5 are firm. Look at the later ones again when you get there.

### Step 1: Bugs and dead controls

**1a · Nothing you made gets lost**

- [x] **1** · NEW-1 · Saving one scene changes the terrain of another (S)
- [x] **2** · [BUG-14] · Saving reports success when a file could not be written (S)
- [x] **3** · [BUG-12] · Stop does not bring back what was destroyed (S)
- [x] **4** · [BUG-13] · The gameplay rules run while editing (S)
- [x] NEW-6 · New, Open and closing the editor throw unsaved work away (S)

**1b · A scene file you can rely on**

- [ ] NEW-7 · A project in a folder with an umlaut does not open (S)
- [ ] NEW-8 · A scene renamed or copied in the asset browser loses its other files (S)
- [ ] **5** · NEW-3 · Saved numbers keep six digits (S)
- [ ] **6** · NEW-4 · A permanent ID for every object, a version in every scene (M)
- [ ] **7** · [BUG-16] · Switching a parent off and on switches on all its children (M)
- [ ] **8** · [BUG-15] · World Streaming changes the scene that is being edited (M)
- [ ] **9** · [BUG-17] · `gws run` and `gws project` do not fit a scene's gameplay file (S)

**1c · Copies, prefabs, redo**

- [ ] **10** · NEW-5 · `main.cpp` in pieces, shared code compiled once (M)
- [ ] **11** · [BUG-18] · Redoing a created object loses what was done to it (S)
- [ ] **12** · [BUG-2] · Duplicate makes an empty object (S)
- [ ] **13** · NEW-2 · A prefab keeps only half of an object (S)

**1d · Things that come out wrong**

- [ ] **14** · [SHP-3] · Licences, part one: the seven missing texts (S)
- [ ] **15** · [BUG-1] · A light loses its colour on loading (S)
- [ ] **16** · [BUG-9] · A collider set to Trigger is solid (S)
- [ ] **17** · [PHY-7] · Friction and bounce per collider (S)
- [ ] **18** · [BUG-10] · FBX and USD files stay a cube (S)
- [ ] **19** · [BUG-19] · Mortal, Building and Perks have no fields (S)
- [ ] NEW-9 · Animations and particles go on in Pause (S)

**1e · Dead controls and crashes**

- [ ] **20** · [BUG-3] · Settings in the Inspector that nothing reads (S)
- [ ] **21** · [BUG-4] · An empty window opens by default, the VFX Stack is missing in the menu (S)
- [ ] **22** · [BUG-5] · Play crashes on a CPU without AVX2 (S)
- [ ] **23** · [BUG-6] · A crash in v0.8.2 that was never explained (S)
- [ ] **24** · [BUG-7] · `skinning_check` crashed at exit twice in about 90 runs (M)

### Step 2: Small and certain

**2a · Safe while you edit**

- [ ] **25** · [EDI-1] · Copy, paste and duplicate by keyboard (S)
- [ ] **26** · [EDI-2] · Autosave, recovery after a crash, a safe start (M)
- [ ] **27** · [EDI-10] · Undo for changes in the Inspector (M)

**2b · Speed and memory, each in one place**

- [ ] **28** · [FND-4] · A list of scripted entities (S)
- [ ] **29** · [FND-3] · One "nothing changed" test (S)
- [ ] **30** · [FND-1] · A smaller frame allocator (S)
- [ ] **31** · [FND-2] · A slower editor while nobody looks (S)
- [ ] **32** · [REN-8] · Use the pipeline cache (S)
- [ ] **33** · [AI-1] · The navmesh in the background (M)
- [ ] **34** · [AUD-1] · Stream long files (S)

**2c · Tidying up**

- [ ] **35** · [FND-8] · Remove code nothing uses (M)
- [ ] **36** · [FND-10] · One place for each shader (S)
- [ ] **37** · [SHP-9] · Choose one name for the engine (S)
- [ ] **38** · [EDI-6] · Retire the old Logic Graph panel (S)
- [ ] **39** · [LOG-5] · Nodes for what scripts can already do (S)
- [ ] **40** · [EDI-5] · Material graph preview on one object (S)
- [ ] **41** · [GAM-11] · Abilities with charges (S)
- [ ] **42** · [REN-24] · Fade between levels of detail (S)

**2d · Pictures that are checked without a person**

- [ ] **43** · [DBG-3] · `gws screenshot` (S)
- [ ] **44** · [DBG-2] · The checks that need a GPU, in CI (M)

### Step 3: What a game cannot do without

**3a · See and test what the game does**

- [ ] **45** · [DBG-9] · Colliders, triggers, light range, navmesh, senses and fog in the viewport (M)
- [ ] **46** · [DBG-4] · Tests that play the game (M)

**3b · Levels, spawning, saving, gamepad**

- [ ] **47** · [GAM-2] · More than one scene in a game (M)
- [ ] **48** · [GAM-3] · Place a prefab while playing (S)
- [ ] **49** · [GAM-6] · Save the world, not only the player (M)
- [ ] **50** · [UI-1] · Gamepad (M)

**3c · Contacts, doors, hits**

- [ ] **51** · [PHY-1] · Contact events (M)
- [ ] **52** · [LOG-1] · Nodes for component properties and for contacts (M)
- [ ] **53** · [GAM-12] · Doors, lifts and levers as components (S)
- [ ] **54** · [ANI-7] · Feet stay on moving platforms (S)
- [ ] **55** · [PHY-6] · Hits per body part (M)

### Step 4: Rendering speed

**4a · Every release is measured**

- [ ] **56** · [DBG-6] · Compare each release's captures with the last (S)
- [ ] **57** · [DBG-7] · Budgets that fail the build (M)

**4b · Fewer pixels, the same picture**

- [ ] **58** · [REN-6] · Reversed depth (M)
- [ ] **59** · [REN-1] · Motion vectors and a jittered projection (M)
- [ ] **60** · [DBG-8] · The delay from input to picture (S)
- [ ] **61** · [REN-2] · Upscaling, then frame generation (L)
- [ ] **62** · [REN-3] · Dynamic resolution (M)

**4c · Light and shadow**

- [ ] **63** · [REN-4] · A light list per cluster (M)
- [ ] **64** · [REN-5] · Better shadow maps (M)
- [ ] **65** · [REN-21] · Shadow rays spread over several frames (M)
- [ ] **66** · [REN-22] · Cheaper water and caustics (M)

**4d · Memory and loading**

- [ ] **67** · [REN-9] · GPU memory through one allocator (M)
- [ ] **68** · [REN-7] · Smaller render targets (M)
- [ ] **69** · [REN-10] · Share memory between render targets (M)
- [ ] **70** · [REN-11] · Smaller geometry (M)
- [ ] **71** · [FND-6] · Load without a freeze (M)

### Step 5: Finish what is half there

**5a · What the rest builds on**

- [ ] **72** · [UI-2] · Translation, part one: a table for texts (M)
- [ ] **73** · [UI-4] · Rich text, tables, long lists (M)
- [ ] **74** · [REN-19] · Save the look with the scene (S)

**5b · Rules a project can use**

- [ ] **75** · [GAM-1] · Quests, crafting, shops, building, vehicles, factions, parties (L)
- [ ] **76** · [GAM-4] · Dialogue (M)
- [ ] **77** · [GAM-7] · Screens and HUD parts (M)
- [ ] **78** · [AI-3] · Behaviour trees for a project (M)
- [ ] **79** · [AI-2] · A navmesh that changes (M)

**5c · Cameras, cutscenes, joints**

- [ ] **80** · [GAM-8] · More cameras (M)
- [ ] **81** · [GAM-5] · Cutscenes in a game (M)
- [ ] **82** · [PHY-2] · Joints as components (M)

### Step 6: Recording and replaying a session

**6a · Record and replay**

- [ ] **83** · [BUG-8] · The same run gives slightly different pictures (M)
- [ ] **84** · [DBG-1] · Record a session and replay it (L)
- [ ] **85** · [REN-18] · Depth of field, motion blur, HDR displays, a photo mode (M)

### Step 7: Trust in the editor

**7a · Scenes and prefabs**

- [ ] **86** · [EDI-8] · Select several objects, and find one by name (M)
- [ ] **87** · [EDI-3] · Placed prefabs follow their file (L)
- [ ] **88** · [EDI-4] · "Why can I not see this?" (M)
- [ ] **89** · [SHP-5] · Git in the editor (M)

**7b · Projects and assets**

- [ ] **90** · [AST-1] · Find broken references (M)
- [ ] **91** · [AST-2] · Open a project of an older version and upgrade it (M)
- [ ] **92** · [AST-5] · Blender and Substance round trip (M)
- [ ] **93** · [AST-6] · Where each asset came from, and its licence (M)
- [ ] **94** · [AST-4] · One cook cache for several machines (M)
- [ ] **95** · [AST-3] · BC6H for HDR textures (S)

**7c · Tools inside the editor**

- [ ] **96** · [EDI-9] · Extensions that add panels and more (M)
- [ ] **97** · [UI-6] · A designer for `.ui` files (M)
- [ ] **98** · [LOG-3] · Better tools for finding mistakes in a graph (M)
- [ ] **99** · [LOG-2] · Macros, interfaces, maps and sets, struct defaults (M)

### Step 8: Shipping

**8a · Text and people**

- [ ] **100** · [UI-2] · Translation, the rest (M)
- [ ] **101** · [UI-3] · Accessibility (S)
- [ ] **102** · [DOC-1] · Pages for features that have none (S)
- [ ] **103** · [DOC-2] · A first hour with the engine (M)

**8b · Out of the house**

- [ ] **104** · [SHP-3] · Licences, the rest (S)
- [ ] **105** · [PLT-1] · The rest of Linux (M)
- [ ] **106** · [SHP-2] · Small updates for a shipped game (M)
- [ ] **107** · [SHP-1] · Steam (M)
- [ ] **108** · [SHP-6] · Crash reports from players (M)
- [ ] **109** · [SHP-7] · Numbers from players, values, accounts (M)
- [ ] **110** · [DBG-5] · Measure a running game from another machine (M)

### Step 9: A bigger, living world

**9a · The world in parts**

- [ ] **111** · [WLD-1] · Load the world's cells in the background (M)
- [ ] **112** · [WLD-6] · Water for larger worlds (M)
- [ ] **113** · [WLD-3] · Several terrains as one large world (L)
- [ ] **114** · [WLD-2] · Merged far geometry (L)

**9b · Time, weather, plants, sound**

- [ ] **115** · [WLD-4] · Day and night (M)
- [ ] **116** · [WLD-5] · Weather (M)
- [ ] **117** · [WLD-7] · Foliage: what is left (M)
- [ ] **118** · [WLD-8] · Sound of a place (S)

**9c · Very many objects**

- [ ] **119** · [EDI-7] · 100,000 objects in a scene (M)
- [ ] **120** · [REN-13] · Bindless textures (M)
- [ ] **121** · [REN-12] · Cull ordinary meshes on the GPU, then mesh shaders (L)
- [ ] **122** · [ANI-8] · Many characters of one model together (M)
- [ ] **123** · [AI-4] · Crowds (M)
- [ ] **124** · [REN-14] · Stream textures (L)
- [ ] **125** · [REN-23] · Ray tracing uses the level that is drawn (M)
- [ ] **126** · [FND-5] · The ECS owns the data (L)

### By kind of game

Each group matters for one kind of game. **The group you choose moves up to right after step
5.** Only G7 has to wait for step 9. The table in [SHA-4] says what else such a game needs.

**G1 · Melee action, survival horror**

- [ ] **127** · [AI-5] · Cover, squads, boss phases and more (M)
- [ ] **128** · [GAM-10] · Two weapons, jump attacks, first person (M)
- [ ] **129** · [ANI-1] · Additive layers and montage sections (M)
- [ ] **130** · [ANI-2] · Powered ragdolls (M)
- [ ] **131** · [AUD-2] · Reverb zones and effects on a bus (M)
- [ ] **132** · [REN-16] · Decals (M)
- [ ] **133** · [GAM-13] · Fast travel, codex, difficulty and more (S)

**G2 · Shooters, alone or in a group**

- [ ] **134** · [GAM-9] · Less damage at a distance, mods that show (S)
- [ ] **135** · [NET-1] · The server checks movement (M)
- [ ] **136** · [NET-2] · Lag compensation (M)
- [ ] **137** · [NET-3] · Melee moves and knockdowns in a session (M)
- [ ] **138** · [NET-5] · Saving in a session, a new host, matchmaking (M)
- [ ] **139** · [VFX-2] · Meshes as particles (M)

**G3 · Open-world role-playing games**

- [ ] **140** · [PHY-3] · Real vehicles (L)
- [ ] **141** · [ANI-6] · More than one material per rigged model (M)
- [ ] **142** · [ANI-5] · Compress and stream clips (M)
- [ ] **143** · [ANI-4] · Blend shapes (M)
- [ ] **144** · [ANI-3] · Motion matching (L)
- [ ] **145** · [VFX-1] · Particles on the GPU (M)
- [ ] **146** · [VFX-3] · Inputs from events and data (M)

**G4 · Looks**

- [ ] **147** · [REN-15] · More kinds of surface (M)
- [ ] **148** · [REN-17] · Reflection and light probes (M)
- [ ] **149** · [REN-20] · Drawn styles (M)

**G5 · Things that bend and break**

- [ ] **150** · [PHY-4] · Cloth, ropes, soft bodies (L)
- [ ] **151** · [PHY-5] · Destruction (L)

**G6 · Co-op horror, racing**

- [ ] **152** · [AUD-4] · Voice chat (M)
- [ ] **153** · [AUD-3] · Headphone sound (M)
- [ ] **154** · [AUD-5] · Sound made at run time (M)
- [ ] **155** · [GAM-14] · Depth in single genres (M)

**G7 · Large online worlds**

- [ ] **156** · [NET-4] · Send only what changed (M)
- [ ] **157** · [NET-6] · Zones on several servers (L)
- [ ] **158** · [LOG-4] · Nodes for online games (M)

### Step 10: Later

**10a · Other kinds of game**

- [ ] **159** · [SHA-1] · 2D (L)
- [ ] **160** · [SHA-2] · Split screen (L)
- [ ] **161** · [SHA-3] · Strategy games in lockstep (M)
- [ ] **162** · [SHA-4] · Templates and small finished games (M)

**10b · Other machines**

- [ ] **163** · [PLT-2] · A platform layer (M)
- [ ] **164** · [PLT-4] · XR, then mobile (L)
- [ ] **165** · [PLT-6] · macOS (L)
- [ ] **166** · [PLT-3] · Web (L)

**10c · Modules, mods, our own UI drawing**

- [ ] **167** · [SHP-4] · A module format (M)
- [ ] **168** · [SHP-8] · Mods (L)
- [ ] **169** · [UI-5] · The game UI without ImGui (M)

### Not in the order

These four wait for a reason, which is
[at the end of this page](#only-if-something-needs-it): [FND-9], [FND-7], [AI-6], [PLT-5].

## Decisions

These six are open. Each has a recommendation, and only the first two matter now.

1. **Game basics (step 3) before rendering speed (step 4)?** Yes. On GitHub it is the other
   way round. 16 later issues wait for something in step 3, and 3 for the rendering work in
   step 4. Neither step needs the other, so they can be swapped at any time. The editor and
   shipping also come before the bigger world now: every project needs them, and only some
   need a bigger world.
2. **Bring GitHub in line with this page?** Yes. The
   [table below](#what-would-change-on-github) shows what that means. Nothing has been
   changed there so far.
3. **Which kind of game comes first?** The group you choose moves up to right after step 5,
   so the answer can wait until then. Melee action and survival horror (G1) need the least
   on top of what is there.
4. **A version for the web ([PLT-3])?** Leave it last. It needs a second renderer, for
   WebGPU, and the engine plan [decided against](ENGINE_PLAN.md#decided-against) a second
   graphics API.
5. **One name for the engine ([SHP-9])?** WorldShaper, because the Hub and the samples have
   it already. Every new page and release makes the change more work, so it is in step 2.
6. **Use AMD's finished files for upscaling ([REN-2])?** Yes, as one option on Windows. They
   cannot be built from source, so a filter that can be, and that also runs on Linux, comes
   with them.

## What would change on GitHub

| What | There today | Here |
|---|---|---|
| Five milestones get a new number | 03 Rendering speed, 04 What a game cannot do without, 07 A bigger, living world, 08 Trust in the editor, 09 Shipping | 04, 03, 09, 07, 08 |
| [EDI-2], [EDI-10] | Trust in the editor | step 2. They protect the work of every day, and step 1 builds what they need |
| [BUG-8] | Bugs and dead controls | step 6. The pictures only differ while the GPU is the limit, and replaying a session is the first thing that suffers from it |
| [SHP-3], [UI-2] | Shipping | part one in step 1 and in step 5, the rest stays |
| NEW-2 to NEW-5, NEW-7 to NEW-9 | no issue | seven new issues, all in step 1 |
| 97 issues | no milestone | 61 in a step, 32 under a kind of game, 4 not in the order |
| [BUG-2], [AUD-1], [EDI-6] | size S | size M. They need more than one place: an object as text, a thread that decodes, a converter for old files |

The other 64 issues with a milestone stay in it.

## Two people at the same time

After step 2, steps 3 and 4 can run side by side. Step 5 needs step 3. Until then, these
four areas share few files:

| Area | Where | In this order |
|---|---|---|
| Editor and scene files | `scene_serializer.cpp`, `editor_scene.cpp`, `ecs_bridge.cpp`, hierarchy, Inspector | 1a, 1b, 1c, 2a |
| Renderer | `engine/renderer/gpu/vulkan/`, the shaders in `tools/` | [REN-8], [FND-10], then step 4 |
| Play | `engine/core/ecs/`, `engine/core/physics/`, `play_loop.h`, script functions, `.ui` files | [FND-4], [AI-1], [AUD-1], then step 3 |
| Tools and docs | `tools/gws/`, `.github/`, `docs/` | [SHP-3] part one, 2d, [DOC-1] |

## When an issue is done

- A check fails without the change and passes with it.
- Rendering: the picture is the same (`GWS_FIXED_DT`, `--screenshot`), or the difference is
  what the issue asks for. Compare GPU times only within one session.
- Work that is done in every frame has been measured with 20,000 objects
  (`--stress-entities 20000`).
- New gameplay code takes its time and its random numbers from the simulation step. [DBG-1]
  needs that, and every exception makes it larger.
- Scenes, prefabs and saved games of the last release still open.
- A part of `main.cpp` that has to change moves to a file of its own first.
- Its page under [systems/](systems/) is right, and the commit closes the issue.
- Its line in the order is ticked. Its entry below and its row in ENGINE_PLAN.md are gone.

## How each one gets built

The number is the one from the order, and the ID links to the issue. *Proof* is the test
that shows it works. *After* names what has to be there first.

The entries of steps 1 to 4 name functions and files that were looked up in the code of
v0.9.47, apart from [DBG-6], [DBG-7] and [FND-6]. The later ones are rougher, because the
steps before them will change that code. NEW-3, NEW-7 and the changing numbers of NEW-4 were
tried out. NEW-2 and the lost `.seq` tracks were read in the code. NEW-5 comes from a build
log.

### Built once, used many times

Some issues build a piece that others wait for. Build it so that all of them can use it.

| Piece | Built with | Others that need it | Easier with it |
|---|---|---|---|
| Numbers that read back exactly | NEW-3 | NEW-4, [BUG-2] | [EDI-10] |
| A permanent ID for every object, a version in every scene | NEW-4 | [BUG-16], [BUG-17], [GAM-6], [GAM-5], [PHY-2], [EDI-3], [SHP-5], [AST-2] | |
| An object as text in memory | [BUG-2] | NEW-2, [EDI-1], [EDI-10] | [EDI-3], [GAM-6], [SHP-5], [WLD-1] |
| One function that saves all files of a scene | [BUG-14], done | [EDI-2] | NEW-8 |
| Pictures without a person | [DBG-3], [DBG-2] | [REN-6], [DBG-6], [DBG-7] | all of step 4, [DBG-9] |
| One place for the camera's matrices | [REN-6] | [REN-1], [SHA-2] | [PLT-4] |
| Motion vectors | [REN-1] | [REN-2], [REN-21], [REN-18] | |
| Contact events | [PHY-1] | [LOG-1], [PHY-5] | |
| Lines in the 3D view | [DBG-9] | [PHY-6] | [PHY-2], [GAM-8], [EDI-4] |
| Placing a prefab, opening a scene | [GAM-3], [GAM-2] | [GAM-6], [GAM-1], [DOC-2], [GAM-13] | |
| A scrolling list in `.ui` | [UI-4] | [GAM-1], [GAM-4] | |
| Loading in the background | [FND-6] | [AST-4], [WLD-1] | |
| Textures by number | [REN-13] | [REN-12], [ANI-8], [REN-14] | [REN-15] |

### 1. Bugs and dead controls

Block 1b makes the scene file reliable: undo, prefabs and saved games build on it.

#### 1b. A scene file you can rely on

- **NEW-7** (S) **A project in a folder with an umlaut does not open.** The editor ends at
  the start. Windows hands paths over in the code page of its language, and the file
  functions expect UTF-8. A manifest in every program makes Windows use UTF-8 for it.
  *Proof:* a project in a folder `Übung ä` opens, saves, plays and exports, and the exported
  game starts from such a folder.
- **NEW-8** (S) **A scene renamed or copied in the asset browser loses its other files.**
  `asset_file_ops.h` moves the one file it is given. The gameplay components and the logic
  graph stay behind under the old name, and the scene opens without them. In another folder
  the ground is missing too. Rename, duplicate, cut and paste take all files of a scene
  along, and the scene names them by their new names. A ground file that another scene in
  the folder names is copied, not moved. The scene that is open goes on under its new name.
  *Proof:* `assetops_check` renames, copies and moves a scene, and it loads with everything.
- **5 · NEW-3** (S) **Saved numbers keep six digits.** An object 12 km from the origin comes
  back 22 mm off, one at 1.2 km 2 mm. Write each number with the fewest digits that read
  back exactly (`std::to_chars`). It has to come before copying and undo, which write
  objects as text too. *Proof:* saving and loading gives the same bits.
- **6 · NEW-4** (M) **A permanent ID for every object, a version in every scene.** `Entity`
  numbers objects from 1 in each run, and a load numbers them anew. So every save changes
  every `ID=` line, and the tracks of a `.seq` file point to nothing, or to another object,
  once the scene has been opened again. Give each object a second number that is saved and
  never changes: 64 random bits. A counter would give a deleted object's number to a new
  one, and two people would give the same number to different objects. Copies and placed
  prefabs get new numbers, and links between the copied objects follow. The gameplay file
  names its objects by this number; old files, which go by position, still load. The scene
  file changes with this, so it gets a version line here. **No release between this and
  [BUG-16].** From then on, lines the editor does not know are kept: loading drops them
  today, and an older editor that saves a newer scene deletes them. *Proof:* loading and
  saving leaves the file as it was, a sequence still moves its object after a reload, and
  the scenes of v0.9.47 load. *After* NEW-3.
- **7 · [BUG-16]** (M) **Switching a parent off and on switches on all its children.**
  `SetActive` changes the object's own state only. The children keep theirs, and their
  components still hear `OnEnable` and `OnDisable`. `IsActiveInHierarchy` asks the parents
  already. Let it keep the answer until `hierarchy_generation` changes, and let `SetActive`
  raise that counter. About 15 places ask `IsActive` today and have to ask that one instead:
  play loop, agents, navmesh, sound, particles, abilities, online play. Old scenes store
  every child of a switched-off object as off. So in a file without a version line, these
  children load as on, as the old editor would have switched them. That only works when the
  version line and this fix come out in the same release. *Proof:* a child that was off
  stays off, an old scene switches on as before, and the frame time with 20,000 objects does
  not change. *After* NEW-4.
- **8 · [BUG-15]** (M) **World Streaming changes the scene that is being edited.** Give
  streaming a state of its own that `IsActiveInHierarchy` takes into account and that is
  never saved. Saving also takes the moved origin back out of the positions. *Proof:* with
  streaming on, far from the origin, a save gives the same file as without it. *After*
  [BUG-16].
- **9 · [BUG-17]** (S) **`gws run` and `gws project` do not fit a scene's gameplay file.**
  Let the headless run look for `main.scene.gameplay`, the name the editor writes. In a
  scene's file, `gws project` finds an object by its permanent ID and adds no Save Id.
  *Proof:* `gws project set` changes one value in the file and nothing else. *After* NEW-4.

#### 1c. Copies, prefabs, redo

- **10 · NEW-5** (M) **`main.cpp` in pieces, shared code compiled once.** `EditorState`
  moves to a header, `ShowInspector` (3,287 lines) and `ShowSceneHierarchy` (725) to files
  of their own, and nothing else changes. Later work takes its part of the file out the same
  way. Also: `ecs_bridge.cpp` is compiled 11 times in a full build, 2,200 of 15,200 seconds
  of CPU time. Make it a library that the checks link. *Proof:* the same picture and all
  checks, and the build times before and after.
- **11 · [BUG-18]** (S) **Redoing a created object loses what was done to it.** One helper
  for the 14 copies of the same code under **+ Add Entity**. It keeps the created object, as
  deleting does, and redo puts the same one back. *Proof:* create, add a component, undo
  twice, redo twice.
- **12 · [BUG-2]** (S) **Duplicate makes an empty object.** First the piece that copying,
  undo and prefabs share: an object as text in memory. `write_entity_block` writes to any
  stream, and the gameplay components come from the ECS bridge through a hook, because
  `sceneio_check`, `prefab_check` and `worldgen` use the serializer without the bridge. Then
  **Duplicate**, **Copy** and the level tools' `clone_entity` make a copy with everything
  below it. A terrain's ground does not go into the text: a duplicate copies it in memory,
  never by the name of its file. `clone_entity` also loses a box collider's size today.
  *Proof:* every kind of component survives a duplicate, and sculpting the copy of a terrain
  leaves the first one alone. *After* NEW-3.
- **13 · NEW-2** (S) **A prefab keeps only half of an object.** Dragging an object into the
  asset browser saves its meshes, colliders and lights, and no gameplay components: an enemy
  comes back without Health or a weapon. **Save as Prefab** in the Inspector saves only
  those components, under the same file ending. Write both into one file, and read all three
  kinds. *Proof:* an enemy that was made a prefab and placed again fights as before. *After*
  [BUG-2].

#### 1d. Things that come out wrong

- **14 · [SHP-3]** (S) **Licences, part one: the seven missing texts.** Ship the licence
  texts of stb, VMA, glad, meshoptimizer, pocketpy, tinygltf and glslang with every release.
  Most of these licences ask for it, and the releases are public already. *Proof:* a check
  compares the shipped texts with `third_party/`.
- **15 · [BUG-1]** (S) **A light loses its colour on loading.** In `construct_entity`, set
  the temperature first and the colour after it. *Proof:* a red lamp in `sceneio_check`.
- **16 · [BUG-9]** (S) **A collider set to Trigger is solid.** `BodyDesc` gets a `sensor`
  flag, which Jolt knows as `mIsSensor`. Correct the tooltip. *Proof:* a box falls through a
  trigger, and the player walks through it.
- **17 · [PHY-7]** (S) **Friction and bounce per collider.** `BodyDesc` has both already.
  Missing are two fields on the collider component, in the Inspector and in the scene file.
  In the same places as [BUG-9], so do them together. *Proof:* a box slides on ice and stops
  on rubber. *After* [BUG-9].
- **18 · [BUG-10]** (S) **FBX and USD files stay a cube.** Call `import_fbx` and
  `import_usd` in the editor's mesh loader, as `tools/assetcook` does. If the USD library
  makes the editor much larger, connect FBX only and stop listing USD files as meshes.
  *Proof:* one file of each kind shows its shape.
- **19 · [BUG-19]** (S) **Mortal, Building and Perks have no fields.** Add the fields for
  **Mortal** and **Perks** in `component_inspector.cpp`. Take **Building** off the list,
  because the game sets it. *Proof:* `componentinspector_check` finds no component on the
  list without fields.
- **NEW-9** (S) **Animations and particles go on in Pause.** Both get the time of the frame
  in `main.cpp`; in Pause they have to get none. While editing they keep running, as a
  preview. *Proof:* two pictures taken in Pause, a second apart, are the same.

#### 1e. Dead controls and crashes

- **20 · [BUG-3]** (S) **Settings in the Inspector that nothing reads.** Take them out: the
  **Physics** section, the light's shadow details, the collider's layer, mask and plane
  normal, the camera's clear colour, **Wireframe Mode**. The scene file keeps their values.
  [REN-5] brings back the shadow settings that then do something. *Proof:* every control
  that is left changes the picture or the game.
- **21 · [BUG-4]** (S) **An empty window opens by default, the VFX Stack is missing in the
  menu.** **Debug Systems** goes until it has something to show. **VFX Stack** gets its line
  in the **View** menu. *Proof:* by eye.
- **22 · [BUG-5]** (S) **Play crashes on a CPU without AVX2.** Switch off Jolt's options for
  newer CPUs in `CMakeLists.txt` (`USE_AVX2`, `USE_AVX`, `USE_FMADD`, `USE_F16C`,
  `USE_LZCNT`, `USE_TZCNT`). The results of the physics stay the same, because its
  cross-platform mode is on. Measure its speed before and after. If it loses much, check the
  CPU at the start instead and say what is missing. *Proof:* no such instruction is left in
  the library, and the times are written down.
- **23 · [BUG-6]** (S) **A crash in v0.8.2 that was never explained.** Look up its four
  addresses with the symbols of v0.8.2. First suspect: a script was unloaded while a worker
  still ran its code. If the addresses name nothing useful, close it and wait for the next
  report. *Proof:* a named cause, or a closed issue.
- **24 · [BUG-7]** (M) **`skinning_check` crashed at exit twice in about 90 runs.** Run it
  in a loop with the crash reports on until it happens. The report names the thread. First
  suspect: the device is closed before the workers are done. *Proof:* 500 runs without a
  crash.

### 2. Small and certain

2a protects the work of every day. 2b and 2c are small, and it hardly matters which one
comes first. 2d has to be there before steps 3 and 4.

#### 2a. Safe while you edit

- **25 · [EDI-1]** (S) **Copy, paste and duplicate by keyboard.** Ctrl+C, X, V and D call
  what [BUG-2] built. The text goes to the system's clipboard, so copying works between two
  open editors as well. *Proof:* a scripted run copies an object with children and pastes it
  twice. *After* [BUG-2].
- **26 · [EDI-2]** (M) **Autosave, recovery after a crash, a safe start.** Every few
  minutes, if something has changed and Play is not running, save into `.autosave/` in the
  project. A clean exit deletes it, and one that is left over is offered at the next start.
  The export leaves the folder out (`default_excludes`). The safe start loads no scripts and
  no editor extensions; the editor offers it after a crash during loading. *Proof:* a
  scripted run kills the editor and gets the work back.
- **27 · [EDI-10]** (M) **Undo for changes in the Inspector.** One undo step is the object's
  text before and after the change; `edit_coalescer.h` already makes one step of a drag.
  What is new: writing a text onto an object that exists. It keeps its ID, and components
  that are not in the text are removed. That covers all fields, added components, **Create
  Child**, the level tools and placed prefabs. Terrain keeps its own undo. *Proof:* change
  every kind of component, undo, redo, and compare the texts. *After* [BUG-2], NEW-5.

#### 2b. Speed and memory, each in one place

- **28 · [FND-4]** (S) **A list of scripted entities.** The scene has it already:
  `EntitiesWithAny<ScriptComponent>()`. Copy that short list in `ScriptSystem::update`, not
  the list of all objects. *Proof:* Play with 20,000 objects: 2 ms a frame less.
- **29 · [FND-3]** (S) **One "nothing changed" test.** The counters exist: the version of
  the scene's list, `component_set_generation`, `hierarchy_generation`, the change stamp of
  the transforms. A pass that has already seen these numbers returns at once. *Proof:*
  20,000 objects at rest: 2 ms a frame less. A moved object still arrives everywhere.
- **30 · [FND-1]** (S) **A smaller frame allocator.** Reserve what was measured as the peak
  and add a block when it is not enough. Log the peak. *Proof:* 190 MB less memory after the
  start, and the same frame time.
- **31 · [FND-2]** (S) **A slower editor while nobody looks.** About 10 frames a second
  while another window is in front, 30 when nothing is touched. Full speed in Play, while a
  mouse button or key is down, during a task, and in every measured run (`--frames`,
  `GWS_FIXED_DT`, a recording). *Proof:* CPU and GPU load of an idle editor, before and
  after.
- **32 · [REN-8]** (S) **Use the pipeline cache.** Pass `get_pipeline_cache()` in the 57
  calls that pass `VK_NULL_HANDLE`. *Proof:* a first start with the driver's own cache
  emptied: about 2 s faster.
- **33 · [AI-1]** (M) **The navmesh in the background.** The task **Preparing Play** already
  builds the colliders once the scene has stood still. It builds the navmesh as well, from a
  copy of the heights and walls, and keeps it until one of them changes. *Proof:* Play
  starts at once on the test game's terrain, and agents take the same paths.
- **34 · [AUD-1]** (S) **Stream long files.** A file longer than about ten seconds keeps its
  decoder open. A background thread decodes one second ahead, and the mixer reads from
  there. Short sounds stay in memory. *Proof:* four minutes of music take under 1 MB and not
  85, without a gap while a scene loads.

#### 2c. Tidying up

- **35 · [FND-8]** (M) **Remove code nothing uses.** Three commits: first the files that are
  not compiled, then the 41 that still are, then the headers that only three switched-off
  panels include, together with those panels. *Proof:* all programs build, all checks pass,
  and the build is shorter.
- **36 · [FND-10]** (S) **One place for each shader.** As the issue says: two files move to
  `tools/`, nine files and 17 texts go, and `gws shaders` uses `tools/`. *Proof:*
  `shadersource_check` fails when a shader has two sources.
- **37 · [SHP-9]** (S) **Choose one name for the engine.** See [decision 5](#decisions).
  Change it in the window, on the start page and in the docs. *Proof:* a search for the
  other names finds nothing in these places.
- **38 · [EDI-6]** (S) **Retire the old Logic Graph panel.** List its nodes next to those of
  `.lgraph`, add what is missing there, and convert old `.logic` files when a scene is
  opened. Then delete the panel and `gameplay_logic.h`. *Proof:* an old scene with a logic
  graph plays as before.
- **39 · [LOG-5]** (S) **Nodes for what scripts can already do.** 34 nodes in
  `script_host_logic.cpp`, each of which calls the function scripts call. Add a check that
  every script function has a node or a reason why not. *Proof:* that check.
- **40 · [EDI-5]** (S) **Material graph preview on one object.** Every draw has the switch
  already (`use_graph_material`). Set it for the selected object only, and pass the time on.
  *Proof:* a picture with two objects: one changes, one does not.
- **41 · [GAM-11]** (S) **Abilities with charges.** A use takes one charge, and the cooldown
  gives one back. `.items` gets a line `charges 3`, and the ability bar shows the number.
  *Proof:* `gameplay_check`.
- **42 · [REN-24]** (S) **Fade between levels of detail.** `gbuffer_scene.frag` can do it
  already, and only plants use it. Draw an ordinary mesh in both levels for a moment.
  *Proof:* a slow drive past a mesh shows no jump.

#### 2d. Pictures that are checked without a person

- **43 · [DBG-3]** (S) **`gws screenshot`.** Start the editor with `--project`, `--scene`,
  `--frames` and `--screenshot`. Such a run already opens outside the screen and ignores the
  mouse. Without a GPU it says so. *Proof:* a picture of the test game's start.
- **44 · [DBG-2]** (M) **The checks that need a GPU, in CI.** Use lavapipe in the Linux job,
  Mesa's Vulkan driver that runs on the CPU. It has ray queries as well. First the four
  checks, then three small scenes with a picture to compare with, then a run with validation
  on that has to print nothing. *Proof:* a change that breaks a shader on purpose turns CI
  red. *After* [DBG-3].

### 3. What a game cannot do without

Nobody can make a whole game without these, and step 5 builds on them.

#### 3a. See and test what the game does

- **45 · [DBG-9]** (M) **Colliders, triggers, light range, navmesh, senses and fog in the
  viewport.** One function that draws lines in the 3D view, with depth. Then each kind is a
  short piece of its own with a switch. Colliders and triggers first, because the next
  issues need to be seen. *Proof:* a picture with each one on.
- **46 · [DBG-4]** (M) **Tests that play the game.** A scenario can ask for a value, a flag
  or an event and fail. `gws run --headless` plays it in CI without a window. *Proof:* a
  scenario that opens a door fails when the door stays shut. *After* [BUG-17].

#### 3b. Levels, spawning, saving, gamepad

- **47 · [GAM-2]** (M) **More than one scene in a game.** Online play can change scenes
  already. Take that part out of `main()` as `change_scene`, and add: where the player
  appears, what comes along (inventory, health, flags), and a loading picture. Script
  function and node **Open Scene**. *Proof:* a small project with a start screen and two
  levels, also as an exported game.
- **48 · [GAM-3]** (S) **Place a prefab while playing.** Take `instantiate` out of
  `ability_objects.cpp` as one function: load, gameplay components, bodies, and gone after
  Stop. A script function, a node and the **Spawner** call it. The Spawner sends
  `spawn.request` today, and nothing listens. *Proof:* a spawner fills up to its number, and
  Stop removes all of them. *After* NEW-2.
- **49 · [GAM-6]** (M) **Save the world, not only the player.** A saved game keeps the
  difference to the scene file, per scene and by permanent ID: moved, switched off,
  destroyed, spawned (prefab and place). Scripts get `save` and `load` functions, and graphs
  keep their variables. Autosave uses a slot of its own. *Proof:* `gameplay_check` saves,
  changes everything, loads and compares. *After* NEW-4, [GAM-2], [GAM-3].
- **50 · [UI-1]** (M) **Gamepad.** The action map has one key per action. Add a second one
  for the pad, and axes for sticks and triggers. GLFW reads the pad. Its buttons go into
  `states` in the same place as the keys, so movement, weapons and scripts need no change.
  For menus, the UI canvas has `navigate` and `activate` already. Button names on screen
  follow the device used last. *Proof:* a scripted run plays the start of the test game with
  a pretended pad.

#### 3c. Contacts, doors, hits

- **51 · [PHY-1]** (M) **Contact events.** Jolt reports contacts from its worker threads.
  Collect them during the step, sort them afterwards so that every run is the same, and send
  events: begin and end, the other object, the point, how hard. Only objects that ask for
  them take part, so the others cost nothing. *Proof:* a falling crate reports one begin.
  1,000 crates cost the same as before when none of them asks.
- **52 · [LOG-1]** (M) **Nodes for component properties and for contacts.** **On Contact**,
  and one pair of nodes to get and set a property. It lists the fields that the reflection
  knows, so there is no node per field. *Proof:* a graph dims a lamp when a crate hits it.
  *After* [PHY-1].
- **53 · [GAM-12]** (S) **Doors, lifts and levers as components.** Each has two positions, a
  time, and what sets it off. It moves a kinematic body and sends an event when it arrives.
  *Proof:* a level with all three and no graph. *After* [BUG-9].
- **54 · [ANI-7]** (S) **Feet stay on moving platforms.** Hold the foot in the space of the
  body it stands on, not in the world's. *Proof:* a character on a rising lift. *After*
  [GAM-12].
- **55 · [PHY-6]** (M) **Hits per body part.** A list on the character: bone, size, damage.
  Set in the Inspector and drawn with [DBG-9]. A shot that hits the capsule then tests the
  parts. *Proof:* a hit on the head counts double. *After* [DBG-9].

### 4. Rendering speed

4a first, so that every release shows what this step gained.

#### 4a. Every release is measured

- **56 · [DBG-6]** (S) **Compare each release's captures with the last.** The release job
  records the standard scenes and runs `trace_check --compare` against the last release.
  *Proof:* a slowdown made on purpose shows up. *After* [DBG-2].
- **57 · [DBG-7]** (M) **Budgets that fail the build.** Publish the numbers with every build
  first: memory, draws, texture size, build size, build time. Then fail at four times the
  budget. *Proof:* each limit has been seen failing once. *After* [DBG-2].

#### 4b. Fewer pixels, the same picture

- **58 · [REN-6]** (M) **Reversed depth.** Eight places build the camera's matrices today.
  Make one function of them first, with a comparison picture. Then switch in one go: 13
  depth comparisons, 5 clears, the sky tests, the depth pyramid, the biases, and the 27
  shaders that work out a position from the depth. *Proof:* surfaces at 500 m stop
  flickering. Near ones look as before. *After* [DBG-3].
- **59 · [REN-1]** (M) **Motion vectors and a jittered projection.** A fifth target in the
  G-buffer. First the camera's motion, then the earlier matrix of every object, the earlier
  bones of characters, and the wind of the last frame for plants. Clouds, fog and ambient
  occlusion each keep a last camera matrix of their own and can then share one. The shift of
  the projection comes last and stays off until [REN-2]. *Proof:* the picture is identical,
  and a test view shows the vectors. *After* [REN-6].
- **60 · [DBG-8]** (S) **The delay from input to picture.** Mark a key press and follow it
  to the frame that shows it. Show the number in the performance window. *Proof:* the number
  rises when frames are queued on purpose.
- **61 · [REN-2]** (L) **Upscaling, then frame generation.** In five parts. (1) A test: load
  AMD's Vulkan files from our MinGW build on the RTX 3060.
  [FSR SDK 2.4](https://gpuopen.com/amd-fsr-sdk/) (October 2026) works with Vulkan and falls
  back to FSR 3.1.6 where FSR 4 cannot run. It comes as signed DLLs for Windows, and its
  page names neither NVIDIA nor Intel. (2) For Linux and everything else, build FSR 3.1 from
  AMD's [older SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v1.1.4)
  (MIT licence, with a Vulkan part). Write a filter of our own only if that fails. (3) Draw
  everything up to tone mapping small, and text and UI at full size. (4) DLSS and XeSS. (5)
  Frame generation, once [DBG-8] shows what it costs in delay. *Proof:* pictures at 67 %
  next to full size, still and in motion, and the GPU time of both. *After* [REN-1],
  [DBG-8].
- **62 · [REN-3]** (M) **Dynamic resolution.** Targets keep their full size, and the passes
  draw into a part of them. A controller reads the GPU time and changes the part in small
  steps. *Proof:* a heavy scene holds its frame rate without a visible jump. *After*
  [REN-2].

#### 4c. Light and shadow

- **63 · [REN-4]** (M) **A light list per cluster.** A compute pass sorts the lights into a
  grid of blocks over the view. One shared shader file gives a pixel its list.
  `lighting_pass.frag`, `transparent_pass.frag` and `froxel_scatter.comp` each go through
  all lights today. *Proof:* the same picture with 128 lights, and the time with 1,000 small
  ones.
- **64 · [REN-5]** (M) **Better shadow maps.** `VulkanShadowMap` can do several cascades and
  is started with one. (1) Three cascades, picked in one shared shader file. (2) The far
  ones are kept while nothing in them moves. (3) Point and spot shadows in one atlas for
  GPUs without ray tracing. *Proof:* with `GWS_FORCE_NO_RT`: sharp shadows near and far, and
  a lamp that casts one. *After* [BUG-3].
- **65 · [REN-21]** (M) **Shadow rays spread over several frames.** One ray per pixel and
  frame, gathered over the last frames along the motion vectors. Lighting is the largest
  pass: 1.6 of 5.1 ms on the RTX 3060. *Proof:* the time of the pass, and no trail behind
  moving objects. *After* [REN-1].
- **66 · [REN-22]** (M) **Cheaper water and caustics.** Measure again first. Then: caustics
  at half size and spread over frames, and their 257 MB only while water is in view.
  *Proof:* the time and memory under the sea, before and after.

#### 4d. Memory and loading

- **67 · [REN-9]** (M) **GPU memory through one allocator.** One helper for images and one
  for buffers, both on VMA. Replace the direct allocations, about 77, file by file. Then
  compact the ray-tracing meshes after building them. *Proof:* the same picture, and the
  memory in the tracking tool.
- **68 · [REN-7]** (M) **Smaller render targets.** After [REN-9] each format stands in one
  place. Change HDR colour, look for stripes in skies and fog, then the normals. *Proof:* 37
  MiB less, with pictures side by side. *After* [REN-9].
- **69 · [REN-10]** (M) **Share memory between render targets.** The render graph knows the
  first and last use of each target. Those that never overlap get the same memory. *Proof:*
  the memory before and after, and the same picture. *After* [REN-9].
- **70 · [REN-11]** (M) **Smaller geometry.** First one index buffer for all terrain chunks,
  the simple half (35 MiB). Then terrain vertices of 16 bytes (35 MiB), then 16-bit indices
  for small meshes. *Proof:* the same picture, and the memory after each part.
- **71 · [FND-6]** (M) **Load without a freeze.** (1) Read a scene and build its objects in
  the background, and add them in small portions. (2) Spread terrain and ray-tracing builds
  over several frames. (3) Cook an imported model once into the project's cache and read it
  from there, as `.pak` files are read already. *Proof:* no frame over 33 ms while the test
  game loads.

### 5. Finish what is half there

Most of the rules exist and have tests. What is missing is a way for a project to use them.

#### 5a. What the rest builds on

- **72 · [UI-2]** (M) **Translation, part one: a table for texts.** A table with an ID per
  line that `.ui`, `.items` and dialogue refer to. It comes this early so that the many new
  texts of this step are written there from the start. *Proof:* the test game's start screen
  reads its lines from the table.
- **73 · [UI-4]** (M) **Rich text, tables, long lists.** The scrolling list first: shops,
  crafting and the journal need it, and `.ui` has none. Then tables, then icons and colours
  inside a line. *Proof:* a list of 1,000 entries scrolls at full speed.
- **74 · [REN-19]** (S) **Save the look with the scene.** A block in the scene file next to
  the one for fog: colour effects, bloom, ambient light, softness of shadows, clouds. The
  exported game reads the same lines. *Proof:* an exported game looks like the editor.

#### 5b. Rules a project can use

- **75 · [GAM-1]** (L) **Quests, crafting, shops, building, vehicles, factions, parties.**
  Seven pieces of work, one after the other, in this order. Each brings the same four parts:
  a block in `.items`, nodes, script functions, and its own screen. The rules and their
  tests exist (`register_quest`, `craft`, `vendor_buy`, `place_building`). Building also
  needs a prefab placed while playing. *Proof:* for each one, a small scene in the test game
  that uses only files and nodes. *After* [UI-4], [GAM-3].
- **76 · [GAM-4]** (M) **Dialogue.** A text file with lines, choices, conditions (flags and
  items, and quests once [GAM-1] has them), events, and a sound file per line. The screen
  and a node to start it belong to it. *Proof:* a talk with a choice that depends on a flag.
  *After* [UI-4].
- **77 · [GAM-7]** (M) **Screens and HUD parts.** The shop, crafting and dialogue screens
  come with [GAM-1] and [GAM-4]. Left are the map and minimap with markers, damage numbers,
  notices, and comparing two items. *Proof:* each one in the test game. *After* [GAM-1],
  [GAM-4].
- **78 · [AI-3]** (M) **Behaviour trees for a project.** A text file per tree. Its leaves
  are what agents can do today (patrol, chase, search, attack, call a graph), its conditions
  are what they see and hear. The fixed behaviour of today becomes the first tree. *Proof:*
  the test game's enemies behave the same with that tree.
- **79 · [AI-2]** (M) **A navmesh that changes.** Cut the navmesh into tiles. When a door, a
  building or an obstacle moves, build the tiles it touches again in the background.
  *Proof:* an agent walks round a door that was just shut. *After* [AI-1], [GAM-12].

#### 5c. Cameras, cutscenes, joints

- **80 · [GAM-8]** (M) **More cameras.** An area that takes the camera over: fixed, from
  above, from the side, or on a rail along a spline. The rail first, because cutscenes use
  it. *Proof:* one room with each kind.
- **81 · [GAM-5]** (M) **Cutscenes in a game.** Play `.seq` files in Play, with new tracks
  for cameras, events and sound. A node and a script function start one, and a key skips it.
  *Proof:* a cutscene in an exported game, watched and skipped. *After* NEW-4, [GAM-8].
- **82 · [PHY-2]** (M) **Joints as components.** A **Joint** component: hinge, slider,
  spring or fixed; the other object by its permanent ID; limits, motor, the force that
  breaks it. Jolt has all four. *Proof:* a swinging door, a bridge that breaks. *After*
  NEW-4.

### 6. Recording and replaying a session

It gets harder with every system that behaves differently from run to run, so it comes
before the large steps.

#### 6a. Record and replay

- **83 · [BUG-8]** (M) **The same run gives slightly different pictures.** Two runs of a
  scene that keeps the GPU busy, with one suspect off at a time: the ray-tracing data, the
  read-back of the depth pyramid, the occlusion queries. *Proof:* ten runs, one picture.
- **84 · [DBG-1]** (L) **Record a session and replay it.** (1) 21 files read the clock or
  roll dice today. What gameplay uses has to take both from the simulation step instead. The
  dice of the perks also go on from one Play to the next. (2)
  The file: engine version, scene, a saved game as the start, then input and seeds per step,
  and a checksum of the world every second. (3) Replay, which stops at the first checksum
  that differs. (4) A saved state every few seconds, to jump back. (5) Crash reports and
  tests that use it. *Proof:* ten minutes of the test game end in the same checksum. *After*
  [BUG-8], [GAM-6].
- **85 · [REN-18]** (M) **Depth of field, motion blur, HDR displays, a photo mode.** Four
  separate things. The photo mode is nearly free after [DBG-1]: a paused replay with a free
  camera. Motion blur uses the motion vectors of [REN-1]. Depth of field can come at any
  time. HDR needs another window format and tone curve. *Proof:* a picture of each, and HDR
  by eye on a display that has it. *After* [DBG-1], [REN-1].

### 7. Trust in the editor

What daily work on a larger project needs. The three blocks do not depend on each other.

#### 7a. Scenes and prefabs

- **86 · [EDI-8]** (M) **Select several objects, and find one by name.** 66 places use
  `selected_entity_id`. Put a small selection class in their place that knows one main
  object and any number of others. Then selecting (Ctrl, Shift, a frame in the viewport),
  moving and deleting together. The search field above the hierarchy can come at any time.
  *Proof:* ten objects moved and deleted, each in one undo step. *After* NEW-5.
- **87 · [EDI-3]** (L) **Placed prefabs follow their file.** A copy stores the file, and the
  fields that differ, per object by permanent ID. The Inspector marks these fields, with
  **Reset** and **Apply to prefab**. When the file changes, open scenes follow. A prefab on
  its stage is drawn in the viewport. *Proof:* change the prefab: 20 copies follow and keep
  their own colours. *After* NEW-4, NEW-2, [EDI-10].
- **88 · [EDI-4]** (M) **"Why can I not see this?"** Go through the issue's list of reasons
  for the selected object, and give each one a button that fixes it. *Proof:* a scene with
  one object per reason.
- **89 · [SHP-5]** (M) **Git in the editor.** The difference of two scenes in words first:
  with permanent IDs the same object is recognised. Then the state of the files, committing,
  and locks. *Proof:* "2 objects added, 1 light changed" for a real commit. *After* NEW-4.

#### 7b. Projects and assets

- **90 · [AST-1]** (M) **Find broken references.** One function lists every path that a file
  mentions, for scenes, prefabs, materials, `.items`, `.ui`, `.lgraph` and `.seq`.
  `gws validate` and the export use it. It also lists data files that no scene uses any
  more. *Proof:* a project with one broken path of each kind.
- **91 · [AST-2]** (M) **Open a project of an older version and upgrade it.** NEW-4 gives
  scenes a version, and prefabs have one. The other files of a project get one where it is
  missing. Upgrading makes a copy of the project first, then changes the files step by step
  from version to version. *Proof:* projects of three old releases open and look the same.
  *After* NEW-4.
- **92 · [AST-5]** (M) **Blender and Substance round trip.** The asset watcher sees the
  changed file. The import keeps the materials that were assigned, by the name of the slot.
  *Proof:* save in Blender, see it in the editor.
- **93 · [AST-6]** (M) **Where each asset came from, and its licence.** Two fields per asset
  in the cook database, asked for at import. The export writes the credits and warns about
  gaps. *Proof:* the test game's credits.
- **94 · [AST-4]** (M) **One cook cache for several machines.** A folder or web address that
  is asked by content hash before cooking. *Proof:* a second machine cooks nothing. *After*
  [FND-6].
- **95 · [AST-3]** (S) **BC6H for HDR textures.** An encoder for BC6H next to the ones for
  BC1 to BC7. The Oodle part of the issue is not worth it: it needs a paid licence, and zstd
  is already in the tree. *Proof:* a sky at a quarter of its size, compared by eye.

#### 7c. Tools inside the editor

- **96 · [EDI-9]** (M) **Extensions that add panels and more.** The parts of a window as
  script functions first (button, field, list), then panels and menu entries, then sections
  of the Inspector, then importers. *Proof:* a small panel written in Python. *After* NEW-5.
- **97 · [UI-6]** (M) **A designer for `.ui` files.** The existing preview with handles to
  move and resize, which writes the same text file. *Proof:* a menu made without typing.
- **98 · [LOG-3]** (M) **Better tools for finding mistakes in a graph.** Find in graph, then
  the call stack, then watch expressions, then collapsing to a function. *Proof:* each one
  in the logic graph's check.
- **99 · [LOG-2]** (M) **Macros, interfaces, maps and sets, struct defaults.** Maps and
  struct defaults first. They touch the value types only (`vscript/value.h`), macros and
  interfaces the compiler. *Proof:* the logic graph's check.

### 8. Shipping

What people outside need. The pages of [DOC-1] do not have to wait: write one whenever a
step touches its subject.

#### 8a. Text and people

- **100 · [UI-2]** (M) **Translation, the rest.** Switching while the game runs, a check for
  text fixed in code, Chinese, Japanese and Korean (ImGui 1.92 loads such letters when they
  are needed), right-to-left, subtitles. *Proof:* the test game in two languages. *After*
  [UI-2], part one.
- **101 · [UI-3]** (S) **Accessibility.** Text size and colour palettes as settings of the
  player. Then names for all parts of a menu, which a screen reader needs. *Proof:* the test
  game's menus at double size.
- **102 · [DOC-1]** (S) **Pages for features that have none.** A page whenever a step
  touches its subject. Writing scripts comes first, because every game needs it. *Proof:*
  someone follows the page without asking.
- **103 · [DOC-2]** (M) **A first hour with the engine.** Follow it yourself with an empty
  project and note every place where you get stuck. *Proof:* someone new has a small game
  after it. *After* [GAM-2].

#### 8b. Out of the house

- **104 · [SHP-3]** (S) **Licences, the rest.** The legal review of the engine's own
  licence, its governing law and its holder. This needs a person. *Proof:* nothing is open
  any more in [LICENSING.md](LICENSING.md). *After* [SHP-3], part one.
- **105 · [PLT-1]** (M) **The rest of Linux.** In this order: C++ scripts (`dlopen`), C#
  scripts, call stacks in crash reports, an exporter with everything the Windows one does,
  the Hub. *Proof:* the test game, exported on Linux and played there.
- **106 · [SHP-2]** (M) **Small updates for a shipped game.** Compare the two package lists
  by content hash, and ship what is new. *Proof:* a changed texture makes an update of about
  its own size.
- **107 · [SHP-1]** (M) **Steam.** Load Steam's library while running, so the engine builds
  without it. Achievements, then cloud saves, then the workshop. The upload belongs to the
  Hub. *Proof:* a test app on Steam.
- **108 · [SHP-6]** (M) **Crash reports from players.** Ask at the next start, show what is
  sent, and send only after a yes. *Proof:* a crash on another machine ends up in
  `gws crash`.
- **109 · [SHP-7]** (M) **Numbers from players, values, accounts.** Three functions in the
  engine and one service behind them. Choose the service when a game is about to ship.
  *Proof:* a value changed on the web page changes the game.
- **110 · [DBG-5]** (M) **Measure a running game from another machine.** The tracking tool
  sends what it records over the network, and the editor shows it in the same window.
  *Proof:* the dedicated server on another PC.

### 9. A bigger, living world

9a uses the loader from [FND-6]. 9b does not depend on 9a. 9c starts with a measurement,
which decides the order of the rest.

#### 9a. The world in parts

- **111 · [WLD-1]** (M) **Load the world's cells in the background.** A cell becomes a file
  with its objects. It is loaded and freed by distance, with the loader of [FND-6]. What
  changed in it stays in memory, as in a saved game. *Proof:* a flight over a world four
  times the size of the memory limit. *After* [FND-6], [BUG-15], [GAM-6].
- **112 · [WLD-6]** (M) **Water for larger worlds.** A tile per terrain, built in the
  background (29 ms on the main thread today). The other four points of the issue each stand
  alone. *Proof:* two terrains with water at the old sharpness, and no long frame while
  sculpting.
- **113 · [WLD-3]** (L) **Several terrains as one large world.** Neighbours share the
  heights along their edge. Sculpting, painting and rivers go across it. *Proof:* a river
  over four terrains. *After* [WLD-1], [WLD-6].
- **114 · [WLD-2]** (L) **Merged far geometry.** While cooking, merge the far meshes of a
  cell into one simple mesh with one baked texture. Show it while the cell itself is not
  loaded. *Proof:* the same view with and without, and the number of draws. *After* [WLD-1].

#### 9b. Time, weather, plants, sound

- **115 · [WLD-4]** (M) **Day and night.** A clock in the scene that turns the sun and
  blends between a few looks. Scripts and graphs read it and hear events such as sunrise.
  *Proof:* a day in one minute, as a row of pictures. *After* [REN-19].
- **116 · [WLD-5]** (M) **Weather.** One state that fades over seconds: rain or snow round
  the camera, wetness in the G-buffer shader, stronger wind. *Proof:* rain starts, the
  ground gets wet and dries. *After* [WLD-4].
- **117 · [WLD-7]** (M) **Foliage: what is left.** Eight separate points. The flight test
  that looks for popping comes first, because it checks the others. *Proof:* that test.
- **118 · [WLD-8]** (S) **Sound of a place.** A list of sounds per biome. The one the
  listener stands in fades in. *Proof:* a walk from the forest to the beach. *After*
  [AUD-1].

#### 9c. Very many objects

- **119 · [EDI-7]** (M) **100,000 objects in a scene.** Measure with
  `--stress-entities 100000` and write down what gives way first. That decides which of the
  next ones comes first. *Proof:* a table of times. *After* [FND-3].
- **120 · [REN-13]** (M) **Bindless textures.** Materials get a number in the table that is
  already created, and the G-buffer shader reads its textures by number. The old way stays
  for GPUs without it (`GWS_FORCE_NO_BINDLESS`). *Proof:* both ways give the same picture.
- **121 · [REN-12]** (L) **Cull ordinary meshes on the GPU, then mesh shaders.** Do what
  foliage does already: all objects in one buffer, one indirect draw per pipeline. Mesh
  shaders only if a measurement asks for them. *Proof:* 20,000 crates: the same picture, and
  the CPU time of the draw lists. *After* [REN-13], [EDI-7].
- **122 · [ANI-8]** (M) **Many characters of one model together.** The bones of all
  characters in one buffer, and one draw per model. *Proof:* 200 soldiers, before and after.
  *After* [REN-13].
- **123 · [AI-4]** (M) **Crowds.** Agents steer round each other early, and far ones think
  less often. *Proof:* 200 agents pass through a gate without a jam.
- **124 · [REN-14]** (L) **Stream textures.** First the mips of ordinary textures by
  distance, which is the simple part. Then the tiled format: page table, feedback, atlas,
  streamer. *Proof:* a fixed memory limit and no blurred surface close by. *After* [REN-13].
- **125 · [REN-23]** (M) **Ray tracing uses the level that is drawn.** One structure per
  level of detail, and each frame takes the one that is drawn. *Proof:* the shadow fits the
  mesh at every distance.
- **126 · [FND-5]** (L) **The ECS owns the data.** One kind of component at a time, the way
  a driven vehicle works already. The transform first, because it is copied for every
  object. *Proof:* 20,000 objects: frame time, and the same saved files. *After* [EDI-7].

### G. By kind of game

Each group matters for one kind of game. **The group you choose moves up to right after step
5.** Only G7 has to wait for step 9. The table in [SHA-4] says what else such a game needs.

#### G1. Melee action, survival horror

- **127 · [AI-5]** (M) **Cover, squads, boss phases and more.** Boss phases as a behaviour
  tree that changes with the boss's health. Each other point likewise, when a game needs it.
  *Proof:* a boss with three phases. *After* [AI-3].
- **128 · [GAM-10]** (M) **Two weapons, jump attacks, first person.** Jump attacks as a new
  kind of start in a moveset, then the second hand, then the view. *Proof:*
  `gameplay_check`, and a look at each.
- **129 · [ANI-1]** (M) **Additive layers and montage sections.** The difference of a clip
  to its first frame, added on top of any pose. Sections are named times in a montage.
  *Proof:* breathing while running.
- **130 · [ANI-2]** (M) **Powered ragdolls.** Motors in the ragdoll's joints that pull
  towards the animation. The player and online guests get knockdowns along with it. *Proof:*
  a push makes a character stumble and not fall.
- **131 · [AUD-2]** (M) **Reverb zones and effects on a bus.** Filter and reverb on a bus of
  our own mixer, then an area that fades them in, as a fog volume does. *Proof:* steps in a
  cave.
- **132 · [REN-16]** (M) **Decals.** A box that writes into the G-buffer between geometry
  and lighting. *Proof:* a bullet hole on a corner.
- **133 · [GAM-13]** (S) **Fast travel, codex, difficulty and more.** Eight small things,
  each a flag, a screen or a number. Fast travel uses [GAM-2]. *Proof:* each one in
  `gameplay_check`. *After* [GAM-2].

#### G2. Shooters, alone or in a group

- **134 · [GAM-9]** (S) **Less damage at a distance, mods that show.** Two distances in the
  weapon's block. The mod's model is held at a bone of the weapon. *Proof:*
  `gameplay_check`, and a scope one can see.
- **135 · [NET-1]** (M) **The server checks movement.** The host repeats a guest's input
  with the same movement code and puts back whoever is too far off. *Proof:* a guest that
  cheats on purpose does not get ahead.
- **136 · [NET-2]** (M) **Lag compensation.** The host keeps the last second of positions
  and tests a shot against the moment the shooter saw. *Proof:* a moving target is hit at
  150 ms delay. *After* [NET-1].
- **137 · [NET-3]** (M) **Melee moves and knockdowns in a session.** Send the move's name
  and its start, and the knockdown as an event. *Proof:* two players see the same fight.
- **138 · [NET-5]** (M) **Saving in a session, a new host, matchmaking.** Saving first. A
  new host starts from the last saved state. Matchmaking needs a service. *Proof:* the host
  leaves, and the others play on. *After* [GAM-6].
- **139 · [VFX-2]** (M) **Meshes as particles.** The particle's position and turn become an
  instance of a mesh, through the way foliage is drawn. *Proof:* 1,000 shell casings.

#### G3. Open-world role-playing games

- **140 · [PHY-3]** (L) **Real vehicles.** Jolt has cars, motorcycles and tracked vehicles
  ready. A car with suspension and gears first, then getting in and out, the camera, damage.
  Boats, aircraft and animals are pieces of their own. *Proof:* a drive over the test game's
  hills.
- **141 · [ANI-6]** (M) **More than one material per rigged model.** The loader takes the
  first part's material for everything. Keep one per part, and draw the parts one after
  another. *Proof:* a figure with skin, cloth and eyes.
- **142 · [ANI-5]** (M) **Compress and stream clips.** Compress when cooking, and measure
  the error at hands and feet. Then load long clips in pieces. *Proof:* a tenth of the
  memory and no foot that slides.
- **143 · [ANI-4]** (M) **Blend shapes.** Read them from glTF, and add them in the skinning
  pass before the bones. *Proof:* a face that talks.
- **144 · [ANI-3]** (L) **Motion matching.** The research page has the steps. It needs a
  library of recorded movement whose licence fits. *Proof:* a walk in a figure of eight,
  next to the state machine. *After* [ANI-5].
- **145 · [VFX-1]** (M) **Particles on the GPU.** The modules work on one particle each, so
  each one becomes a few lines of a compute shader. *Proof:* 100,000 particles, and the same
  look as on the CPU.
- **146 · [VFX-3]** (M) **Inputs from events and data.** Named inputs of an effect that a
  script, a graph or an event sets. *Proof:* fire that grows with a value.

#### G4. Looks

- **147 · [REN-15]** (M) **More kinds of surface.** Each point alone. The glTF textures and
  vertex colours are the small ones. Skin and hair come last. *Proof:* a picture for each.
- **148 · [REN-17]** (M) **Reflection and light probes.** Capture the surroundings once per
  probe in the editor and save them. Indoors they replace the sky. *Proof:* a room without
  ray tracing, next to one with it.
- **149 · [REN-20]** (M) **Drawn styles.** Outlines from depth and normals after the
  lighting. Cel shading as a node of the material graph. *Proof:* the same scene in three
  styles.

#### G5. Things that bend and break

- **150 · [PHY-4]** (L) **Cloth, ropes, soft bodies.** Jolt has soft bodies. Cloth on a
  character first, then ropes as a chain. *Proof:* a cape on a running figure.
- **151 · [PHY-5]** (L) **Destruction.** Cut the mesh into pieces while cooking, and swap it
  for them on a hard contact. *Proof:* a wall that breaks where it was hit. *After* [PHY-1].

#### G6. Co-op horror, racing

- **152 · [AUD-4]** (M) **Voice chat.** Microphone through miniaudio, compression with Opus,
  sent over the session, played at the speaker's place. *Proof:* two PCs.
- **153 · [AUD-3]** (M) **Headphone sound.** Filter each voice with a set of measured ear
  curves. Only as a setting, for headphones. *Proof:* eyes closed: behind or in front?
- **154 · [AUD-5]** (M) **Sound made at run time.** A voice whose samples come from a
  function. The engine's sound first. *Proof:* revs up and down without a step.
- **155 · [GAM-14]** (M) **Depth in single genres.** The issue has a list per genre. Take
  the lines of the genre you are making. *Proof:* each one in its template.

#### G7. Large online worlds

- **156 · [NET-4]** (M) **Send only what changed.** Online play already sends single
  components; the dedicated server sends whole objects. Bring both to single values, with a
  budget per client. *Proof:* bytes per second with 16 players, before and after.
- **157 · [NET-6]** (L) **Zones on several servers.** A player is handed over at a border,
  and both sides see each other near it. *Proof:* a walk across the border with 50 ms delay.
  *After* [WLD-1], [NET-4].
- **158 · [LOG-4]** (M) **Nodes for online games.** Each event says where it runs: server,
  owner or everyone. The editor marks nodes that do not fit. *Proof:* a door that opens for
  all.

### 10. Later

Large pieces, each for a machine or a kind of game that the engine does not support today.
Nothing before them waits for them.

#### 10a. Other kinds of game

- **159 · [SHA-1]** (L) **2D.** Sprites and atlases, camera and layers, tile maps with their
  editor, physics, lights. Jolt can lock a body to a plane (`Plane2D`); try that before
  writing a solver. *Proof:* a small platformer.
- **160 · [SHA-2]** (L) **Split screen.** The renderer draws a list of views. Each has its
  matrices, targets, culling, HUD and input device. *Proof:* two players in the test game.
  *After* [UI-1], [REN-6].
- **161 · [SHA-3]** (M) **Strategy games in lockstep.** The checksums of [DBG-1] show at
  once when two machines differ. Then a proof with thousands of units. *Proof:* 2,000 units
  on two machines for ten minutes, the same checksum. *After* [DBG-1].
- **162 · [SHA-4]** (M) **Templates and small finished games.** One at a time, each after
  what it needs. The issue has the table. *Proof:* each one is built and started with every
  release.

#### 10b. Other machines

- **163 · [PLT-2]** (M) **A platform layer.** About 40 files call Windows directly. Collect
  windows, files, programs, sockets and time in one folder. CI then refuses `windows.h`
  anywhere else. *Proof:* that rule. *After* [PLT-1].
- **164 · [PLT-4]** (L) **XR, then mobile.** XR through OpenXR: two views and the time of
  its frames. Mobile needs touch, and a renderer path without ray tracing, which exists.
  *Proof:* the test game in a headset. *After* [SHA-2], [PLT-2].
- **165 · [PLT-6]** (L) **macOS.** Through MoltenVK, on the path without ray tracing. Needs
  a Mac. *Proof:* the test game on it. *After* [PLT-2].
- **166 · [PLT-3]** (L) **Web.** See [decision 4](#decisions). It needs a second renderer,
  for WebGPU. *Proof:* one small game that starts from a link. *After* [PLT-2].

#### 10c. Modules, mods, our own UI drawing

- **167 · [SHP-4]** (M) **A module format.** A folder with `module.schizo`. Its components
  register themselves (`register_authorable`), and installing means fetching a fixed version
  from Git. *Proof:* one of the engine's own features, moved into a module. *After* [AST-1].
- **168 · [SHP-8]** (L) **Mods.** The editor with fewer panels, which writes modules.
  *Proof:* a level made by a player loads in the exported game. *After* [SHP-4].
- **169 · [UI-5]** (M) **The game UI without ImGui.** The canvas already makes a list of
  what to draw (`UiDrawList`), and ImGui draws it today. Draw that list with a pipeline of
  our own. *Proof:* the test game's menus look the same.

### Only if something needs it

- **[FND-9]** (M) **Run the gameplay systems in parallel.** Measure what the systems cost in
  the test game. Under a millisecond it is not worth it.
- **[FND-7]** (M) **Generate the reflection code.** Only if registering fields by hand
  becomes a burden.
- **[AI-6]** (M) **Utility AI, GOAP.** Only if behaviour trees turn out not to be enough.
- **[PLT-5]** (L) **Consoles.** Only with a funded game: closed tools and certification.

## Keeping this page true

Tick a line when its issue is closed, and delete its entry. When a step begins, work out its
entries as in steps 1 to 4: read the code, name the functions, say what proves it. A new
issue gets its place in the order on the day it is opened, with a letter behind the number
before it (12a), so that the other numbers stay. When nothing is left, delete the page.

[BUG-1]: https://github.com/orgolis/c-Engine-Game/issues/210
[BUG-2]: https://github.com/orgolis/c-Engine-Game/issues/209
[BUG-3]: https://github.com/orgolis/c-Engine-Game/issues/208
[BUG-4]: https://github.com/orgolis/c-Engine-Game/issues/207
[BUG-5]: https://github.com/orgolis/c-Engine-Game/issues/206
[BUG-6]: https://github.com/orgolis/c-Engine-Game/issues/205
[BUG-7]: https://github.com/orgolis/c-Engine-Game/issues/204
[BUG-8]: https://github.com/orgolis/c-Engine-Game/issues/203
[BUG-9]: https://github.com/orgolis/c-Engine-Game/issues/202
[BUG-10]: https://github.com/orgolis/c-Engine-Game/issues/201
[BUG-12]: https://github.com/orgolis/c-Engine-Game/issues/219
[BUG-13]: https://github.com/orgolis/c-Engine-Game/issues/218
[BUG-14]: https://github.com/orgolis/c-Engine-Game/issues/217
[BUG-15]: https://github.com/orgolis/c-Engine-Game/issues/216
[BUG-16]: https://github.com/orgolis/c-Engine-Game/issues/215
[BUG-17]: https://github.com/orgolis/c-Engine-Game/issues/214
[BUG-18]: https://github.com/orgolis/c-Engine-Game/issues/213
[BUG-19]: https://github.com/orgolis/c-Engine-Game/issues/212
[FND-1]: https://github.com/orgolis/c-Engine-Game/issues/200
[FND-2]: https://github.com/orgolis/c-Engine-Game/issues/199
[FND-3]: https://github.com/orgolis/c-Engine-Game/issues/198
[FND-4]: https://github.com/orgolis/c-Engine-Game/issues/197
[FND-5]: https://github.com/orgolis/c-Engine-Game/issues/196
[FND-6]: https://github.com/orgolis/c-Engine-Game/issues/195
[FND-7]: https://github.com/orgolis/c-Engine-Game/issues/194
[FND-8]: https://github.com/orgolis/c-Engine-Game/issues/193
[FND-9]: https://github.com/orgolis/c-Engine-Game/issues/192
[FND-10]: https://github.com/orgolis/c-Engine-Game/issues/67
[AST-1]: https://github.com/orgolis/c-Engine-Game/issues/191
[AST-2]: https://github.com/orgolis/c-Engine-Game/issues/190
[AST-3]: https://github.com/orgolis/c-Engine-Game/issues/189
[AST-4]: https://github.com/orgolis/c-Engine-Game/issues/188
[AST-5]: https://github.com/orgolis/c-Engine-Game/issues/187
[AST-6]: https://github.com/orgolis/c-Engine-Game/issues/186
[REN-1]: https://github.com/orgolis/c-Engine-Game/issues/185
[REN-2]: https://github.com/orgolis/c-Engine-Game/issues/54
[REN-3]: https://github.com/orgolis/c-Engine-Game/issues/184
[REN-4]: https://github.com/orgolis/c-Engine-Game/issues/183
[REN-5]: https://github.com/orgolis/c-Engine-Game/issues/182
[REN-6]: https://github.com/orgolis/c-Engine-Game/issues/181
[REN-7]: https://github.com/orgolis/c-Engine-Game/issues/180
[REN-8]: https://github.com/orgolis/c-Engine-Game/issues/179
[REN-9]: https://github.com/orgolis/c-Engine-Game/issues/178
[REN-10]: https://github.com/orgolis/c-Engine-Game/issues/177
[REN-11]: https://github.com/orgolis/c-Engine-Game/issues/176
[REN-12]: https://github.com/orgolis/c-Engine-Game/issues/175
[REN-13]: https://github.com/orgolis/c-Engine-Game/issues/174
[REN-14]: https://github.com/orgolis/c-Engine-Game/issues/173
[REN-15]: https://github.com/orgolis/c-Engine-Game/issues/172
[REN-16]: https://github.com/orgolis/c-Engine-Game/issues/171
[REN-17]: https://github.com/orgolis/c-Engine-Game/issues/170
[REN-18]: https://github.com/orgolis/c-Engine-Game/issues/169
[REN-19]: https://github.com/orgolis/c-Engine-Game/issues/168
[REN-20]: https://github.com/orgolis/c-Engine-Game/issues/49
[REN-21]: https://github.com/orgolis/c-Engine-Game/issues/167
[REN-22]: https://github.com/orgolis/c-Engine-Game/issues/166
[REN-23]: https://github.com/orgolis/c-Engine-Game/issues/165
[REN-24]: https://github.com/orgolis/c-Engine-Game/issues/164
[PHY-1]: https://github.com/orgolis/c-Engine-Game/issues/163
[PHY-2]: https://github.com/orgolis/c-Engine-Game/issues/162
[PHY-3]: https://github.com/orgolis/c-Engine-Game/issues/161
[PHY-4]: https://github.com/orgolis/c-Engine-Game/issues/160
[PHY-5]: https://github.com/orgolis/c-Engine-Game/issues/159
[PHY-6]: https://github.com/orgolis/c-Engine-Game/issues/158
[PHY-7]: https://github.com/orgolis/c-Engine-Game/issues/157
[ANI-1]: https://github.com/orgolis/c-Engine-Game/issues/156
[ANI-2]: https://github.com/orgolis/c-Engine-Game/issues/155
[ANI-3]: https://github.com/orgolis/c-Engine-Game/issues/154
[ANI-4]: https://github.com/orgolis/c-Engine-Game/issues/153
[ANI-5]: https://github.com/orgolis/c-Engine-Game/issues/152
[ANI-6]: https://github.com/orgolis/c-Engine-Game/issues/151
[ANI-7]: https://github.com/orgolis/c-Engine-Game/issues/150
[ANI-8]: https://github.com/orgolis/c-Engine-Game/issues/149
[AUD-1]: https://github.com/orgolis/c-Engine-Game/issues/148
[AUD-2]: https://github.com/orgolis/c-Engine-Game/issues/147
[AUD-3]: https://github.com/orgolis/c-Engine-Game/issues/146
[AUD-4]: https://github.com/orgolis/c-Engine-Game/issues/145
[AUD-5]: https://github.com/orgolis/c-Engine-Game/issues/144
[NET-1]: https://github.com/orgolis/c-Engine-Game/issues/143
[NET-2]: https://github.com/orgolis/c-Engine-Game/issues/142
[NET-3]: https://github.com/orgolis/c-Engine-Game/issues/141
[NET-4]: https://github.com/orgolis/c-Engine-Game/issues/140
[NET-5]: https://github.com/orgolis/c-Engine-Game/issues/139
[NET-6]: https://github.com/orgolis/c-Engine-Game/issues/138
[WLD-1]: https://github.com/orgolis/c-Engine-Game/issues/137
[WLD-2]: https://github.com/orgolis/c-Engine-Game/issues/136
[WLD-3]: https://github.com/orgolis/c-Engine-Game/issues/135
[WLD-4]: https://github.com/orgolis/c-Engine-Game/issues/134
[WLD-5]: https://github.com/orgolis/c-Engine-Game/issues/133
[WLD-6]: https://github.com/orgolis/c-Engine-Game/issues/132
[WLD-7]: https://github.com/orgolis/c-Engine-Game/issues/131
[WLD-8]: https://github.com/orgolis/c-Engine-Game/issues/130
[AI-1]: https://github.com/orgolis/c-Engine-Game/issues/129
[AI-2]: https://github.com/orgolis/c-Engine-Game/issues/128
[AI-3]: https://github.com/orgolis/c-Engine-Game/issues/127
[AI-4]: https://github.com/orgolis/c-Engine-Game/issues/126
[AI-5]: https://github.com/orgolis/c-Engine-Game/issues/125
[AI-6]: https://github.com/orgolis/c-Engine-Game/issues/124
[GAM-1]: https://github.com/orgolis/c-Engine-Game/issues/123
[GAM-2]: https://github.com/orgolis/c-Engine-Game/issues/122
[GAM-3]: https://github.com/orgolis/c-Engine-Game/issues/121
[GAM-4]: https://github.com/orgolis/c-Engine-Game/issues/120
[GAM-5]: https://github.com/orgolis/c-Engine-Game/issues/119
[GAM-6]: https://github.com/orgolis/c-Engine-Game/issues/118
[GAM-7]: https://github.com/orgolis/c-Engine-Game/issues/117
[GAM-8]: https://github.com/orgolis/c-Engine-Game/issues/48
[GAM-9]: https://github.com/orgolis/c-Engine-Game/issues/116
[GAM-10]: https://github.com/orgolis/c-Engine-Game/issues/115
[GAM-11]: https://github.com/orgolis/c-Engine-Game/issues/114
[GAM-12]: https://github.com/orgolis/c-Engine-Game/issues/113
[GAM-13]: https://github.com/orgolis/c-Engine-Game/issues/112
[GAM-14]: https://github.com/orgolis/c-Engine-Game/issues/111
[UI-1]: https://github.com/orgolis/c-Engine-Game/issues/110
[UI-2]: https://github.com/orgolis/c-Engine-Game/issues/53
[UI-3]: https://github.com/orgolis/c-Engine-Game/issues/109
[UI-4]: https://github.com/orgolis/c-Engine-Game/issues/51
[UI-5]: https://github.com/orgolis/c-Engine-Game/issues/108
[UI-6]: https://github.com/orgolis/c-Engine-Game/issues/107
[EDI-1]: https://github.com/orgolis/c-Engine-Game/issues/106
[EDI-2]: https://github.com/orgolis/c-Engine-Game/issues/105
[EDI-3]: https://github.com/orgolis/c-Engine-Game/issues/104
[EDI-4]: https://github.com/orgolis/c-Engine-Game/issues/41
[EDI-5]: https://github.com/orgolis/c-Engine-Game/issues/103
[EDI-6]: https://github.com/orgolis/c-Engine-Game/issues/102
[EDI-7]: https://github.com/orgolis/c-Engine-Game/issues/101
[EDI-8]: https://github.com/orgolis/c-Engine-Game/issues/100
[EDI-9]: https://github.com/orgolis/c-Engine-Game/issues/36
[EDI-10]: https://github.com/orgolis/c-Engine-Game/issues/99
[LOG-1]: https://github.com/orgolis/c-Engine-Game/issues/98
[LOG-2]: https://github.com/orgolis/c-Engine-Game/issues/97
[LOG-3]: https://github.com/orgolis/c-Engine-Game/issues/96
[LOG-4]: https://github.com/orgolis/c-Engine-Game/issues/95
[LOG-5]: https://github.com/orgolis/c-Engine-Game/issues/94
[VFX-1]: https://github.com/orgolis/c-Engine-Game/issues/93
[VFX-2]: https://github.com/orgolis/c-Engine-Game/issues/92
[VFX-3]: https://github.com/orgolis/c-Engine-Game/issues/91
[DBG-1]: https://github.com/orgolis/c-Engine-Game/issues/38
[DBG-2]: https://github.com/orgolis/c-Engine-Game/issues/63
[DBG-3]: https://github.com/orgolis/c-Engine-Game/issues/64
[DBG-4]: https://github.com/orgolis/c-Engine-Game/issues/42
[DBG-5]: https://github.com/orgolis/c-Engine-Game/issues/43
[DBG-6]: https://github.com/orgolis/c-Engine-Game/issues/90
[DBG-7]: https://github.com/orgolis/c-Engine-Game/issues/55
[DBG-8]: https://github.com/orgolis/c-Engine-Game/issues/89
[DBG-9]: https://github.com/orgolis/c-Engine-Game/issues/88
[PLT-1]: https://github.com/orgolis/c-Engine-Game/issues/61
[PLT-2]: https://github.com/orgolis/c-Engine-Game/issues/60
[PLT-3]: https://github.com/orgolis/c-Engine-Game/issues/62
[PLT-4]: https://github.com/orgolis/c-Engine-Game/issues/87
[PLT-5]: https://github.com/orgolis/c-Engine-Game/issues/86
[PLT-6]: https://github.com/orgolis/c-Engine-Game/issues/85
[SHA-1]: https://github.com/orgolis/c-Engine-Game/issues/44
[SHA-2]: https://github.com/orgolis/c-Engine-Game/issues/50
[SHA-3]: https://github.com/orgolis/c-Engine-Game/issues/84
[SHA-4]: https://github.com/orgolis/c-Engine-Game/issues/83
[SHP-1]: https://github.com/orgolis/c-Engine-Game/issues/82
[SHP-2]: https://github.com/orgolis/c-Engine-Game/issues/81
[SHP-3]: https://github.com/orgolis/c-Engine-Game/issues/80
[SHP-4]: https://github.com/orgolis/c-Engine-Game/issues/57
[SHP-5]: https://github.com/orgolis/c-Engine-Game/issues/58
[SHP-6]: https://github.com/orgolis/c-Engine-Game/issues/79
[SHP-7]: https://github.com/orgolis/c-Engine-Game/issues/78
[SHP-8]: https://github.com/orgolis/c-Engine-Game/issues/77
[SHP-9]: https://github.com/orgolis/c-Engine-Game/issues/76
[DOC-1]: https://github.com/orgolis/c-Engine-Game/issues/75
[DOC-2]: https://github.com/orgolis/c-Engine-Game/issues/74
