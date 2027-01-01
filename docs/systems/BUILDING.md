# Building, machines and storage

Players can build what a project offers, and what they build can work by itself: dig up ore,
melt it, carry it to a chest. No script is needed.

1. Make a prefab of the building: the model, a **Collider**, and what it does (below).
2. **New > Gameplay > Building** in the Asset Browser, pick the prefab, and say what it costs.
3. Play, and press **B**.

## A building

```
building smelter
  name Smelter
  about Melts ore into ingots.
  kind Machines
  icon assets/icons/smelter.png
  prefab assets/prefabs/smelter.prefab
  costs iron_ingot 2
  costs wood 5
  gives_back 0.5
  grid 1
  turn 90
  reach 8
  known skill.engineer
end
```

| Line | What it says |
|---|---|
| `kind` | the word beside it in the build screen; buildings of one kind stand together |
| `prefab` | what stands there once it is built |
| `costs <item> <count>` | taken out of the bag when it is placed. Any number of lines |
| `gives_back` | the share of the cost that taking it down returns (1: all of it) |
| `grid` | it is placed at multiples of so many metres; 0: anywhere |
| `turn` | degrees one press turns it; 0: it always faces the player |
| `reach` | metres from the player |
| `known` | only players with this tag can build it: from a skill, a perk or a quest |

The files lie in `assets/gameplay/buildings/`.

## Placing it

**B** opens the list. **Choose a place** closes it, and the building stands where the player
looks, inside a frame: green where it can stand, red where not, with the reason below.

| Key | Action in the controls | |
|---|---|---|
| Fire | `fire` | builds it; another one can follow at once |
| R | `reload` | turns it |
| H | `take_down` | takes down the building the player looks at |
| B, Aim | `build`, `aim` | stops |

- **The room it needs** is the box around the colliders of its prefab. It has to be free, up to
  a third of a metre above the ground, so that slightly sloping ground is fine.
- It stands on the ground, or on whatever is below: another building, too.
- Weapons rest while a building is in hand.
- What was built is saved with the game, and Stop takes it away again.

## What a building does

| Component | What it does |
|---|---|
| **Extractor** | makes an item out of nothing, so many a second |
| **Machine** | runs a recipe: takes what it uses out of its own store and puts there what it makes. `time` in the recipe is how long it takes |
| **Generator** | gives power. All Machines together may need as much as all Generators give; else every one stands still |
| **Conveyor** | takes things from what stands behind it and gives them to what stands in front (its blue arrow). Belts can follow each other |
| **Storage** | a chest with so many places |

They need no building file: they work just as well on objects that are in the scene from the
start.

- A Machine wants what its recipe uses, for three rounds, and nothing else. It gives away what
  it has made. When there is no room for that, it waits.
- A Conveyor looks for what it joins within two metres of its ends (`length` is how long it is).
  It takes only what is wanted in front, or only the item it names.
- The player opens a chest or a machine with the key for using things: take, take all, put in.

A recipe for a machine is one like any other. `at machine` keeps it out of the list of things
made by hand:

```
recipe smelt
  name Iron Ingot
  uses iron_ore 1
  makes iron_ingot 1
  at machine
  time 2
end
```

## The screens

`ui/build.ui`, `ui/build_hud.ui` and `ui/storage.ui` of a project take the place of the
engine's (see [QUESTS_CRAFTING_SHOPS.md](QUESTS_CRAFTING_SHOPS.md#the-screens)).

| Source | What it is |
|---|---|
| `list bind=player.buildings` | what the player can build: `name`, `detail` (its kind), `stats` (yes: all is there), `info`, `icon` |
| `list bind=store.items`, `store.bag` | what lies in the open store, and the player's bag: `name`, `count`, `info`, `icon` |
| `{store.name}`, `{store.state}` | the open store, and what a machine is doing |
| `{build.name}`, `{build.about}`, `{build.why}`, `{build.keys}` | the building in hand, why it cannot stand there, and the keys |

Buttons: `does="build buildings"`, `does="take inside"`, `does="take_all inside"`, `does="put bag"`.

## Nodes and script functions

| Node | Python, C++ | |
|---|---|---|
| Build | `build` | as the player would: it costs, and needs room. The object, or nothing |
| Take Down | `take_down` | gives back what it says, and all that lay in it |
| Open Shop | `deal_with` | opens a chest or a machine, too |

Events: `building.placed` and `building.removed` with the building's id, `machine.produce`
with the recipe's. A C++ script asks `get_setting("engine.building")` first.

## In an online game

The host builds and takes down for a guest, after looking at the same rules, and runs the
machines. A guest sees what lies in a store while it is open.

## Where it is

`engine/core/ecs/gameplay_building.h` (the file type, costs, machines, belts),
`editor/src/play_building.cpp` (choosing a place, the preview, building and taking down),
`PhysicsWorld::overlaps_box` (is there room). Checked by `gameplay_check`.
