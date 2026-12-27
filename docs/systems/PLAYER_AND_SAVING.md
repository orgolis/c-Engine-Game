# A player that plays, and saving in Play

## Player templates

**Create > Player** offers a player ready to play, not only a capsule and a
camera:

| Template | Comes with |
|---|---|
| First person | Movement, Health / Stamina, the HUD, an Inventory, a Save Id |
| Third person | the same, and a Camera Rig |
| Shooter | first person, with a rifle and 150 rounds in the inventory |
| Action RPG | third person, Mana, and Firebolt, Frost Nova and Mend on keys 1–3, three health potions |
| Bare | the capsule, collider and camera only |

The rifle, rounds, potions and abilities are ordinary data: the first time a
template needs them it writes a file for each into the project
(`assets/gameplay/weapons/starter_rifle.weapon`, `abilities/firebolt.ability` ...).
Double-click one to change it in the Items editor. Everything a template adds
is a normal gameplay component in the Inspector, so a template is a start, not
a limit.

## Life, death and loot

Give anything that can die **Inspector > Gameplay Components > Mortal**
(the templates give it to the player). When its health reaches zero:

- it is tagged `state.dead` and a `died` gameplay event goes out (scripts
  count kills on it); enemies (NPC agents) stop, and stop seeing a dead player;
- its **loot** list is rolled (item, weight, chance, how many) and what drops
  lies on the ground as small glowing pickups. Many that drop the same name a
  **loot table** instead (below);
- after its **corpse time** the body disappears;
- the player instead sees "You died" and comes back after a moment: from the
  game that was saved or loaded last since Play began, otherwise where Play
  started, with full health.

A loot table is a file (**New > Gameplay > Loot table**, `assets/gameplay/loot/`):

```
loot soldier
  rolls 2                          # so many lines are picked
  drop ammo_rifle weight 3 count 10 30
  drop medkit chance 0.5           # when it is picked: half the time
  drop rifle affixes 2             # with two extra properties
end
```

A Mortal names it (**loot table**), and so does an enemy type (`drops soldier`,
docs/systems/CREATURES_AI.md). A Mortal with a list of its own drops from that list.

**E** picks up loot and uses anything with an Interactable; the view shows
what E would do ("E  Pick up Health Potion") when something is in reach.
Pulling the trigger on an empty magazine reloads.

Stop puts the scene back as it was before Play. Objects that Play created (loot,
things scripts spawned) are removed. What was destroyed, hidden, moved or put
under another parent is as it was, and so are the colours and animation clips
that a script set and every gameplay value (health, ammunition, inventory,
flags). Play also bakes the navmesh by itself when the scene has agents, each time
it starts, so they walk on the ground as it is now.

The gameplay rules run in Play only. In a scene that is only open, nothing
regenerates, burns or fights, and a save holds what the Inspector shows. In
**Pause** the whole world stands still: rules, creatures, animations, particles,
water and wind. A game's pause menu does the same.

## Saving and loading in Play

- **F6** saves, **F9** loads (the slot "quick").
- Logic scripts have **Save Game** and **Load Game** nodes with a slot name,
  for checkpoints; Python and C++ scripts have `save_game` and `load_game`.
- The slot **"autosave"** is written each time the player has entered another scene.
- Saves go to `saves/<slot>.sav` in the project; in an exported game to the
  player's own folder, `%APPDATA%\GameWorldshaper\games\<project>\saves\`.

A save holds which scene it is, the player, and what is different from the scene's
file: objects that were moved, hung under something else, switched on or off or
destroyed, gameplay components that have changed (health, ammunition, quests ...),
prefabs that were placed, loot that lies about, and the world flags. Objects are found
again by their permanent ID, so you can go on building the scene: a save from before
still fits, and what you have added is there.

Loading starts the scene from its beginning, behind the same loading picture as Open
Scene, and puts the saved state on top. Scripts begin anew, with their Begin Play or
`on_start`, and then get back what they keep:

- A **logic graph** keeps all its variables, except structs. One that holds an object
  finds that object again.
- **Python**: `on_save(e)` gives back a string, `on_load(e, text)` gets it.
- **C++**: `on_save` and `on_load`, see the top of `schizo_script.h`.

An object id is another one after loading, so do not write ids into that text.

Not in a save: shapes that a script made itself (its `on_start` runs again), how fast
something was moving, summoned things, and what only passes, such as a burn or a
bonus for ten seconds. An enemy that lies dead does not come back.

Something the game keeps that is no object of the scene is saved when it has a
**Save Id**. Saves of versions up to 0.9.54 hold only the player and what has a Save
Id; they still load, into the scene that plays.

The format is `ecs::PlaySave` in `engine/core/ecs/gameplay_savegame.h`, checked by
`tools/gameplay_check`; `tools/playphysics_check` saves a world, changes everything,
loads it and compares.

## From one level into the next

The logic node **Open Scene**, `open_scene` in C++ and Python scripts:

- **Scene** is the scene's name: `level2`, or `scenes/level2.scene`.
- **Beside** is the name of an object there. The player appears at it, facing the
  way its blue arrow points. Empty: where the new scene has its player.

The view goes dark, the next scene is read, and the view comes back once what is near
has been loaded. The game stands still meanwhile. A project that has a UI document
`ui/loading.ui` shows it for that time instead of the scene's name.

The player keeps their gameplay components (health, inventory, quests, skills ...),
and the world flags stay. Everything else is what the new scene says: its objects,
its scripts from their start, its HUD. What a level has to remember, such as a door
that is open, goes into a world flag. The game saves itself on arrival (the slot
"autosave").

It answers 0 when the project has no such scene. In an [online game](ONLINE_PLAY.md)
it does nothing: there the modes decide where everyone goes. In the editor, Stop
comes back to the scene you had open.
