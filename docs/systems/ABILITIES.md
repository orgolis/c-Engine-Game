# Abilities

Spells, skills and powers the player casts with the ability keys -- up to 8
slots, or as many as the game gives (3 in the test game) -- and passives:
bonuses a skill gives for good.

## Making an ability

Abilities are data: one ability is one `.ability` file
(docs/systems/WEAPONS_AND_GEAR.md says how such files work). Make one with
**New > Gameplay > Ability** in the Asset Browser and double-click it, or write it
by hand. An older `.items` file can hold many; there, **+ Ability** adds one, and
**+ From template...** starts from a bolt, a thrown blast, a lingering field, a
close strike, a dash, a self buff, a healing area, a beam or a pulse:

```
ability firebolt
  name Firebolt
  cost Mana 15          # attribute and amount; leave out for free
  cooldown 2            # seconds
  charges 3             # used up to 3 times in a row (below); leave out for one use per cooldown
  cast 0.4              # wind-up before it goes off
  still                 # moving breaks the cast
  target aimed          # self | aimed | area | area_at_aim
  range 30              # aimed and area_at_aim
  spread 3              # aimed and area_at_aim: goes this many degrees off the aim, at random (a soldier's rifle)
  radius 3              # area and area_at_aim
  damage 35 fire        # to each one it reaches, with its damage type
  knockdown 7           # a blast: characters it leaves standing within 7 m are knocked down (they get up again)
  falloff 0.3           # an area's damage at its edge: 30% of what it does at the centre
  force 14              # an explosion: throws things (below)
  shake 0.6             # ... and shakes the camera of those near it (0..1)
  effect Speed -2 3     # to each one reached: attribute, amount, seconds (none: at once)
  self Mana 5           # to the caster, the same way
  require state.armed   # the caster needs this tag
  block state.stunned   # ... and must not have this one
  vfx fire_burst        # its effects (docs/systems/EFFECTS.md), and handed out with its events
  speed 40              # aimed / area_at_aim: it flies at this speed and takes effect where it lands
  arc 9.8               # a flying one falls on the way (something thrown)
  move blink 14         # moves the caster (below)
  inflict burning 2     # a status on each one reached (docs/systems/STATUSES_AND_PERKS.md)
  self_status focused   # a status on the caster
  zone 5 0.5            # its area stays 5 s, going off again every 0.5 s (zone_hits allies: on its own side)
  labels fire thrown    # free words a game's perks and rules look for
  about A ball of fire at what you aim at.   # what it does, shown with it
end
```

**Movement abilities** move the player as they go off, along the way the
camera looks (level):

| `move` | |
|---|---|
| `blink 14` | there at once, up to 14 m ahead, stopping short of walls, set down on the ground there (at the same height above it) |
| `dash 12` | a 12 m dash, the same move as the dash key with its own distance |
| `leap 11 10` | thrown up at 11 m/s and forward at 10 (gravity 20: about 3 m high) |

A buff is an ability with a `self` effect for a while on a bonus stat (below):
`self MoveSpeed 50 6` -- Haste, 50% faster for 6 seconds.

A **channel** keeps going off while the key is held: `channel 3 0.5` lasts at
most 3 seconds and goes off every half second (once as it starts). Letting go
ends it; the cooldown starts when it ends.

**Charges.** An ability with `charges 3` holds three uses. Each use takes one,
and the cooldown gives them back one after another: it runs while any is
missing, and when it ends one is back and it starts again for the next. The
ability is ready while at least one is left. A channel takes its charge when it
ends, as its cooldown starts then. In the Items editor: **Cost and timing >
charges**. The ability bar shows how many are left in the corner of the slot.
Creatures do not use charges: they attack once per cooldown.

Loading a saved game brings back the charges that were missing and the time to
the next one (abilities without charges are ready after loading). Online, host
and guest each count a guest's charges by the same rules, a guest that joins
gets the host's count, and who comes back from the dead has all of them.

Who it reaches:

| target | reaches |
|---|---|
| `self` | the caster |
| `aimed` | the first one along the crosshair, up to the range; walls stop it |
| `area` | everyone within the radius of the caster |
| `area_at_aim` | everyone within the radius of where the crosshair lands (a wall, or the range) |
| `cone` | everyone in front of the caster within the radius and `angle` degrees wide (a sweep; with `move dash`, a lunge: it reaches the dash's length further) |

With a **speed**, an `aimed` or `area_at_aim` ability flies instead of taking
effect at once: from the caster's hand toward what the crosshair is on,
falling by its `arc`. It takes effect on the first one it meets (not of the
caster's own side) or where it meets the world; an area one goes off there,
or where its flight ends. Flying things can be side-stepped.

Nothing an ability does reaches the caster's own side (the same `team.*` tag).

**Explosions.** `falloff` makes an area's damage fall off from its centre to
its edge (`falloff 0.25`: a quarter at the edge). `force` throws what has a
body away from where it goes off -- props and crates, the dead, the player
(not the one who set it off) -- at that speed (m/s) at its centre, none at its
edge; people near its centre are knocked down (within its whole radius at
force 20, less below), and a `zone` with a force throws again on every pulse.
Below 0 it pulls in instead (a vortex). `shake` shakes the camera of those
near it, fully within its radius and less out to four times as far. Its look
is its effects: the built-in `explosive_hit` / `explosion` is a fireball, a
shockwave, smoke, debris and dust (docs/systems/EFFECTS.md).

Scripts and logic graphs set one off anywhere -- a barrel, a mine, a charge:
**Explode** / `explode(position, radius, damage, force, effect, by)` hurts
everyone within the radius (a quarter at its edge, as `by`'s), throws, knocks
down, shakes and shows `effect` (none: the built-in `explosion`); **Shake
Camera** / `shake_camera(strength)` shakes the camera alone. A native script
asks `get_setting("engine.explosions")` first.

The cost is paid when the ability goes off, not when the cast starts, and a
cast that is broken costs nothing and starts no cooldown.

## Giving the player abilities

Add **Inspector > Gameplay Components > Ability Bar** to the Player and pick an
ability for each key. In Play, the bar shows along the bottom of the view:
the key, the name, a dark sweep and the seconds left while it cools down, and
a bar above it for a cast or a channel in progress. A HUD document that shows
the slots itself (a `slots` grid bound to `player.abilities`,
docs/systems/GAME_UI.md) replaces it.

**Slots and known abilities.** The bar's **Slots** (0: 8) limits how many
abilities are on keys. An ability learned beyond them is still *known*: the
player puts it in a slot on an abilities screen -- a `slots` grid bound to
`player.known_abilities`, another to `player.abilities`, and the **Equip
Ability** node (Entity, Known: the known grid's selected cell, Slot: the slot
clicked). Equipping an ability already on the bar swaps the two; one taken off
keeps cooling down while it rests.

| Node | |
|---|---|
| **Equip Ability** (Entity, Known, Slot) | Equipped: false for an empty cell, a slot past the bar, or while casting |

In third person (with a Camera Rig) abilities and weapons leave the player's
chest towards what the crosshair is on.

## Skill trees: abilities to learn

A skill tree is data too: one `.skilltree` file holds the whole tree, one `skill`
block per skill, in their order (`skill` blocks in `.items` files work as well).
Skills cost skill points (one per level gained: XP from **Grant XP**).

```
skill frost
  name Frost Nova
  tree hero              # the tree it belongs to (without this line: "default")
  cost 1                 # skill points
  unlocks frost_nova     # an ability given when learned: into the next free slot, else known
  about Ability: a freezing burst around you.   # what it does (a drawn tree shows it)
  pos 2 1                # its place in a drawn tree: column, row (leave out: placed by what it needs)
end

skill tough
  name Toughness
  tree hero
  cost 1
  requires frost         # learned first (one line each)
  grant Health 25        # raises the attribute's maximum (and the value)
  tag perk.tough         # a gameplay tag the player gets
end
```

The Items editor lists the skills of the file on the left, each with its form.

**Passives and bonus stats.** `grant` raises an attribute for good; a few
attributes are read by the engine's systems when the player has them, and a
`grant`, a gear `mod` or a `self` effect on one adds it (from 0) -- no setup:

| Bonus stat | |
|---|---|
| `MoveSpeed` | % faster walking, running, crouching, swimming (and NPCs) |
| `Damage` | % more damage from guns and abilities |
| `CooldownReduction` | % shorter ability cooldowns (at most 75) |
| `ReloadSpeed` | % faster reloads |
| `HealthRegen` | health a second, while alive |
| `ManaRegen` | Mana a second, while alive (a game that has Mana) |
| `ExtraJumps` | jumps in mid-air |
| `WeaponDamage` | % more damage from guns and melee only (on top of `Damage`) |
| `AbilityDamage` | % more damage from abilities only (on top of `Damage`) |
| `WeaponHandling` | % less spread and recoil (at most 60) |
| `resist.<type>` | a share of that damage type taken off (0.25: a quarter; above 1 immune; below 0 a weakness: more) |

`grant MoveSpeed 10` is +10% move speed for good; `self Damage 30 8` is +30%
damage for 8 seconds. Cast again while it lasts, a buff starts its time again
rather than stacking; when it ends it takes back exactly what it gave (a stat
at its limit is not pushed below where it was).

The dead (Health 0) and the stunned (`status.stunned`) cannot cast, and a
stun interrupts a wind-up or a channel. Letting go of a channel ends it at
once, without one more pulse. A skill that costs points needs a progression
(levels, points) on the entity. A UI shows them as `{player.MoveSpeed}` (0 until raised).

| Node | |
|---|---|
| **Set Skill Tree** (Entity, Tree) | gives the entity the tree (and a progression: levels, points) -- e.g. on Begin Play |
| **Unlock Skill** (Entity, Skill) | learns it: needs its `requires` and the points; applies grants and tags; its abilities go on the bar |
| **Add Skill Points** (Entity, Points) | |
| **Skill State** (Entity, Skill) | Learned, Can Learn |
| **Skill Points** (Entity) | |

A skill-tree screen draws the tree with a `skilltree` widget: a box per skill,
a line to each skill it needs, learned ones gold and ones that can be learned
now bright; a click on one is the button `learn_<skill id>`
(docs/systems/GAME_UI.md). A screen of buttons works too:
`text="{skill.frost}" enabled=skill.frost.can`. The tree, what is learned and
the points are saved with the game.

## Statuses, zones and perks

Abilities can put **statuses** on who they reach (`inflict`) or on the caster
(`self_status`) -- a burn that stacks and flares up, a slow that becomes a
freeze, a shield, a stun -- leave their area behind as a **zone**, and carry
**labels** that a character's **perks** look for ("when a `close` ability hits,
set them burning"). All of it is data a game arranges as its own system:
docs/systems/STATUSES_AND_PERKS.md.

## Physical ability objects

Open an ability in the Items editor and expand **Physical object**. Select a project-relative scene prefab by entering its path. Create the prefab with **Save as Prefab** in the menu of an object in the hierarchy, or drag the object into a folder of the Asset Browser. Everything it has travels with it: its children, meshes, colliders, scripts, NPC settings and gameplay components such as Attributes, Combat Actor, Weapon or Mortal.

| Ability field | Behaviour |
|---|---|
| `spawn_prefab assets/prefabs/barrier.prefab` | Places a fresh prefab at the point where the ability resolves. Its local +Z faces the horizontal cast direction. Flying abilities deploy on impact. Channels deploy on each fire pulse. |
| `spawn_offset 2 0.25` | Adds two metres forward and 0.25 metres up to the placement. Both offsets default to zero. A prefab with a floor-level root works with `target area_at_aim` on walkable terrain. |
| `spawn_lifetime 15` | Removes the object and its physics bodies after 15 seconds of play. Zero keeps it until destruction, owner removal or scene exit. |
| `spawn_limit 2` | Keeps the two newest instances of this ability per caster. Zero allows any number. |
| `spawn_health 60` | Gives the root 60 HP in place of the Health that the prefab has. Omit it to keep that one. A prefab without Health is indestructible. |
| `spawn_hurtbox 0.53 0.42` | Gives the root a spherical combat target of radius 0.53 m centred 0.42 m above the root. Place the hurtbox on the visible target surface so a weapon ray can reach it. Use prefab colliders for its physical shape. |

Use an NPC Agent with target name `$hostile` to acquire the nearest living combatant on another tagged team within sight range. Summons are on their caster’s side: its `team.*` tag takes the place of the prefab’s own. Give the agent an attack ability from the project. Set movement speed to zero for a stationary turret or give it a speed and walkable navigation geometry for a mobile minion. The `ability.spawned` event identifies the caster, the new root and the casting ability.

At zero health the whole object is removed. One with the **Mortal** component dies like an enemy of the scene instead: it drops its loot and lies there for its corpse time.

In multiplayer the host owns placement, damage, AI and expiry. Guests instantiate the matching local prefab and receive the host’s poses. Both installations need the same prefab assets.

The [copyable examples](../../examples/ability-objects/assets) include a solid barrier, a stationary sentry and a mobile wisp. Merge the example `assets` directory into a project and add `example_barrier`, `example_turret` or `example_minion` to an Ability Bar. The examples also ship in the engine package under `examples/ability-objects`.

## For effects, sounds and scripts

Each stage is a gameplay event with the ability's id as its parameter:
`ability.cast` (the wind-up starts), `ability.fire` (it goes off; the value is
how many it reached), `ability.hit` (one per target, with the damage dealt),
`ability.interrupted` and `ability.end`. Logic scripts receive them like any
other gameplay event.

Play shows each stage as an effect named after the ability's `vfx`: a wind-up
at the hand while it is cast, the cast, a beam or a trail while it flies, and
where it lands -- or, without effects of its own, the built-in ones for its
damage type (docs/systems/EFFECTS.md). Creatures attack with abilities too
(docs/systems/CREATURES_AI.md).

The rules are `engine/core/ecs/gameplay_ability_cast.h` (`step_ability_bar`),
checked by `tools/gameplay_check`.
