# Effects: what guns, abilities and attacks look like

Muzzle flashes, tracers, sparks and dust where rounds land, a fireball's trail,
a grenade's blast, a creature's wind-up: all are **particles from effects**,
drawn in Play with the scene's particle emitters. An effect is data: one
`.effect` file for each (docs/systems/WEAPONS_AND_GEAR.md; `effect` blocks in older
`.items` files work too). The engine has a built-in set, so
every gun and ability looks like something with no data at all; a project
replaces any of them by writing an effect with the same name.

## An effect

```
effect spit_trail
  # layer <name>, then keys and values in any order
  layer glob   rate 140 life 0.08 0.14 size 0.42 0.18 color 1 3 0.5 1 to 0.4 1.2 0.2 0
  layer drips  rate 50 life 0.4 0.7 speed 0.2 1 dir any size 0.08 0.03 color 0.25 0.6 0.1 0.9 blend gravity 7
  layer fume   rate 20 life 0.5 1 speed 0.1 0.4 dir any size 0.25 0.7 color 0.35 0.6 0.2 0.35 blend gravity -0.4
end
```

| Key | |
|---|---|
| `count N` | a burst of N when the effect starts |
| `rate N` | N a second while it streams (a trail: along the path flown) |
| `path N` | N a metre along a line to the effect's reach (a beam) |
| `life a [b]` | seconds, random between a and b |
| `speed a [b]` | metres a second |
| `dir along / back / normal / up / any / out / in` | which way: along the shot or flight (default), back, off the surface hit, up, every way, away from the effect's point, towards it |
| `spread deg` | a cone round that way (180: every way) |
| `size a [b]` | width at birth, at death |
| `color r g b a`, `to r g b a` | at birth (above 1 glows, and blooms) and at death (default: the same, clear); up to three `to`s: the colours it passes through, evenly over its life -- white-hot, orange, smoke, gone |
| `add` / `blend` | adds light (fire, sparks: the default) or covers what is behind (smoke, dust, blood) |
| `gravity g` | falls (below 0: rises) |
| `drag d` | slows by this share a second |
| `streak k` | stretched along its motion, length speed x k (sparks, tracers) |
| `jitter r` | born up to r metres from the point |
| `ring r` | born on a level ring of radius r, moving outward (a nova) |
| `sphere r` | born on a sphere of radius r, moving outward (`dir in`: inward, an implosion); a burst spreads evenly over it |
| `ease out / in` | how its size grows: fast, then slow (a fireball, a shockwave), or slow, then fast (default: evenly) |
| `flat` | lies flat on the surface it came off (the ground) instead of facing the eye: a shockwave ring on the ground, a scorch |
| `delay s` | starts s seconds later (a blast's smoke after its flash) |
| `spin a [b]` | turns as it faces the eye, a to b degrees a second, either way at random: tumbling smoke, debris, leaves |
| `turbulence t [f]` | pushed about by swirling air of strength t (m/s²); f swirls a metre (default 1): flickering flame, drifting smoke, motes |
| `bounce b` | stops at the surface it came off (the ground under an impact or a blast) and bounces with b of its speed; `bounce 0` lands and slides to a stop |
| `fade_in f` | fades in over the first f of its life (0..1), so a puff does not pop into view |
| `inherit k` | in a stream, keeps k of the emitter's velocity: a trail that follows a fast fireball instead of hanging in the air |
| `orbit w` | swept round the effect's point (about its normal: up on the ground), w degrees a second: a vortex, a tornado, a magic circle |
| `attract a` | pulled towards the effect's point at a m/s² (below 0: pushed away): a singularity, a gathering charge |
| `box x [y z]` | born anywhere in a box of these half-sizes round the point: rain over an area, a field of motes |
| `on_death <effect>` | each particle sets that effect off where it dies, heading the way it flew (a sub-emitter): fireworks, embers that leave smoke, drops that splash |
| `reach` | lives until it has travelled to the effect's reach (a tracer round) |
| `shape glow / smoke / soft / orb / shell / fire / ring` | how it is drawn: a hot core, a ragged puff, a soft disc, a lit ball (an orb, a sun; covering: a solid sphere lit from above), a hollow sphere bright at its rim (a shockwave, a bubble, a shield), a turbulent flame (hot tongues, darker edges), a thin ring (with `flat`: a shockwave on the ground) -- default: light-adding ones glow, covering ones are smoke, streaked ones soft |
| `shape flare / lightning / shard / wisp` | more shapes: a hot point with a four-armed star (glints, sparkles); a jagged crackling line along the particle -- with `streak`, along its motion -- (electricity, arcs); a crisp crystal with a lit and a dark facet (ice, glass, gems); a thin wavering tendril (magic, steam, spirits) |
| `collide [b] [die]` | meets the level (the static world, by ray against the physics scene): bounces with b of its speed (default 0.3; 0 lands and slides), or with `die` dies where it hits. Unlike `bounce`, which knows only the surface the effect came off, this works on any wall, step or slope: sparks off a corridor, debris down stairs, rain on a roof. Up to 2000 rays a frame, shared round in turn, so very large counts still cost the same |
| `on_hit <effect>` | sets that effect off where it first hits the level (turns `collide` on): drops that splash, sparks that leave scorch, shells that clink |
| `trail s` | each particle drags a tail of where it was over the last s seconds, narrowing and fading to nothing: comet sparks, tracers that bend with gravity, embers |
| `ribbon` | the particles are not drawn one by one: they are the points of one strip, in the order they were born. A burst (with `ring`: a band, a shockwave wall) makes one strip; a stream (a sword's swing, a dash, a missile) carries on its strip from frame to frame. The strip turns to face the eye along its length; with `flat` it lies on the surface (skid marks, a scorch line). Width and colour follow each point's `size` and colour, so it can taper and fade along its length |
| `tile m` | a ribbon's or trail's image repeats every m metres instead of stretching once along it (energy that does not smear as the strip grows) |
| `texture <file> [cols rows [frames]]` | drawn as an image instead of a shape: a png in the project, or a sheet of `cols` x `rows` frames (a flipbook: fire, explosions, magic), played over the particle's life; on a ribbon or trail, across x and along y. The shape still applies its soft edge to strips |
| `fps n` | plays the sheet at n frames a second, looping, instead of once over its life |
| `random_frame` | each particle shows one frame at random (a sheet of variations: debris, leaves, smoke puffs) -- with `fps`, starts there |
| `motion <file> [strength]` | the sheet's motion vectors (same layout; red and green: where each pixel moves to by the next frame, 0.5 still, scaled by strength in frame widths, default 1). Frames are bent towards each other as they blend, so 16 frames move as smoothly as 64 -- the technique film and AAA effects use |

Covering smoke (`blend`, shape `smoke`) is lit by the scene's sun: brighter on
the side facing it, the ambient light in its shadow, a little light through its
thin edges, and darker at night. Up to six `to` colours can be given.

Images: the effects' textures are packed into one atlas the first time each is
used (a png, any size; it is loaded once and kept). A sheet is read row by row
from the top left. Colours above 1 in `color` brighten an image's own colours
(it glows and blooms); alpha is its own times the particle's.

Once in a block, `light r g b intensity range life` lights the surroundings
for `life` seconds, fading -- a muzzle flash, a blast. In a stream (a flying
fireball) the light moves with it.

An area passes its size: distances and speeds grow with its radius over 3 m,
sizes with the square root of that. Particles fade out right in front of the
eye, so nothing fills the screen, and softly where they meet the scene, so
smoke and dust have no hard line where they sink into the ground. Smoke is
drawn as ragged, turned puffs that merge into a cloud; colours above 1 glow
and bloom.

## Spheres and explosions

A sphere of light that swells and fades -- `layer core count 1 life 0.5 size 2 7
ease out color 5 3 1.2 1 to 3 1.1 0.2 0.8 to 0.5 0.1 0.02 0 shape orb` -- a
shockwave bubble -- `shape shell` with `ease out` -- and particles born on a
sphere (`sphere 0.4 dir out`) or drawn into it (`sphere 3 dir in`: a charge, a
singularity) make round things look round. A fireball that turns to smoke is
one covering layer passing through its colours: `color 5 2.8 0.9 0.95 to 2.4
0.7 0.12 0.9 to 0.16 0.11 0.08 0.75 to 0.13 0.12 0.11 0 blend shape fire`.

The built-in `explosion` (and `explosive_hit`) puts it together: a white flash
ball, a fireball core, burning puffs turning into a smoke column, a shockwave
bubble and a ring along the ground, sparks, debris and a dust wave, and a
flash of light. An ability's `force`, `falloff` and `shake` and a script's
Explode make it one (docs/systems/ABILITIES.md).

## Which effect, when

**Guns** -- for a gun with id `shotgun`: `shotgun_muzzle` when it fires,
`shotgun_tracer` along each tracer round (`tracer` in its weapon block),
`shotgun_impact` where a round hits the world, `shotgun_hit` where it hits
someone, `shotgun_splash` where it goes into water. Each falls back to
`muzzle`, `tracer`, `impact`, `impact_actor`, `splash`.

**Water** -- `splash` where a round, a beam or something flying goes into
water, `splash_big` where a blast (an area ability, a grenade) meets it; rings
spread on the water with each (docs/systems/WORLDS_AND_WATER.md).

**Abilities** -- by the ability's `vfx` name and the stage:

| Stage | When |
|---|---|
| `<vfx>_windup` | while it is cast (its cast time), at the hand |
| `<vfx>_cast` | as it goes off |
| `<vfx>_beam` | an instant aimed one: from the hand to where it reached |
| `<vfx>_trail` | a flying one (`speed`), while it flies |
| `<vfx>_hit` | where it lands or reaches |
| `<vfx>_area` | an area round the caster |
| `<vfx>_self` | on the caster |

Each falls back to the element's built-in effect, by damage type: `fire`,
`cold`, `shock`, `poison`, `physical`, `explosive`, `magic` (anything else),
and `heal` for an ability that only restores -- `fire_trail`, `cold_area`,
`heal_self` and so on.

Creatures' attacks are abilities too (docs/systems/CREATURES_AI.md): the
same stages, at the creature.

## Example

The TestGame project's own effects (`assets/gameplay/effects.items`, or once
that is split the `.effect` files in `assets/gameplay/effects/`) give the creatures'
claw and spit their own look and the shotgun a heavier muzzle; everything
else in it uses the built-in set.

The format and the built-in set are `engine/core/vfx/effects.h` (checked by
`tools/vfx_check`); which effect each moment gets is
`editor/include/play_effects.h`.

## `.vfx` files: a stack of modules

An `effect` block is for what happens in a fight. A `.vfx` file is for an emitter
placed in the scene. It is made in the VFX Stack window (**View > VFX Stack**) and
belongs to a Particle Emitter component (`vfx_path`, with `rate_scale` to turn it up or down). It
reloads when the file changes.

| Stage | When it runs | Modules |
|---|---|---|
| Spawn | once a frame: how many particles | SpawnRate, SpawnBurst |
| Initialize | once per particle, at birth | InitLifetime, InitVelocityCone, InitSize, InitColor, InitPositionShape |
| Update | every live particle, every frame | Gravity, Drag, SizeOverLife, ColorOverLife, VelocityOverLife |

- **Order matters** and is the order in the file. The number in `MODULE.n.*` only
  groups one module's lines; it is not a position.
- The panel shows what is wrong with a stack (`validate()`), because every such
  mistake is silent in Play: an effect that is invisible, still or the wrong
  colour.
- An emitter with no file runs the default stack, which is what emitters did
  before stacks existed.
- **For code:** a module is a pure function of one particle. It may not read the
  scene or other particles, allocate, or keep state. That is what a compute
  shader can run, so a GPU version stays a transcription and not a redesign.

Code: `engine/core/vfx/vfx_graph.h`, `vfx_module.h`, `vfx_io.h`, `vfx_exec.h`.
Checks: `vfxgraph_check`, `emitter_check`.

## Looking at effects

`GWS_TEST_EFFECT=<id>[,<id>...]` (a test hook) sets those effects off in a row
7 m in front of the camera every half second during Play, to look at them
without fighting for them.
