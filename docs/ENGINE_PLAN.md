# Engine plan

What GameWorldshaper has, what is missing, and what to do next.

This is the only plan. It was written on 2026-12-22 for v0.9.46. The open items of the
older plans were compared with the code, and what is still missing is in here. The
plans of April 2026 were checked by their open lists and their design chapters, not line
by line. The old files are gone from the tree and stay in git
([how to read them](#the-plans-this-one-replaces)).

**Keeping it true.** When something is finished, delete its row here, close its issue,
and describe it in its page under [systems/](systems/) or [testing/](testing/). A new
idea becomes a row and an issue. Check a row in the code before starting on it: a plan
line is an intention, not a fact.

## How to read it

- **Partial** means that only some of it exists, or that the code works and nothing in
  the editor or a game reaches it. **Missing** means there is no code.
- **Size**: S is one place in the code, M is one system, L is several systems or a new
  one.
- Every row has an [issue](https://github.com/orgolis/c-Engine-Game/issues) with the same
  ID in its title, and the ID links to it. The issue has the details, and the milestones
  there are the order of work below. Commits can name the ID.
- `Hub#5` is an issue of [WorldShaper-Hub](https://github.com/orgolis/WorldShaper-Hub/issues),
  `Samples#2` one of
  [WorldShaper-Samples](https://github.com/orgolis/WorldShaper-Samples/issues).

## Order of work

1. **Bugs and dead controls**: [BUG-12] and [BUG-13] first, they change a scene without a
   word. Then [BUG-1] to [BUG-10] and [BUG-14] to [BUG-19]. Small, and people run into them.
2. **Small and certain**: [REN-8], [FND-1] to [FND-4], [FND-10], [AI-1], [EDI-1], [AUD-1].
3. **Rendering speed**: [REN-1], then [REN-2] and [REN-3]. Then [REN-4], [REN-5], [REN-6] and
   [REN-9].
4. **What a game cannot do without**: [GAM-2] (more than one scene), [GAM-3] (placing a
   prefab while playing), [UI-1] (gamepad), [PHY-1] (contacts), [GAM-6] (saving more).
5. **Finish what is half there**: [GAM-1] (quests, crafting, trading, vehicles and
   building have rules but no way in), [GAM-5] (cutscenes), [REN-19] (keeping the look),
   [AI-3]. Then [GAM-4] (dialogue), [GAM-7] (screens) and [PHY-2] (joints).
6. **Recording and replaying a session**: [DBG-1]. It gets harder with every system that
   behaves differently from run to run, so it should not wait for long.
7. **A bigger, living world**: [WLD-1] to [WLD-5].
8. **Trust in the editor**: [EDI-10], [EDI-2] to [EDI-4], [EDI-8], [AST-1], [AST-2].
9. **Shipping**: [UI-2], [UI-3], [SHP-1] to [SHP-3], [PLT-1].
10. **Later**: [SHA-1] (2D), [SHA-2] (split screen), [PLT-3] (web), [PLT-4] (XR, then mobile).

## Bugs and dead controls

BUG-1 to BUG-4, BUG-9, BUG-10 and BUG-19 were found by reading the code and have not been
tried out in the running editor. BUG-5 to BUG-8 are older findings. BUG-12 to BUG-18 were
tried out; each issue says how.

| ID | What | Where | Size |
|---|---|---|---|
| [BUG-1] | A light loses its colour when the scene is loaded: the colour is set first, then the temperature works it out again. A red lamp comes back white | `scene_serializer.cpp:1385` | S |
| [BUG-2] | **Duplicate** in the hierarchy makes an empty entity: it copies the name, the transform and the parent, and no components. **Copy** next to it only writes a line in the log | `main.cpp:4580`; `clone_entity` in `level_tools_panel.cpp` copies more | S |
| [BUG-3] | Settings in the Inspector that nothing reads: the whole **Physics** section (what works is under **Collider**); a light's shadow quality, bias, filter radius, planes, cascades, volumetric intensity and spot falloff; a collider's layer, mask and plane normal; a camera's clear colour; the viewport's **Wireframe Mode** | connect or remove them; the physics has three fixed layers | S |
| [BUG-4] | Two windows: **Debug Systems** is open by default and only says that it is disabled. The **VFX Stack** is missing in the View menu and opens from the command palette alone | `main.cpp:11533`, `main.cpp:14045` | S |
| [BUG-5] | Play crashes on a CPU without AVX2, about 5 % of machines: Jolt is built for AVX2, the engine is not | build Jolt for the baseline, or check at the start and say so | S |
| [BUG-6] | A crash in v0.8.2 that was never explained | [OPEN_CRASH_20260830.md](research/OPEN_CRASH_20260830.md) has the first step | S |
| [BUG-7] | `skinning_check` crashed at exit twice in about 90 runs, after every test had passed | [PERFORMANCE_AUDIT.md](research/PERFORMANCE_AUDIT.md), F16 | M |
| [BUG-8] | The same run gives slightly different pictures while the GPU is the bottleneck | PERFORMANCE_AUDIT.md, F14 (o) | M |
| [BUG-9] | A collider set to **Trigger** is still solid in Play. The navmesh leaves it out, so agents walk into it. The **Trigger Volume** component works | `BodyDesc` in `jolt_physics.h` has no such setting; the tick's tooltip names a function of the old physics, `main.cpp:7938` | S |
| [BUG-10] | An FBX or USD file stays a cube in the editor. The asset browser lists both as meshes, and the loader knows only glTF, OBJ and `.pak` | `scene_render_bridge.h:256`; both importers exist and only `tools/assetcook` calls them | S |
| [BUG-12] | **Stop** does not bring back an object that a script destroyed in Play, and the next save writes the scene without it. An object that was switched on or off in Play stays that way, and so does a colour that a script set | `RestoreSceneSnapshot` in `scene_playback_manager.cpp:854` puts back position, rotation and scale only | S |
| [BUG-13] | The gameplay rules also run while editing. An object with a **Regeneration** changes its values while the scene is only open, and a save keeps them | `main.cpp` calls `tick_gameplay` in every frame, in Play or not | S |
| [BUG-14] | Saving reports success when the gameplay components or the logic graph could not be written. The files then no longer fit together, and objects can load with their neighbour's components | `editor_scene.cpp:35` | S |
| [BUG-15] | **World Streaming** changes the scene that is being edited: a save stores objects far from the camera as switched off, and those that were off on purpose as switched on | it uses the object's own **Active** state, `world_streaming.h:87` and `:114` | M |
| [BUG-16] | Switching a parent off and on also switches on the children that were off on purpose | `scene.cpp:141`; the places that ask `IsActive` have to change with it | M |
| [BUG-17] | `gws run --headless --project` looks for another file name than the editor writes, and runs an empty world. `gws project` puts an object with a Save Id in the wrong place of a scene's gameplay file | `tools/headless/main.cpp:113`; `SaveGame` in `gameplay_savegame.h` | S each |
| [BUG-18] | Undo and redo of a created object lose what was done to it afterwards, because redo makes a new object with a new ID | the entries of **+ Add Entity** in `main.cpp`; deleting keeps the object and puts it back | S |
| [BUG-19] | **Mortal**, **Building** and **Perks** can be added in the Inspector and have no fields there. So how long a body stays and what it drops cannot be set | end of the list in `component_inspector.cpp` | S |

## What there is and what is missing

### Foundation

**There is** a work-stealing job system, an ECS with parallel loops, reflection and
serialization, a frame allocator, live debug switches, crash and hang reports, and the
[tracking tool](testing/TRACKING.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [FND-1] | Size the frame allocator to what is used | Partial | 8 MiB per worker and frame: 192 MB on a 12-thread CPU, `main.cpp:13843` | S |
| [FND-2] | Slow the editor down while it is idle or in the background | Missing | it sleeps only while minimised. An idle editor uses 41 % of a core and 30 points of GPU load that nobody sees | S |
| [FND-3] | One "nothing changed" test before the passes over all entities | Missing | 2 ms a frame at 20,000 entities | S |
| [FND-4] | The script system keeps a list of scripted entities | Missing | it copies the whole entity list every Play frame; 2 ms at 20,000 entities | S |
| [FND-5] | The ECS owns the data | Partial | scene objects own it and are mirrored into the ECS each frame. Only a driven vehicle works the other way (`EcsAuthoritative`). With it: one Inspector and one way of saving for all components, hot data in dense arrays, draw lists as handles instead of 96-byte copies | L |
| [FND-6] | Load without a freeze | Partial | a scene is read on the main thread, terrain and ray-tracing builds cost one 325 ms frame, and each imported model is read again at every start | M |
| [FND-7] | Generate the reflection code | Missing | fields are registered by hand. Worth it only if that becomes a burden | M |
| [FND-8] | Remove code nothing uses | Partial | about 30,000 lines in 137 files that are in none of the programs: the OpenGL renderer in `engine/renderer/src` and `include` (13,300), our own physics from before Jolt (4,400), a first Vulkan layer in `engine/renderer/gpu` (3,900), and the first gameplay, abilities, maths, containers, file access, input and rollback code. 41 of the files are still compiled in every build. A few have old unit tests, and three switched-off panels of the editor still include some of the headers | M |
| [FND-9] | Run the gameplay systems in parallel | Partial | the scheduler is written (`system_scheduler.h`) and nothing uses it. `gameplay_tick.h` runs the systems one after another. Measure first what they cost | M |
| [FND-10] | One place for each shader | Partial | the shaders that ship are the files in `tools/`, and the editor reloads them. Copies that nothing builds are still there: 9 of the 11 files in `engine/renderer/gpu/vulkan/shaders/` and 17 shader texts inside the renderer's `.cpp` files. Changing one of them has no effect. `gws shaders` compiles only that old folder. Move the two demo shaders to `tools/`, delete the rest, and point the command at `tools/` | S |

### Assets

**There is** import of glTF and OBJ in the background (FBX and USD only through the
`assetcook` tool), a cook with a content-hash database, BC1/3/5/7 textures, LZ4
packages, mesh LODs, hot reload of textures, meshes, materials, shaders and scenes, and
`gws cook`.

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [AST-1] | Find broken references | Partial | `gws validate` looks at the manifest and the default scene only. It should fail at cook time and not in the game | M |
| [AST-2] | Open a project of an older version and upgrade it | Partial | `gws::serialize` has upgrade hooks per type; scenes do not use them | M |
| [AST-3] | HDR textures compressed as BC6H; Oodle as an option | Missing | | S |
| [AST-4] | One cook cache for several machines and CI | Missing | the content hashes for it exist | M |
| [AST-5] | Blender and Substance round trip | Missing | re-import from a watched folder that keeps the material assignments | M |
| [AST-6] | Where each asset came from, and its licence | Missing | the cook database is the place for it | M |

### Rendering

**There is** a deferred renderer on a render graph with ray-traced shadows, ambient
occlusion and reflections, probe-based global illumination, caustics, volumetric fog,
clouds, four kinds of light, glass with refraction, clearcoat and sheen, auto-exposure,
bloom and FXAA. Frustum and depth-pyramid culling, instancing, indirect draws and
quality presets. See [LIGHTING-SYSTEM.md](systems/LIGHTING-SYSTEM.md),
[MATERIAL-AND-PBR-SYSTEM.md](systems/MATERIAL-AND-PBR-SYSTEM.md) and
[POST-PROCESSING-SYSTEM.md](systems/POST-PROCESSING-SYSTEM.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [REN-1] | Motion vectors and a jittered projection | Missing | needed for REN-2, motion blur and REN-21 | M |
| [REN-2] | Temporal anti-aliasing and upscaling, then frame generation | Partial | a TAA pass exists as a placeholder and is off. See the [notes](#upscaling-ren-1-ren-2-ren-3) | L |
| [REN-3] | Dynamic resolution | Missing | the render scale is set by hand and needs a restart | M |
| [REN-4] | A light list per cluster | Missing | every pixel goes through every light in view, up to 128 | M |
| [REN-5] | Better shadow maps | Partial | one 2048² map for the sun, drawn every frame. Missing: cascades, a map kept while nothing moves, any shadow of point and spot lights without ray tracing. Virtual shadow maps much later | M |
| [REN-6] | Reversed depth | Missing | at 500 m a depth step is 75 mm and would be 0.02 mm. Touches the sky test, the depth pyramid, the biases and every inverse projection | M |
| [REN-7] | Smaller render targets | Missing | B10G11R11 for HDR, two channels for normals: 37 MiB less at 1920x1032 | M |
| [REN-8] | Use the pipeline cache | Partial | it is loaded and saved, but 57 of 61 pipelines are created without it: about 2.2 s on a first start | S |
| [REN-9] | GPU memory through one allocator | Partial | about 77 allocations in 29 files go past VMA. Ray-tracing meshes are not compacted (an estimated 66 to 82 MiB less) | M |
| [REN-10] | Share memory between render targets | Missing | F10 in PERFORMANCE_AUDIT.md | M |
| [REN-11] | Smaller geometry | Missing | terrain vertices at 16 bytes and not 48 (35 MiB), one index buffer for all terrain chunks (35 MiB), 16-bit indices | M |
| [REN-12] | Cull ordinary meshes on the GPU; mesh shaders | Partial | only foliage is culled there. Factory games with huge numbers of objects need it | L |
| [REN-13] | Bindless textures | Partial | the table is created and nothing reads it. It opens the way to layered materials and REN-14 | M |
| [REN-14] | Stream textures | Partial | the tiled format, its cook and its reader exist. Missing: the page table, the feedback, the atlas, the streamer, and streaming mips of ordinary textures | L |
| [REN-15] | More kinds of surface | Partial | missing: skin, hair, brushed metal (anisotropy), a coat with its own normals, layered materials, vertex colours (the graph's node returns 1), more than one layer of refraction, the glTF extensions' textures | M each |
| [REN-16] | Decals projected on surfaces | Missing | bullet holes, dirt, blood | M |
| [REN-17] | Reflection and light probes | Missing | without ray tracing, light from the surroundings is only the sky | M |
| [REN-18] | Depth of field, motion blur, HDR displays, a photo mode | Missing | photo mode is nearly free after DBG-1 | M |
| [REN-19] | Keep the look with the scene | Partial | colour effects, bloom, ambient strength, shadow softness and the clouds' look last until the editor closes and never reach a game | S |
| [REN-20] | Drawn styles: outlines, cel shading | Missing | posterize is the only one. The material graph is the base for the rest | M |
| [REN-21] | Shadow rays spread over several frames | Missing | needs REN-1 | M |
| [REN-22] | Cheaper water and caustics | Partial | under the sea the caustics cost 2.4 ms, the water's surface 2.4 ns a pixel, and the caustics hold 257 MB | M |
| [REN-23] | Ray tracing sees the LOD that is drawn | Missing | glTF meshes with LOD tiers: one acceleration structure per tier | M |
| [REN-24] | Fade between the LODs of ordinary meshes | Partial | foliage fades, meshes jump | S |

### Physics

**There is** Jolt with character control, rigid bodies, a height field for terrain,
mesh and hull colliders built in the background, water that floats things, and
ragdolls.

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [PHY-1] | Contact events | Missing | "something hit this" for scripts, logic graphs and sounds | M |
| [PHY-2] | Joints as components | Missing | the hinge exists inside ragdolls only | M |
| [PHY-3] | Real vehicles | Partial | `drive_vehicle` is a simple car model. Missing: suspension, tyres and gears on Jolt's vehicle, damage, getting in and out, a driving camera, boats, aircraft and spacecraft, animals to ride | L |
| [PHY-4] | Cloth, ropes, soft bodies | Missing | | L |
| [PHY-5] | Destruction | Missing | | L |
| [PHY-6] | Hits per body part | Partial | a character is one sphere or capsule. A script can add parts that share its health and move them with the bones. Missing: hitboxes set up in the Inspector | M |
| [PHY-7] | Friction and bounce per collider | Partial | the physics takes both, the Inspector has no field for them, so nothing can be made slippery or bouncy | S |

### Animation

**There is** a state-machine editor, blend spaces, montages with root motion, smooth
transitions, foot placement, warping, springs, look and aim, ragdolls and clip
libraries. See [CHARACTERS.md](systems/CHARACTERS.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [ANI-1] | Additive layers and montage sections | Missing | breathing or recoil on top of any pose | M |
| [ANI-2] | Powered ragdolls | Missing | a stumble and not a collapse. Also: the player is never knocked down, and online guests do not see knockdowns | M |
| [ANI-3] | Motion matching | Missing | [NATURAL_ANIMATION.md](research/NATURAL_ANIMATION.md) has the research | L |
| [ANI-4] | Blend shapes | Missing | faces | M |
| [ANI-5] | Compress and stream clips | Missing | | M |
| [ANI-6] | More than one material per model | Missing | | M |
| [ANI-7] | Feet stay on moving platforms | Missing | they are held in the world until the next step | S |
| [ANI-8] | Draw many characters of one model together | Missing | each one is its own draw. Matters for crowds | M |

### Audio

**There is** a mixer with buses, sound in space, muffling behind walls, and the Audio
Mixer panel.

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [AUD-1] | Stream long files | Missing | music is decoded whole into memory, `audio_engine.cpp:72` | S |
| [AUD-2] | Reverb zones and effects on a bus | Missing | | M |
| [AUD-3] | Headphone sound (HRTF) | Missing | | M |
| [AUD-4] | Voice chat | Missing | near and by team | M |
| [AUD-5] | Sound made at run time | Missing | engines, wind | M |

### Networking

**There is** an authoritative server with prediction, changes sent against the last
confirmed state, an interest radius, a dedicated server, and joining by code on a LAN
or over the internet. See [ONLINE_PLAY.md](systems/ONLINE_PLAY.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [NET-1] | The server checks movement | Missing | it believes where a client says it is, so cheating is easy | M |
| [NET-2] | Lag compensation | Missing | with it, a shot counts by what the shooter saw | M |
| [NET-3] | Melee moves and knockdowns in a session | Missing | | M |
| [NET-4] | Send only the parts of a component that changed, with a budget per client | Missing | | M |
| [NET-5] | Saving in a session, a new host when the host leaves, matchmaking | Missing | | M |
| [NET-6] | Zones on several servers | Missing | needs WLD-1 | L |

### World

**There is** terrain with sculpting, erosion, eight layers, stamps and splines; biomes
and whole worlds from presets; rivers, lakes and a sea with waves; foliage drawn by the
GPU; and a floating origin for large worlds. See
[WORLDS_AND_WATER.md](systems/WORLDS_AND_WATER.md) and
[FOLIAGE.md](systems/FOLIAGE.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [WLD-1] | Load the world's cells in the background | Partial | a cell is the entities inside it, switched on and off; nothing is loaded or freed | M |
| [WLD-2] | Merged far geometry (HLOD), simpler far materials | Missing | | L |
| [WLD-3] | Several terrains as one large world | Partial | needs WLD-1 and WLD-6 | L |
| [WLD-4] | Day and night | Missing | a clock that moves the sun, the sky and the fog, and that a game can read | M |
| [WLD-5] | Weather | Missing | rain, snow, wetness, wind | M |
| [WLD-6] | Water for larger worlds | Partial | one 512² map covers all terrains and is rebuilt on the main thread (29 ms). Wanted: a tile per terrain, built in the background. Also: a depth per river point, finer flow in streams under 2 m, Settle that runs again by itself, two lakes at one level | M |
| [WLD-7] | Foliage that is left | Partial | branches that swing back, stiffness per layer, tree bricks kept on disk, drawing front to back, far trees in ray tracing, imported trees on the GPU path, plants that slow a walker, a flight test that looks for popping | M |
| [WLD-8] | Sound of a place | Missing | per biome | S |

### AI

**There is** a navmesh with path following, and agents that patrol, see, hear, alert
each other, search, shoot and fight. See
[CREATURES_AI.md](systems/CREATURES_AI.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [AI-1] | Build the navmesh in the background and keep it | Partial | the first Play builds it on the main thread: seconds on a large terrain, `main.cpp:813` | M |
| [AI-2] | A navmesh that changes | Missing | doors, buildings, moved obstacles | M |
| [AI-3] | Behaviour trees for a project | Partial | the library works, and only `ai_check` uses it. Agents have fixed behaviour | M |
| [AI-4] | Crowds | Partial | agents push apart when they touch; they do not plan round each other | M |
| [AI-5] | Cover, squads, boss phases, daily routines, companions, wildlife, a world that goes on without the player | Missing | many can start as logic graphs | M each |
| [AI-6] | Utility AI, GOAP | Missing | only if AI-3 is not enough | M |

### Gameplay

**There is** movement from walking to wall runs, climbing, gliding and swimming;
first-person, shoulder and orbit cameras; weapons and gear, melee, abilities, perks and
statuses, skill trees, inventory, loot, triggers, survival, stealth, and saving in
slots. Most have a page under [systems/](systems/). Much of it is set up through
**Gameplay Components** in the Inspector.

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [GAM-1] | Rules nothing can reach | Partial | see the list below | L |
| [GAM-2] | More than one scene in a game | Partial | no script function or logic node opens a scene. Only a project set up for [online play](systems/ONLINE_PLAY.md) changes scenes, one per mode | M |
| [GAM-3] | Place a prefab while playing | Partial | an ability can. Scripts place simple shapes and models without collision, logic graphs only shapes. The **Spawner** component counts and asks, and nothing appears | S |
| [GAM-4] | Dialogue | Missing | branches, conditions, choices, a screen, voice lines | M |
| [GAM-5] | Cutscenes in a game | Partial | a `.seq` file has seven transform channels and plays only in the Timeline panel. Missing: a player for games, and tracks for cameras, events and sound | M |
| [GAM-6] | Save more | Partial | the player and gameplay values are saved. Missing: where other objects are, what is switched off when saving or loading, what was spawned or destroyed, what scripts and logic graphs remember, autosave | M |
| [GAM-7] | Screens and HUD parts | Missing | map and minimap with markers, damage numbers, notices, shop, crafting and dialogue screens, comparing items | M |
| [GAM-8] | More cameras | Partial | missing: fixed, top-down, isometric, side-on, on rails | M |
| [GAM-9] | Guns | Partial | missing: less damage at a distance, mods that show on the model | S |
| [GAM-10] | Melee | Partial | missing: two weapons at once, jump attacks, a view in first person | M |
| [GAM-11] | Abilities with charges | Missing | **Ability State** has a `charges` field that nothing reads | S |
| [GAM-12] | Doors, lifts and levers as components | Missing | today each needs a logic graph | S |
| [GAM-13] | Fast travel, places to discover, a codex, achievements, difficulty, statistics, permanent death, a second playthrough | Missing | | S each |
| [GAM-14] | Depth in single genres | Partial | racing opponents and ghosts; walls and floors to build with, a grid and a preview, copying a building, pipes and signals next to power; taking cover, leaning round corners and a detection meter; ghost-hunting tools and a handheld-camera look | M each |

**GAM-1 in detail.** These modules work and `gameplay_check` tests them, but a project
cannot use them. A `.items` file defines items, weapons, abilities, skills, statuses,
perks and effects, and nothing else:

- **Quests**: progress and the journal work, and nothing can define or start a quest
  (`register_quest`, `start_quest`).
- **Crafting, salvage and harvesting**: `craft`, `salvage`, `harvest`.
- **Shops**: `vendor_buy`, `vendor_sell` and the wallet.
- **Building and factories**: machines, conveyors and power run on objects that have
  their components. Players cannot build (`place_building`).
- **Vehicles and races**: **Drive Vehicle** works, but the only car and the only track
  are the examples built into the editor (`seed_demo_content`, `ecs_bridge.cpp:609`).
- **Factions and threat**: there are **Faction** and **Aggro** components, and nothing
  reads them. Agents go by `team.*` tags and their own senses.
- **Parties, guilds, trade between players, chat, leaderboards**: all of
  `gameplay_social.h`.

Each needs the same four things: a block in `.items`, logic nodes, script functions,
and a screen.

### UI and input

**There is** a text format for menus, HUDs and screens (`.ui`), and rebinding of keys.
See [GAME_UI.md](systems/GAME_UI.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [UI-1] | Gamepad | Missing | only an unused class looks for one | M |
| [UI-2] | Translation | Missing | text tables, Chinese, Japanese and Korean fonts, right-to-left, subtitles. Cheap while few texts are fixed in code | M |
| [UI-3] | Accessibility | Missing | colour-blind palettes, larger text, menus a screen reader can read | S |
| [UI-4] | Rich text, tables, long lists | Missing | strategy and management games live on them | M |
| [UI-5] | The game UI without ImGui | Missing | | M |
| [UI-6] | A designer for `.ui` files | Missing | they are typed by hand and place widgets by numbers | M |

### Editor

**There is** undo, a command palette, extensions in three script
languages, prefabs with their own stage, snapping, arrays, scatter, splines and
greyboxing, curve and gradient editors, a material graph, a VFX stack, a timeline, an
audio mixer, and a choice of what to keep after Play.

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [EDI-1] | Copy, paste and duplicate by keyboard | Missing | only Delete works. With BUG-2 | S |
| [EDI-2] | Autosave, recovery after a crash, a safe start without scripts | Missing | the crash handler exists; it does not save the work | M |
| [EDI-3] | Placed prefabs follow their file | Missing | copies are baked today. Needs overrides per copy. A prefab on its stage is also not drawn in the viewport | L |
| [EDI-4] | "Why can I not see this?" | Missing | walk the chain: active, size, material, light, culled, behind the camera | M |
| [EDI-5] | Material graph preview on one object | Partial | it replaces the whole scene's material, and the Time node stands still | S |
| [EDI-6] | Retire the old Logic Graph panel | Partial | it still runs `gameplay_logic.h`, next to `.lgraph` scripts | S |
| [EDI-7] | 100,000 objects in a scene | Partial | 20,000 are measured and fine | M |
| [EDI-8] | Select several objects, and find one by name in the hierarchy | Missing | one object is selected at a time, so moving or deleting ten means ten times | M |
| [EDI-9] | Extensions that add panels, Inspector sections, property fields and importers | Partial | a script in the project's `editor_scripts/` folder can add commands to the command palette, and nothing else | M |
| [EDI-10] | Undo for changes in the Inspector | Partial | creating, deleting, renaming and moving objects with the gizmo can be undone, and so can gameplay components, terrain, biomes, foliage, rivers and logic graphs. Other changes in the Inspector cannot: a typed position, a light, a camera, a collider, water, fog, sound, particles, an added component. Neither can **Duplicate**, **Create Child** and the level tools | M |

### Scripting and logic graphs

**There is** Python, C++ and C# with hot reload, and logic graphs with functions, typed
pins and a debugger. See [LOGIC_GRAPH.md](systems/LOGIC_GRAPH.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [LOG-1] | Nodes for component properties and for contacts | Missing | contacts need PHY-1 | M |
| [LOG-2] | Macros, interfaces, maps and sets, struct defaults | Missing | | M |
| [LOG-3] | Watch expressions, a call stack, find in graph, collapse to a function | Missing | | M |
| [LOG-4] | Nodes for online games | Missing | who runs a node: the server, the owner, everyone | M |
| [LOG-5] | Nodes for what scripts can already do | Partial | 34 of the 141 script functions have no node: play an animation or a montage, set an animation parameter, show an effect, place a model, find a bone, set the wind, and more | S |

### Effects

**There is** a set of effects for combat with trails, ribbons, collisions and flipbooks,
and `.vfx` files for emitters. See [EFFECTS.md](systems/EFFECTS.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [VFX-1] | Simulate particles on the GPU | Missing | modules are pure functions of one particle, so they can be written as a compute shader | M |
| [VFX-2] | Meshes as particles | Missing | | M |
| [VFX-3] | Inputs from events and data, computed values | Missing | | M |

### Debugging and testing

**There is** the tracking tool with verdicts, a spike catcher, a line sampler and a leak
finder; scripted scenarios with picture comparison; shader hot reload; 105 checks; and
crash reports grouped by cause. See [testing/](testing/).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [DBG-1] | Record a session and replay it | Missing | then step back in time, attach it to crash reports, and replay it on a new version as a test. See the [notes](#recording-and-replay-dbg-1) | L |
| [DBG-2] | The checks that need a GPU, in CI | Partial | four checks and the scenarios. A run with validation on should print nothing | M |
| [DBG-3] | `gws screenshot` | Missing | it prints "not implemented" | S |
| [DBG-4] | Tests that play the game | Partial | scenarios compare pictures, timings and the log. Missing: "the quest can be finished" | M |
| [DBG-5] | Measure a running game from another machine | Missing | | M |
| [DBG-6] | Compare each release's captures with the last | Partial | `trace_check --compare` does it by hand | S |
| [DBG-7] | Budgets that fail the build | Partial | exists for the editor's own speed. Missing: memory, draws, texture size, build size, the time of a clean build | M |
| [DBG-8] | Show the delay from input to picture | Missing | | S |
| [DBG-9] | See colliders, trigger volumes, a light's reach, the navmesh, what agents sense and the fog cells in the viewport | Missing | the numbers are in the Inspector, nothing is drawn | M |

### Platforms

**There is** Windows, with an exporter that makes a game a player can start without
tools, and Linux for the editor, the server and exported Python games. See
[EXPORTING_A_GAME.md](EXPORTING_A_GAME.md).

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [PLT-1] | The rest of Linux | Partial | missing: C++ and C# scripts, call stacks in crash reports, installing through the Hub, and an exporter equal to the Windows one (settings, scripts built ahead, left-out files, licence texts) | M |
| [PLT-2] | A platform layer | Missing | Windows calls are spread through the code | M |
| [PLT-3] | Web | Missing | the widest reach, and nobody has to be asked | L |
| [PLT-4] | XR, then mobile | Missing | | L |
| [PLT-5] | Consoles | Missing | only with a funded title: closed SDKs and certification | L |
| [PLT-6] | macOS | Missing | through MoltenVK; needs PLT-2, and a Mac to test on | L |

### Other kinds of game

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [SHA-1] | 2D | Missing | sprites and atlases, a pixel-perfect camera, sorting layers, tile maps with an editor, 2D physics and lights. The largest step in what can be made: most games by small teams are 2D | L |
| [SHA-2] | Split screen | Missing | several views, input and UI per player | L |
| [SHA-3] | Strategy games in lockstep | Missing | the physics repeats exactly and dice use seeds, so the base is there. Needs a proof with thousands of units | M |
| [SHA-4] | Templates and small finished games (Samples#2 to #7) | Missing | one per genre, see below. They also test each new engine version, and lessons can open them | M |

**What each template would show, and what holds it back:**

| Template | Built on | Needs first |
|---|---|---|
| Open-world role-playing game | large world, quests, guns, stealth, vehicles | WLD-1, GAM-1, GAM-4, PHY-3 |
| Melee action game | melee, gear, checkpoints | AI-5 (boss phases), UI-1 |
| Loot shooter for a group | guns, loot, sessions | NET-5, GAM-7 |
| Large online world | many players, world events | NET-6, WLD-1, AI-4 |
| Co-op horror | sound, light, gear | AUD-4, GAM-14 |
| Racing | vehicles, a racing HUD | PHY-3, GAM-14 |
| Survival horror | inventory, puzzles, little ammunition | GAM-2, GAM-8, GAM-12 |
| Factory building | machines, power, huge numbers of objects | GAM-1, GAM-14, REN-12 |
| 2D platformer | sprites, tile maps | SHA-1 |

### Shipping and working together

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [SHP-1] | Steam (Hub#10) | Missing | upload, achievements, cloud saves, workshop | M |
| [SHP-2] | Small updates for a shipped game | Missing | packages are addressed by content, so a difference is easy to find | M |
| [SHP-3] | Licences | Partial | a legal review, the governing law and the holder are open, and the licence texts of stb, VMA, glad, meshoptimizer, pocketpy, tinygltf and glslang are not shipped | S |
| [SHP-4] | A module format | Missing | `module.schizo`: what it needs, and installing from Git. The format only, no shop | M |
| [SHP-5] | Git in the editor | Missing | state of files, scene differences in words ("2 entities added"), locks for files that cannot be merged | M |
| [SHP-6] | Crash reports from players | Partial | a report is written on the player's machine, and `gws crash` groups reports and opens one issue per cause. Missing: a way for a player to send one | M |
| [SHP-7] | Numbers from players, values changed without an update, accounts and cloud saves (Hub#11) | Missing | use a service, do not run one | M |
| [SHP-8] | Mods | Missing | a small editor for players, with SHP-4 as the format | L |
| [SHP-9] | One name | Partial | the window and the start page say "World Shaper", the docs GameWorldshaper, the Hub WorldShaper | S |

### Documentation

**There is** a page for most systems, guides for testing and measuring, and two
references written by `gws docs` from the code.

| ID | Open | State | Notes | Size |
|---|---|---|---|---|
| [DOC-1] | Pages for features that have none | Missing | writing a script (Python, C++, C#) and extending the editor; physics and colliders; audio and the mixer; the material graph; the timeline; prefabs and level tools; importing and cooking; survival, stealth, vehicles and factories | S each |
| [DOC-2] | A first hour with the engine | Missing | from an empty project to a small game that can be sent to a friend | M |

## The Hub

The Hub has its own repo and plan. The engine's side of its open work: a project born
with Git and LFS set up (Hub#2), testing a project against a new engine version before
switching (Hub#5), project health (Hub#6), a gallery of templates (Hub#7), the Ship tab
(Hub#8, Hub#9), Steam (Hub#10), telemetry (Hub#11), and polish (Hub#3).

**One rule binds the engine.** The Hub picks a release file by a part of its name and
takes the first hit in alphabetical order, and Hubs already installed cannot be fixed.
So a new file in a release is a change to every Hub. The debug symbols are a `.tar.gz`
for that reason.

## Notes for open items

What the old plans had worked out and the work will need.

### Upscaling (REN-1, REN-2, REN-3)

- For a GPU five to ten times slower than an RTX 3060, no saving in a single pass is
  enough. The frame has to be drawn with fewer pixels, and FXAA with a plain stretch is
  not good enough for that.
- Order: motion vectors for the camera, then for moving, skinned and wind-bent things,
  then the jitter, then FSR (open source), then the others.
- An upscaler replaces TAA. It does not sit on top of it.
- Render targets are created at the start. Dynamic resolution should draw into a part
  of a full-size target and not create new ones.

### Recording and replay (DBG-1)

- Record the input and the seeds, and not a video. The physics repeats exactly across
  machines, prediction already replays inputs, and item rolls take a seed.
- What must be fixed first is anything that reads the clock, a thread's timing, or a GPU
  result (the wave heights in Play).
- The format comes first. Stepping back, crash replays and replay tests all read it, and
  built earlier they would guess at it.

### GPU culling and virtual texturing (REN-12, REN-13, REN-14)

- The bindless table comes first. The GPU cannot draw many materials in one call while
  each needs its own binding.
- The virtual-texture file has 128-pixel tiles with a directory per mip. What is missing
  is all at run time.
- Every such feature needs a switch that forces the path of a GPU without it
  (`GWS_FORCE_NO_BINDLESS` is one).

### Prefabs that follow their file (EDI-3)

A copy keeps the file's id and a list of the fields changed on it, like a material
instance does. Without that list, updating the file would undo the user's changes.

### Modules (SHP-4)

A component registers itself with one line and then has an Inspector, saving and
replication. An installed module can therefore be a full part of the editor without
writing UI. Whether mods (SHP-8) will be possible is decided by this format.

### Budgets (DBG-7)

CI fails above four times the budget and publishes the real numbers with every build.
Shared machines are noisy, and a gate that fails honest changes gets ignored. The gate
catches jumps, and the published numbers catch slow growth. A new gate has to be seen
failing once.

## Decided against

| What | Why |
|---|---|
| Rollback networking, a fixed-point simulation | an authoritative server with prediction does the job; the physics is deterministic as it is |
| An AI assistant inside the editor, models of our own | `gws` lets any assistant drive the engine |
| Java scripting | Python, C++, C# and logic graphs cover it |
| Our own version control | use Git and LFS |
| Hosted services, a paid marketplace | a business to run, not a feature |
| Several people editing one scene at once | the wrong problem for small teams |
| A second graphics API | Vulkan runs everywhere the engine ships |
| Our own physics or audio engine | Jolt and miniaudio are good |
| Matching Unreal's Nanite and Lumen | nobody picks an engine for the third-best version. Voxel trees in the distance were worth it and are done |
| AVX2 for the whole engine, GLM's SIMD, mimalloc, link-time optimisation | measured: no gain, or a crash on older CPUs |
| A cache for shaders compiled while playing | measured: nothing is compiled while playing |

**Ideas nobody has needed yet:** culling through portals, occlusion on the CPU or in two
passes, flat stand-ins for far meshes other than trees, ray tracing in software, NVIDIA's
denoiser, moment shadow maps, several GPUs, baked lightmaps, a path tracer, waiting jobs
as fibers, an editor for quest and combo graphs, animation state machines as logic
graphs, a grappling hook.

## Principles

- **Data next to data.** Hot loops walk arrays and do not chase pointers. Nothing in
  them allocates.
- **One source per fact.** A field registered once gets its Inspector, saving and
  replication. Files store names, not numbers, so reordering a list breaks nothing.
- **Gameplay never calls Vulkan.** Engine mechanics stay generic, and what belongs to one
  game lives in its project.
- **Cook, do not parse at run time.**
- **The way to a feature is part of it.** A library no menu, node or script reaches does
  not count as done.
- **Measure this engine.** Other engines' problems are not evidence. Shader stutter was
  "fixed" in three plans and never existed here.
- **Compare GPU times inside one session only**, and measure scenes that contain the
  expensive thing.
- **Test what ships**: the packaged editor and the exported game.
- **Every path that depends on the hardware has a switch that forces it.**

## IDs in code comments

Code comments still name items of the old plans.

| In the code | Meant |
|---|---|
| Stage 0 to 15 | the first master plan: 0 foundation, 1 ECS, 2 assets, 3 rendering, 4 physics, 5 animation, 6 audio, 7 networking, 8 world, 9 AI, 10 gameplay, 11 editor, 12 scripting, 13 platforms, 14 profiling, 15 modern rendering |
| Pillar A to O | its subjects: A1 memory, A2 jobs, A3 reflection, A4 serialization, A5 logging, B rendering, C assets, D ECS, E physics, F animation, G audio, H networking, I world, J AI, K editor, L scripting, M platforms, N profiling |
| G0 to G16 | gameplay modules: 0 services, 1 state machines, 2 combat, 3 attributes, 4 inventory, 5 crafting and economy, 6 quests, 7 interaction, 8 NPCs, 9 saving, 10 social, 11 UI, 12 weapons, 13 vehicles, 14 building, 15 survival, 16 stealth |
| F1 to F5 in gameplay code | what those modules stand on: F1 the ECS as owner, F2 the Inspector, F3 `.gameplay` files, F4 prefabs, F5 data files |
| F0 to F17 in rendering code | findings in [PERFORMANCE_AUDIT.md](research/PERFORMANCE_AUDIT.md) |
| Phase 2.x, 3.x, 4.x, or just `4.3` | the workflow plan: 2 the inner loop (2.4 the asset watcher), 3 using what was built, 4 authoring (4.1 material graph, 4.2 command palette, 4.3 effects, 4.4 timeline, 4.5 curves, 4.7 level tools, 4.8 extensions, 4.9 mixer, 4.10 saved documents) |
| C1 to C6, D0 in gameplay code | the road to the test game: C1 items, C2 melee, C3 guns, C4 movement and cameras, C5 abilities, C6 player, HUD and saving, D0 life and death |
| C4, C5 in terrain code | the eight layers; stamps and splines |
| W0 to W6 | the water plan: field, joining rivers, looks, ocean, under water |
| T1 to T5, D1 to D6 in the profiler | the [tracking tool](testing/TRACKING.md): recording and diagnosis |
| N1 to N5 | the profiler's CPU, GPU, memory, network and frame-capture parts |

## The plans this one replaces

They are in git at `7493e28` (v0.9.46). To read one:

```
git show 7493e28:docs/EngineMasterPlan/WORKFLOW_PLAN.md
```

- `docs/EngineMasterPlan/`: AAA_ENGINE_MASTER_PLAN, REMAINING_WORK, WORKFLOW_PLAN,
  ENGINE_FEATURE_CATALOG, DEVELOPER_EXPERIENCE, PRODUCT_AND_ECOSYSTEM,
  ROAD_TO_TEST_GAME, WATER_PLAN with its pictures, TERRAIN_WATER_PLAN,
  NANITE_FOLIAGE_PLAN, TRACKING_PLAN, DIAGNOSIS_PLAN
- `docs/EngineTechnicalRework/` and `docs/phase-6-planning/`: the plans of April 2026
- `docs/superpowers/`: plans and designs of the VFX stack, the material system and the
  G-buffer
- `docs/archive/`: roadmaps and status notes from the first weeks
- `docs/architecture/ENGINE_ARCHITECTURE_OVERVIEW.md`: the first full plan

<!-- The issue of each row. -->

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
