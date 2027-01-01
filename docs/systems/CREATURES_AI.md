# Creatures: NPC agents

An entity with an **NPC Agent** (Inspector) moves and fights on its own in
Play: it patrols, notices its target, chases, fights, searches, and goes home.
Paths come from the navmesh, which every start of Play bakes from the ground as it
is then; the physics world keeps it out of trees, rocks and walls and on the ground.

**View > Show > Senses** draws in the viewport how far it sees and hears, and **Navmesh** where
it can walk (see [Debug switches](../testing/DEBUG_SWITCHES.md)).

## Settings

| | |
|---|---|
| `target_name` | who it is after (an entity's name: Player) |
| `sight_range`, `sight_fov_deg` | how far and how wide it sees -- only with nothing solid in between |
| `move_speed` | its speed chasing; it patrols, searches and goes home slower |
| `patrol_radius` | it wanders about where it started, pausing between points |
| `attack_range` | it attacks from this close (0: it never attacks) |
| `ability` | what it attacks with: the id of an ability of the project (docs/systems/ABILITIES.md) |
| `alert_radius` | others within this distance join in when it notices the target |
| `leash_radius` | it gives up a chase this far from where it started, and goes back |
| `keep_distance` | the distance it keeps while fighting; -1: a ranged one (attack range above 5) keeps 60% of its attack range, a melee one closes in |
| `hearing_range` | gunfire within this distance brings it to look |
| `behavior` | a `.behavior` file with what it does instead of the above: [Behaviors](BEHAVIORS.md) |

## Enemy types

What the creatures of one kind have in common is a file of its own: **New > Gameplay >
Enemy** in the Asset Browser (`assets/gameplay/enemies/raider.enemy`).

```
enemy raider
  name Raider
  sight 25 110            # how far, how wide
  hearing 40
  alert 20                # calls others within
  speed 4.2
  patrol 10
  leash 60
  attack raider_shot      # the ability ...
  range 18                # ... and from how far
  health 120
  stat Armor 20 100       # another attribute, and what it can rise to
  stat resist.fire 0.5
  tag team.enemy
  drops soldier           # a loot table
  corpse 5
end
```

One that fights hand to hand has `wields <weapon>`, or `moves <moveset>` with
`damage 30 physical`, and `aggression` and `defense`. `hurt 0.6 1` is the radius and height
it can be hit in, `poise` what blows use up, `keep` the distance it keeps, `hunts` its target.

Choose the **type** at the top of an object's **NPC Agent**. Change a number in the file,
and it is another for every object of the type, also in scenes that are not open. What an
object has itself stays:

- **What the AI goes by** (senses, movement, attack): a value you change on the object is its
  own from then on. The Inspector lists them; the **x** gives one back to the type. The scene
  file holds the type's name and the object's own values, nothing else. An object that
  already had other values than a new agent keeps them when it gets a type.
- **Health, attributes, tags, blade and death** are put on when the object comes into the
  running game, so they are not in the Inspector while editing. For a value of its own give
  the object the component: an **Attributes** with a Health of 400, a **Mortal** with its own
  loot. Of attributes only the ones it has count as its own; a Mortal, a Melee Fighter or a
  Combat Actor counts whole.

A file changed while the game runs changes how those on the field move and see at once; its
health is that of the ones placed from then on. Objects without a type are as they always
were. A type that is not there is red in the Inspector and in the log.

`engine/core/ecs/gameplay_enemy.h` has the fields, `gameplay_enemy_body.h` what is given in
Play, `editor/include/enemy_types.h` whose value counts. `tools/prefab_check` changes a
number in a file and looks at three objects of the type.

## Placing them while the game runs

An object with a **Spawner** (Inspector, Gameplay) places a prefab again and again:

| | |
|---|---|
| `prefab` | what it places, a `.prefab` of the project (drop it there from the Asset Browser) |
| `max alive` | so many at a time; one that dies is replaced |
| `interval (s)` | the time between two of them |
| `radius` | how far round the Spawner they appear, spread evenly and as high above the ground as it is |

A dead one goes at once, one that is **Mortal** lies there for its time first. Each one
that is asked for also sends the event `spawn.request`. Any other name than a prefab's
only sends that event, for a script of the game to act on.

Scripts and logic graphs place one themselves: `spawn_prefab(prefab, pos, yaw)`, the node
**Spawn Prefab**. What was placed while playing is gone after Stop.

## What it does

- **Noticing**: it sees the target in its sight cone with a clear line, hears
  it close by (40% of its sight range) whichever way it faces, hears gunfire
  in its hearing range, and knows where it is when it is hurt. Noticing calls
  the others within its alert radius: a camp fights together.
- **Chasing** the target -- out of sight, to where it was last seen, where it
  **searches** for a few seconds before it **goes home**. Too far from home
  (its leash) it goes back, and does not turn round at once.
- **Fighting**: a melee one closes to its attack range; a ranged one keeps its
  distance, backs away from a target that comes too close and side-steps
  while its attack recovers. It attacks only what it can see.
- **The attack** is its ability: it stands and winds up for the ability's
  cast time (its wind-up effect shows, so it can be seen coming), then the
  ability goes off from its chest at the target -- ahead of a moving target
  for something that flies. Damage, reach and effects are the ability's; it
  never hurts its own side (`team.*` tags). Something with a `speed` (a spit)
  flies and can be dodged.
- **Moving**: it steers round solid foliage and rocks ahead of it, slides
  along what it touches, keeps apart from the others, and follows the ground.
  Hurt, it staggers back for a moment. Its paths are on the navmesh baked at
  Play: the terrain and the tops of box colliders, with the ground under a
  wall (a box collider taller than a step) and an agent's width round it left
  out -- paths go round buildings and through their doorways, not through
  their walls. Up to 35 cm higher or lower it walks on as it is.
- **What moves, the navmesh follows**: a door that is shut, a house that a player builds, a crate
  that was pushed. The ground a box leaves is free at once; where it comes to rest, the ground is
  closed a quarter of a second later, and whoever was on a way through there looks for another.
  Where no way is left, an agent goes as near as it can -- to the shut door -- and on when it
  opens. This is for **box** colliders; triggers and whoever walks by itself never close anything.
- **Statuses** (docs/systems/STATUSES_AND_PERKS.md): `status.stunned` -- it
  does nothing (no moving, turning or attacking); `status.disarmed` -- it
  does not attack; a player with
  `status.hidden` is not seen or hunted. `MoveSpeed` (a slow) changes its pace.

Paths are not asked for every frame by everyone at once: agents' route
requests are spread over frames and a failed one waits before it tries again;
for a goal the agent cannot reach, it looks at no more than 4000 places of the navmesh
for the one nearest to it, and not again for two seconds or until the ground has changed.

Round boxes the ground is cut into tiles of 8 m with cells of 25 cm, on another thread: 400 tiles
take 35 ms, the few that a door touches a fifth of a millisecond. At the start of Play it is cut round
all boxes, up to 2000 tiles -- where there are more, round the ones nearest to the agents. The others
keep the whole triangles the bake left out, until something moves there.

A world of dozens of agents is cheap: an agent looks along its line of sight
only when the target is in its sight range or it is chasing, and finding a
path looks only at the navmesh near its ends (a grid over the mesh) -- 84
agents on a 1024 m world take under 2 ms a frame. A large map costs little as
well. A terrain stays a grid of heights in the navmesh, so 16 km of ground (eight
million triangles) with 10,000 houses are baked in 0.2 s, and a search only
touches the triangles it looks at.

```
ability claw
  name Claw
  cooldown 1.4
  cast 0.45           # the wind-up
  target aimed
  range 3
  damage 9 physical
  vfx claw            # its effects: claw_windup, claw_cast ... (docs/systems/EFFECTS.md)
end
```

For the player to be hit, it needs a hurtbox: a **Combat Actor** on the
player (Inspector > Gameplay Components). The HUD shows a red arc toward
where a hit came from.

Without `ability`, the agent uses its AbilitySet slot `ability_index` at once
(no wind-up), as before.

**A body**: a rigged model on the agent, or on a child of it, driven by
gameplay plays the agent's idle, walk, run, aim, fire, hit and death clips; a
gun held at its hand fires with it, and the attack leaves the gun's `muzzle`
bone (docs/systems/CHARACTERS.md). An ability with a `spread` misses at
range. Its spine, chest and head turn toward the target it sees -- the gun
points at it, above or below -- and, hunting, its head toward where it last
saw one ("Looking and aiming").

The rules are `editor/include/npc_agents.h`, checked by
`tools/npcagent_check`.
