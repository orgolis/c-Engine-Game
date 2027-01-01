# Weapons and gear

Guns, armour and grenades are data: each has a file of its own in the project
(`rifle.weapon`, `kevlar_vest.item`), to open in the Items editor or to write by
hand. Nothing about a particular game's weapons is in the engine.

## The files that define things

| File | Holds | Usual folder in `assets/gameplay/` |
|---|---|---|
| `.item` | an item (`item <id>`) | `items/` |
| `.weapon` | a gun or a blade (`weapon <id>`) | `weapons/` |
| `.ability` | an ability (`ability <id>`, docs/systems/ABILITIES.md) | `abilities/` |
| `.status`, `.perk` | a status, a perk (docs/systems/STATUSES_AND_PERKS.md) | `statuses/`, `perks/` |
| `.skilltree` | a whole skill tree: all its `skill` blocks, in their order | `skilltrees/` |
| `.moveset` | the moves of a blade (docs/systems/MELEE.md) | `movesets/` |
| `.effect` | what a shot or an ability looks like (docs/systems/EFFECTS.md) | `effects/` |
| `.enemy` | what the enemies of one type have in common (docs/systems/CREATURES_AI.md) | `enemies/` |
| `.loot` | a loot table (docs/systems/PLAYER_AND_SAVING.md) | `loot/` |
| `.gamemode` | the rules of a mode of the online game (docs/systems/ONLINE_PLAY.md) | `gamemodes/` |
| `.quest`, `.recipe`, `.shop` | a quest, a recipe, a shop (docs/systems/QUESTS_CRAFTING_SHOPS.md) | `quests/`, `recipes/`, `shops/` |
| `.building` | what players can build (docs/systems/BUILDING.md) | `buildings/` |
| `.vehicle`, `.track` | what can be driven, and races (docs/systems/VEHICLES_AND_RACES.md) | `vehicles/`, `tracks/` |
| `.faction` | who is whose enemy or friend (docs/systems/FACTIONS.md) | `factions/` |
| `.board` | a leaderboard (docs/systems/PLAYERS.md) | `boards/` |

- **New > Gameplay** in the Asset Browser makes one; double-click opens it. All
  files below `assets/gameplay/` are loaded, in whatever folder they are.
- **The id is the one in the text** (`weapon rifle`), not the name of the file.
  Renaming or moving a file breaks nothing. A copy made in the Asset Browser gets
  an id of its own, from its new file name.
- **Deleting the file deletes the thing.** Files changed outside the editor are
  read again with **Tools > Reload Items, Weapons, Abilities...**
- **`.items` files**, with any number of blocks of any kind, still load. **Split
  into Single Files** (right-click one in the Asset Browser, or the button in the
  Items editor; **Tools > Split All .items Files** for all) makes a file for each
  block, with the comment lines directly above it, checks that every value is the
  same as before, and keeps the old file as `.items.bak`, which nothing loads.
- **Twice the same id**: a thing's own file counts before a block in an `.items`
  file (a `.skilltree` for the whole tree); between two of the same sort the last
  one by path counts, and the log names both.

**The Items editor** shows any of them as a form: each value with its name, its
unit and its range, a hint when the mouse rests on it. A field that names
another thing (the ammunition of a gun, the status an ability puts on someone)
is a list of what there is of that type, with a search. A name nothing has, or a
picture or prefab that is not in the project, is red. Free words (attributes,
tags, labels, clips) are offered from what is in use, and can be new ones.
**as text** shows the block as it stands in the file.

Saving changes only the lines that say something else now. Comments, the order
and spacing of the lines, and words this version of the engine does not know
stay as they are. A `#` behind a value begins a comment, but where a line may
have one more word (`damage 9 fire`), write the word before the comment:
`damage 9 # hot` reads `#` as the type.

A new kind of file is a row in `engine/core/ecs/gameplay_definitions.h`. Which
fields it has is one list beside its struct (`weapon_fields()`, written with
`engine/core/ecs/definition_text.h`): the reader, the writer, the form and the
check for names nothing has come from that list, so a new field is one entry in
it. `tools/gameplay_check` writes and reads every field of every type, and fails
when a struct has a member its list does not name.

## Guns

```
weapon shotgun
  name Shotgun
  fire semi             # semi | auto | burst (with "burst 3")
  damage 11 kinetic     # per pellet, with its damage type
  pellets 9             # more than 1: a shotgun
  rpm 70                # rounds a minute
  magazine 6
  reload 2.4            # seconds
  draw 0.6              # seconds from switching to it until it fires (default 0.4)
  spread 5              # degrees from the hip
  bloom 0.6 3 8         # spread added a shot, its most, how fast it recovers
  recoil 3 0.6          # up and sideways kick, degrees
  aim 0.9 0.8 0.2       # sights up: field of view, spread and time
  range 35
  tracer 1              # every Nth round shows
  impact 0.1            # marks where rounds hit
  flash                 # a muzzle flash
  ammo shotgun_shells   # the item it loads from the bag
  model assets/models/guns/shotgun.glb   # seen in first person (a rigged model)
  view 0.21 -0.23 0.38 -3 1 -2   # where it is held: right, up, forward from the eye (m);
                                 # then turned in, tipped, rolled (degrees; optional)
  grip weapon_socket 0 0 0 90 0 180   # how a hand holds it: the bone, offset, turn
  hold rifle            # rifle (two hands, the default), pistol, melee
end
```

With a `model`, the drawn gun is seen in first person: it plays its `Draw`,
`Fire`, `Reload` and `Idle` clips, bobs, kicks and comes to the middle when
aiming, and its `muzzle` bone is where rounds and the flash start
(docs/systems/CHARACTERS.md).

In first person the player's own arms hold it (docs/systems/CHARACTERS.md):
the right hand where `grip` puts it, the left where the player's clip for the
way it is held has it. `hold` picks those clips -- `aim_pistol=...` in the
player model's clip list, or `aim_<weapon id>=...` for one gun; a gun's own
reload is `reload_<weapon id>=...`.

### Where a shot hits

A character is hit anywhere in its *hurt radius* (Combat Actor), one sphere. With the gameplay
component **Hit Parts** it is hit where its body is: the head counts double, arms and legs less, and
a shot between arm and body goes past.

Add it to the object with the character model and press **Head, body, arms and legs**. That finds the
bones of a human skeleton by their usual names and sizes the parts after them. Each part has a
**bone**, a second one it reaches **to** if it is long, an **offset** along the character's own axes,
a **radius** and the **damage** it takes, as a factor. Any skeleton can have parts added by hand, a
boss a weak point.

**View > Show > Colliders** draws them on the moving character: red takes more damage, green less.
They count for guns and for what guns throw. Blades, abilities and explosions still go by the hurt
radius. A hit on a part with a factor above 1 is a precision hit for the gear rules.

### Melee weapons

(A blade fought with moves -- chains, a charged heavy, a roll, a guard, a
parry -- has a `moveset`: docs/systems/MELEE.md. What follows is the single
swing of a blade without one.)

```
weapon sword
  name Sword
  damage 55 physical
  rpm 100               # swings a minute
  melee 2.4 110         # reach (m) and arc (degrees) in front
  hold melee
  model assets/models/weapons/sword.glb   # its Fire clip is the swing
  view 0.17 -0.21 0.38 -10 -20 25
  grip weapon_socket 0 0 0 90 0 180
end
```

The shooter's `WeaponDamage` (and `Damage`) bonus raises a weapon's damage;
`WeaponHandling` takes a share off its spread and recoil (at most 60%). The
dead and the stunned cannot fire.

A melee weapon needs no rounds and has no magazine or reload. A swing reaches
everyone within its reach in front of the eye, inside its arc, with nothing
solid between (each is a hit, with the Damage bonus); with no one there, the
blade meets what is ahead (an impact). The model plays its `Fire` clip as the
swing, and the first-person arm follows the blade. The HUD shows "-" for its
rounds.

**The lunge (motion warping).** Swinging at someone just out of reach -- up
to 1.8 m past it, within 30 degrees of the aim, standing, not behind a wall --
the player lunges onto them first (a 0.16 s dash to well inside the reach)
and the swing goes off as the lunge lands, aimed at them. The nearest such
one is chosen; someone already in reach is swung at where they stand.
`GWS_NO_LUNGE=1` turns it off. (`ecs::melee_lunge_target` finds the target.)

A gun's muzzle flash and smoke, its tracers, and the sparks and dust where its
rounds land are effects: `<gun>_muzzle`, `<gun>_tracer`, `<gun>_impact`,
`<gun>_hit` effect blocks, or the built-in ones (docs/systems/EFFECTS.md).
Solid trees and rocks stop rounds (docs/systems/FOLIAGE.md).

## Carrying several and switching

A player carries guns in **weapon slots** and holds one. Each keeps the rounds
left in its magazine while it is put away; the one drawn fires after its
`draw` time.

| Action | Default |
|---|---|
| `next_weapon` / `prev_weapon` | Wheel Down / Wheel Up (empty slots are skipped) |
| `last_weapon` | Q (the gun in hand before) |
| `weapon_1` .. `weapon_4` | unbound (the gun in that slot) |

Like every action they can be changed in `input.cfg` (`weapon_1 = 1`) and
rebound in the game; `Wheel Up` and `Wheel Down` are keys like any other there.

- **Weapon slots**: the player's **Weapon Loadout** component (Inspector >
  Gameplay Components) has `weapon slots` -- how many guns can be carried
  (0: any number) -- and the gun in each slot. A slot keeps its place when it
  is emptied, so the key for slot 2 stays slot 2's.
- **A gun on the ground** -- a Pickup whose item is a weapon block's id -- goes
  into the first empty slot when the player picks it up (E); an empty hand
  takes it. With **every slot full it goes into the bag**, with a magazine of
  its rounds. One already carried or in the bag gives a magazine of its
  ammunition instead.
- **A gun in the bag** is an item with the gun's id. Using it (Use Item, the
  inventory's Use button) puts it into the first empty slot -- or, with every
  slot full, in place of the gun in hand, which goes into the bag and the new
  one is drawn. **Stow Weapon** puts the gun in a slot into the bag.
- A gun's magazine goes into the bag as its ammunition and comes out of it
  when the gun is taken out (a gun without an `ammo` item comes out full), so
  moving guns about neither makes nor loses rounds.
- The player's **Weapon** component is the gun in hand (empty when every gun
  is in the bag). The loadout is made from the gun in hand when missing. Both
  are saved with the game.

| Node | |
|---|---|
| **Give Weapon** (Entity, Weapon) | carried from now on, full magazine, in the first empty slot; with all full, into the bag |
| **Select Weapon** (Entity, Index) | draws the gun in that slot (from 0) |
| **Current Weapon** (Entity) | the gun in hand: Weapon (id), Index |
| **Stow Weapon** (Entity, Index) | the gun in that slot into the bag; the gun in hand before is drawn |
| **Equip Weapon** (Entity, Weapon, Slot) | a gun from the bag into a slot (from 0; -1: as Use Item) |
| **Set Weapon Slots** (Entity, Count) | how many guns can be carried (0: any number); more go into the bag |
| **Weapon In Slot** (Entity, Index) | the gun in that slot: Weapon (id), Name |

Gameplay events (param: the gun's id): `weapon.given`, `weapon.switched`,
`weapon.bagged` (picked up with every slot full), `weapon.stowed`,
`weapon.equipped` (value: the slot).

A gun in the bag shows its name and "gun"; `{<grid>.info}` is its damage,
magazine and rate of fire.

## Gear

An item with a `slot` is gear: worn, its `mod` lines apply.

```
item kevlar_vest
  name Kevlar Vest
  kind armor
  slot chest                # head, chest, ... -- one item a slot
  mod Health 30             # raises the maximum (and the value) while worn
  mod resist.physical 0.2   # takes 20% off physical damage
  about Chest: +30 max health, 20% less damage
end
```

- **Use Item** on gear wears it: it leaves the bag, and what was in its slot
  goes back into the bag. **Unequip Item** (Entity, Slot) takes it off, into
  the bag (not when the bag is full). **Equip Item** does the same as Use.
- `resist.<damage type>` (0..1) is the share of that damage taken off. A
  wearer without the attribute gets it at 0 -- armour works on anyone.
- **Equipped Item** (Entity, Slot): what is worn there (Item, Name).

### Gear rules (`assets/gameplay/gear_rules.cfg`)

A project can give gear traits, sockets, sets and triggered effects as data. The
lines this file understands, in short:

```
gear surveyor chambered                          # an item's traits (weapon or armor)
socket grip_tape ordinary weapon Handling 20 Stability -10   # a mod: channel, what it fits,
                                                 # then one or more `field points` pairs
socket hunters_eye ordinary armor.head hunters_eye 0         # armor.<slot>: one slot only
set last_watch 2 half recover_position           # a set: pieces needed, the trait it gives
describe chambered Chambered | An aimed body hit deals 60% more.   # a trait's shown name and effect
when chambered body - spend.chambered 0 scale - 1.6          # a trigger rule (below)
```

- **Mods.** Weapon mods move ratings (kept within 0..100); armor mods add stats.
  Several pairs make a trade-off. An armor mod with no stat values (`... 0`) is a
  **behaviour mod**: worn, it switches on its field as the trait `gear.<field>`, as a
  runic armor mod does. A weapon mod's first field names it for trigger rules.
- **Trigger rules:** `when <trait> <event> <flag|-> <condition|-> <cooldown> <action> <key|-> <value>`.
  A rule runs when its trait is on the actor (a worn trait, a set, the held weapon's
  traits or an installed mod). Conditions: `on.<key>` / `spend.<key>` (a marked
  window open; spend closes it), `target.` / `spendtarget.` (for the same target).
  Actions: `mark <key> <seconds>`, `clear <key>`, `add`, `scale`, `chain <key> <hits>`
  (hits on one target), `stack <key> <max>` (count up to max, `clear` resets) and
  `per <key> <value>` (scale by 1 + value x count). Any other action is published as
  the gameplay event `gear.<action>` for a project script.
- **Events** include `body`, `direct`, `gun_hit`, `precision`, `miss`, `spread`
  (flag `aimed`/`hip`), `fire_interval` (time to the next shot; flag `held`/`press`),
  `burst_start`, `reload_start` (flag `empty`/`partial`), `draw`, `release`,
  `melee_hit`, `hit_poise` and `guard_poise` (flag: the melee input, e.g. `charged`),
  `parry`, `dodged`, `dodge_start` (flag: the dodge kind), `guard_cost`, `stagger`.
- **Queries for UI** (`gear_action` in a C++ script, **Gear Action** in a logic graph, with the bag index): `details`, `about`,
  `tier` (the rarity number), `mods` (installed mods and what each does), `mod_effect <mod>`
  (what a mod would do), `set` (pieces of this item's set worn, each threshold marked active),
  `perks` (each trait as "Name: effect" from its `describe` line, one a line),
  `option <n>` and `label <mod>` (the mod cycle), and, with no item, `active` (open trigger
  windows and stacks, e.g. `tempo x3`, for a HUD).

## Grenades and other items that do something

`casts <ability>` on an item: using it fires that ability from the player's
hand, at once (no cost or cooldown -- the item is used up instead). A grenade
is an `area_at_aim` ability with a `speed` and an `arc`: it is thrown, flies
in an arc and bursts where it lands (on the ground, a tree, someone).

```
item frag_grenade
  name Frag Grenade
  kind consumable
  max_stack 5
  casts frag
end

ability frag
  target area_at_aim
  range 40
  radius 5
  damage 90 explosive
  speed 18              # thrown ...
  arc 9.8               # ... and falls
end
```

A key for it is the project's: an action in `input.cfg` (`grenade = G`) and a
script, Action Pressed (grenade) → Use Item (Player, frag_grenade).

## In UI documents

`slots ... bind=player.weapons` shows the weapon slots (empty ones empty; the
rounds in each magazine; the one in hand framed and marked "in hand"; a click
reports its Index for Select Weapon or Stow Weapon). `enabled=<grid>.filled`
greys a button while the picked slot is empty. `{player.weapon_slot.<n>}` is
the gun in slot n, from 1 ("-" empty), `{player.weapon_slots}` how many there
are. `{player.equipped.<slot>}` is what is worn ("-" when nothing;
`enabled=player.equipped.<slot>` greys a button while the slot is empty),
`{player.item.<id>}` how many of an item the bag holds, `{player.weapon}` the
gun in hand, and `{<grid>.info}` the picked item's `about` line. See
docs/systems/GAME_UI.md.

The rules are `engine/core/ecs/gameplay_loadout.h`, `gameplay_inventory.h`
and `gameplay_weapons.h`, checked by `tools/gameplay_check`.
