# Quests, recipes and shops

Each is a file in the project, made with **New > Gameplay** in the Asset Browser and
edited as a form or as text (see [WEAPONS_AND_GEAR.md](WEAPONS_AND_GEAR.md) for how
such files work). No script is needed for any of it.

| File | What it is | Where a new one goes |
|---|---|---|
| `.quest` | what to do, in steps, and what there is for it | `assets/gameplay/quests/` |
| `.recipe` | some items become others | `assets/gameplay/recipes/` |
| `.shop` | what a shop sells, and what it pays | `assets/gameplay/shops/` |

## Quests

```
quest wolves
  name Wolves at the door
  about The farmer has not slept for a week.
  goal Kill the wolves
    on died
    of enemy.wolf
    count 5
  goal Tell the farmer
    step 2
    on interact
    of npc.farmer
  reward potion 2
  xp 100
  money 50
  next the_den
end
```

- **A goal counts gameplay events.** `on` is the event, `of` narrows it down: the
  event's param (an item's id, a team), or a tag of the object it happens to.
  `count` is how often.
- Events the engine sends: `died`, `pickup`, `craft.done`, `vendor.buy`,
  `vendor.sell`, `harvest.done`, `item.used`, `level.up`. An Interactable sends the
  one it names, and a script or a graph any (**Emit Event**).
- Only what the player does counts: their kill, their pickup. `anyone` counts
  everybody's.
- **Steps**: goals with the same `step` are open together. The next step begins when
  all of them are done.
- `needs <quest>`: only after that one. `again`: can be taken again once it is done.
- `reward <item> <how many>`, `xp`, `money`, `tag` (a gameplay tag, for example to
  open a door) and `next` (a quest that begins at once). With a full bag the items
  wait, and come when there is room.

A quest begins when the player uses an object with the **Quest Giver** component, or
with the node **Start Quest**. Where the player is in it is saved with the game.

A script or a graph hears `quest.start`, `quest.progress`, `quest.stage`,
`quest.complete` and `quest.dropped`, each with the quest's id as param.

## Recipes

```
recipe iron_sword
  name Iron Sword
  uses iron_ingot 3
  uses wood 1
  makes sword_iron 1
  at forge
  known recipe.sword
end
```

- `at forge`: only at an object with the **Crafting Station** component of that kind.
  Without it, anywhere.
- `known`: only with that gameplay tag, which a skill, a perk or a quest can give.
- `time`: seconds a **Machine** takes for it ([BUILDING.md](BUILDING.md)). Made by hand it is
  there at once.
- Taking something apart is a recipe too: it uses the thing and makes the parts.
- All of it or nothing: when something is missing, or there is no room for what it
  makes, nothing is used.

The **Harvest Node** component on a rock or a bush gives items when it is used, and
again after a while.

## Shops

```
shop smith
  name The Smith
  sells sword_iron price 60
  sells iron_ingot price 8 stock 20
  sells wood
  buys 0.5
end
```

- Without a price an item costs what it is worth (its `value`). `stock`: so many, then
  it is sold out.
- `buys 0.5`: it pays half of an item's value. `buys 0`: it buys nothing.
- `money`: the attribute that is paid with, `Gold` without it. A HUD shows it as
  `{player.Gold}`.

The **Vendor** component on an object names its shop, or lists its goods itself. What
is left of each stays with the object and is saved with the game.

## The screens

Using a shop or a station opens its screen; walking away, or its x, closes it. The key
**J** (`journal` in the controls) opens the quests, and the quest under way stands at the
right of the view. A message says when a quest begins and when it is done.

The engine has these screens itself. A project's own file with the same name takes its
place: `ui/shop.ui`, `ui/crafting.ui`, `ui/journal.ui`, `ui/quest_hud.ui`. A HUD that shows
`{player.quest}` or a list of `player.goals` takes the place of the last one, too.

What they are made of (see [GAME_UI.md](GAME_UI.md)):

| Source | What it is |
|---|---|
| `list bind=player.quests` | every quest under way and done: `name`, `detail` (2 / 5), `stats` (step 1 / 2), `info` |
| `list bind=player.goals` | the goals of the quest under way: `name`, `detail` |
| `list bind=player.recipes` | what the player can make here: `name`, `detail` (how often), `info`, `icon` |
| `list bind=shop.goods` | what the shop sells: `name`, `detail` (price), `stats` (how many are left), `info`, `icon` |
| `list bind=shop.bag` | what the player has: `name`, `count`, `detail` (what the shop pays) |
| `{player.quest}`, `{player.quest_about}`, `{player.quest_goals}` | the quest under way |
| `{quest.<id>}`, `{quest.<id>.name}`, `{quest.<id>.about}` | a quest: 0 not begun, 1 under way, 2 done |
| `{shop.name}`, `{shop.money}`, `{station}` | where the player is |

A button does something by itself with `does`, with the id of the list whose picked line it
is about:

```
list   id=goods bind=shop.goods first=1 anchor=center w=600 h=600 columns="name=For sale; detail=Price:120:right"
button id=buy   does="buy goods" enabled=goods.can anchor=center y=340 w=600 h=56 text="Buy {goods.name}"
button id=close does=close anchor=top_right w=44 h=44 text="x"
```

`does` can be `buy`, `sell`, `craft`, `drop` (gives a quest up), `follow` (makes it the one
under way) and `close`. `{<list>.can}` is 1 when that is possible now. `first=1` on a list
picks its first line from the start.

## Nodes and script functions

| Node | Python, C++ |
|---|---|
| Start Quest, Give Up Quest, Quest State | `start_quest`, `drop_quest`, `quest_state` (0, 1 under way, 2 done) |
| Craft | `craft` (C++: `craft_item`) |
| Buy, Sell | `trade` (a count below 0 sells) |
| Money, Change Money | `money`, `change_money` |
| Open Shop | `deal_with` |

A C++ script asks `get_setting("engine.goods")` first.

## In an online game

The host does what a guest buys, sells or makes, after looking whether the guest stands at
the shop. Quests are each player's own.

## Where it is

`engine/core/ecs/gameplay_quests.h`, `gameplay_crafting.h`, `gameplay_economy.h` (the rules
and the files), `editor/src/play_goods.cpp` (lists, values, buttons and the engine's own
screens), `editor/include/goods_screens.h` (when a screen opens). Checked by
`gameplay_check`.
