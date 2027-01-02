# Documentation

- New here? The [root README](../README.md) says what the engine is and how to build it.
- **What exists and what is missing**: [ENGINE_PLAN.md](ENGINE_PLAN.md).
- **In which order the open issues get done, and how each one gets built**:
  [IMPLEMENTATION_PLAN.md](IMPLEMENTATION_PLAN.md).

## Making a game

| Page | What it covers |
|---|---|
| [Your first game, in an hour](FIRST_GAME.md) | from an empty project to a small game you can send to somebody: start here |
| [Player and saving](systems/PLAYER_AND_SAVING.md) | a player that works at once, save slots, checkpoints |
| [Movement](systems/MOVEMENT.md) | walking, sliding, climbing, gliding, swimming, the cameras |
| [Selecting, finding and seeing objects](systems/SELECTING.md) | several at once, find by name, "Why can I not see this?" |
| [Prefabs](systems/PREFABS.md) | copies that follow their file, and keep what is different on them |
| [The files of a project](systems/PROJECT_FILES.md) | names of files that are not there, files nothing uses, projects of an older version |
| [Changes (Git)](systems/GIT.md) | what has changed since the last version, in words; locks |
| [Extending the editor](systems/EXTENSIONS.md) | windows, menus, Inspector sections and importers of your own, in Python |
| [Recordings of Play](systems/REPLAY.md) | the same game again: for finding bugs, and as tests |
| [Cutscenes](systems/CUTSCENES.md) | the Timeline in a game: cameras, events, sounds, captions |
| [Joints](systems/JOINTS.md) | hinges, sliders, springs, a bridge that breaks |
| [Weapons and gear](systems/WEAPONS_AND_GEAR.md) | guns, armour, mods, loot |
| [Quests, recipes and shops](systems/QUESTS_CRAFTING_SHOPS.md) | what a quest asks for, crafting, trading, and their screens |
| [Building, machines and storage](systems/BUILDING.md) | what players can build, conveyors, power, chests |
| [Vehicles and races](systems/VEHICLES_AND_RACES.md) | cars from files, gates, lap times |
| [Factions, reputation and anger](systems/FACTIONS.md) | who fights whom, and what that does to the player's standing |
| [Players among themselves](systems/PLAYERS.md) | chat, parties, guilds, trade, leaderboards |
| [Dialogue](systems/DIALOGUE.md) | conversations with answers, conditions and voices |
| [Map, damage numbers and notices](systems/MAP_AND_NOTICES.md) | a world map, a minimap, markers, "+3 Wood", comparing items |
| [Melee](systems/MELEE.md) | movesets, guards, parries, lock-on |
| [Abilities](systems/ABILITIES.md) | spells and skills, skill trees |
| [Statuses and perks](systems/STATUSES_AND_PERKS.md) | burning, frozen, shielded; bonuses with conditions |
| [Creatures](systems/CREATURES_AI.md) | enemies that patrol, notice, chase and fight |
| [Behaviors](systems/BEHAVIORS.md) | what an enemy or another character does, as a text file |
| [Characters](systems/CHARACTERS.md) | rigged models, clips, state machines, feet, ragdolls |
| [Scripted encounters](systems/SCRIPTED_ENCOUNTERS.md) | script functions for bosses and set pieces |
| [Physics](systems/PHYSICS.md) | what falls, pushes and is hit; contacts, rays |
| [Survival and stealth](systems/SURVIVAL_AND_STEALTH.md) | hunger, darkness, fear, guards who notice you |
| [Doors, lifts and levers](systems/DOORS_AND_LIFTS.md) | the Mover: doors, lifts, levers and platforms without a script |
| [Writing a script](systems/SCRIPTS.md) | the first one, values in the Inspector, Python, C++ and C# |
| [Logic graph](systems/LOGIC_GRAPH.md) | visual scripting |
| [Game UI](systems/GAME_UI.md) | menus, HUDs, screens, key bindings |
| [Effects](systems/EFFECTS.md) | flashes, trails, impacts, particle emitters |
| [Sounds and music](systems/AUDIO.md) | sound sources, which files work, long files |
| [Online play](systems/ONLINE_PLAY.md) | hosted co-op, raids and duels, lobby codes |
| [Exporting a game](EXPORTING_A_GAME.md) | a folder a player can start without tools |
| [An AI assistant](AI_ASSISTANT.md) | it sees the open editor and changes the scene live |
| [Accounts, groups and shared projects](systems/ACCOUNTS.md) | working on a project with others, in the Hub and the editor |
| [The test game](systems/TEST_GAME.md) | a small complete game made with the engine |

## The world and the picture

| Page | What it covers |
|---|---|
| [Worlds and water](systems/WORLDS_AND_WATER.md) | terrain, biomes, presets, rivers, lakes, the sea |
| [Models and colliders](systems/MODELS_AND_COLLIDERS.md) | which model files work, their size and pictures; triggers, friction, bounce |
| [Foliage](systems/FOLIAGE.md) | trees, grass and rocks, wind |
| [Lighting](systems/LIGHTING-SYSTEM.md) | lights, shadows, ambient light, caustics, fog, clouds |
| [Materials](systems/MATERIAL-AND-PBR-SYSTEM.md) | surfaces, glass, `.mat` files |
| [Post-processing](systems/POST-PROCESSING-SYSTEM.md) | exposure, bloom, tone mapping, anti-aliasing |
| [Occlusion culling](architecture/HZB_OCCLUSION_CULLING.md) | how hidden things are skipped |
| [Scenes and entities](systems/SCENE-MANAGEMENT-SYSTEM.md) | the scene classes in C++, with a [short version](references/SCENE-MANAGEMENT-QUICK-REFERENCE.md) |

## Testing, measuring, debugging

| Page | When to use it |
|---|---|
| [Tracking](testing/TRACKING.md) | something is slow, freezes or leaks: it names the cause |
| [Scenarios](testing/SCENARIOS.md) | does a scene still look and run as before? |
| [Debug switches](testing/DEBUG_SWITCHES.md) | turn a pass, a log or a debug view on while the editor runs |
| [Shader hot reload](testing/SHADER_HOT_RELOAD.md) | edit a shader and see it a second later |
| [Performance probes](testing/PERFORMANCE_PROBES.md) | switches for automated measurements |
| [Flicker hunting](testing/FLICKER_HUNTING.md) | something shows for one frame |

## Reference, written by `gws docs`

[Components](reference/COMPONENT_REFERENCE.md) ·
[Script functions](reference/SCRIPT_API.md). Do not edit them: run `gws docs` after
changing a component or `assets/scripts/schizo_script.h`.

## Research

What was measured or read before something was built:
[performance audit](research/PERFORMANCE_AUDIT.md) ·
[optimization candidates](research/OPTIMIZATION_RESEARCH.md) ·
[dense foliage](research/NANITE_FOLIAGE.md) ·
[natural animation](research/NATURAL_ANIMATION.md)

## Also here

- [LICENSING.md](LICENSING.md): the engine's licence, and those of what it contains
- [design/](design/GAME-DESIGN.md) and [game-design/](game-design/project-schizo.md):
  the game this engine began with

## Rules

- **One plan.** [ENGINE_PLAN.md](ENGINE_PLAN.md) says what is missing, and
  [IMPLEMENTATION_PLAN.md](IMPLEMENTATION_PLAN.md) when and how it gets built. A larger piece
  of work may have its own plan while it runs. When it is done, its page under `systems/` or
  `testing/` says how it works, and the plan file is deleted. Git keeps it.
- **A page says how to use the thing first**, then how it works, then its limits.
- **Check before trusting a page**: the code is right and the page may be old.
