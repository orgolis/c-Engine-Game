# Foliage: trees, bushes, grass and rocks

A terrain's **Foliage** (Inspector, on the terrain) holds layers. Each says
what grows -- a grown conifer or broadleaf tree, a bush, grass, a rock, or a
model file -- how big (`Size` is the height at scale 1; each instance gets a
scale between the layer's smallest and largest), how many per 100 m², and
where: a placement rule (height, slope, noise), a painted texture layer, and a
density mask painted with the brush. The same settings on the same ground
always grow the same forest.

## Solid in Play

Each layer has **Solid**: in Play, solid foliage stops the player, rounds,
thrown and flying things, line of sight, and creatures (they steer round it).

- **By kind** (the default): trees, rocks and model files are solid, grass
  and bushes are not.
- **Yes / No**: for any layer.

A tree is solid at its trunk (an upright capsule, from the ground to about
half its height), a rock as a whole. The shapes are built from the layer when
Play starts.

To keep a path, a doorway or a camp clear, paint the layer's density mask
there.

**Rocks** (0.9.4) are grown too: a lumpy ball cut by planes into the flat faces
and sharp edges of broken stone, drawn faceted, four shapes, lighter far away.
**Bushes** are stems from the ground under a dome of leaves, four shapes, the
leaves fading near the camera like a tree's (from 1.1 m). Both fill the frame the
spheres they replace did, so a rock's collider still fits it. Before 0.9.4 both
were plain spheres.

A layer can name a **Material** (a `.mat`, Inspector or drag one from the Asset
Browser): its surface -- a rock's stone, the leaves of a tree or a bush, grass
blades -- takes it instead of the layer's colour (a trunk keeps its colour). A
rock's UVs are a texture per unit of its size. In the scene file it is a fourth
`|`-field after the mask, written only when set.

Grass grows in clumps of curved blades of different heights, in three shades
of the layer's colour; the blades sway in the wind, gusts rolling across a
field. Nearer than 45% of the draw distance a clump is full, farther a lighter
one; past 60% the clumps thin out. Nothing grows under water when a world is
built (docs/systems/WORLDS_AND_WATER.md).

### Wind (0.9.13)

Everything that grows moves in the wind, not only grass. Trees and bushes lean
with it, more toward their tops (a trunk stays rooted); their leaves flutter on
top of the lean, each in its own rhythm. Gusts roll across the land, so a field
and the trees beside it move together.

The wind is the scene's: Scene settings -> Atmosphere -> **Wind** gives its
direction (x, z; the same wind the fog's wisps drift in), **Foliage sway**
(0 still, 1 a breeze, 3 a storm) and **Gusts** (0 steady, 2 squally). The scene
file keeps it on a `WIND=<sway>,<gusts>` line.

A script takes the wind over for a while with
`set_wind(ctx, x, z, strength, gusts)` (a storm rolling in) and hands it back
to the scene with a negative strength.

### Pushing grass aside (0.9.13)

In Play, grass bends away from whoever walks through it: the player and every
NPC agent, by themselves. A script adds more with
`foliage_push(ctx, pos, radius, seconds)` (a blast, a landing ship, a
helicopter's downwash); its push fades over its seconds. Up to 16 pushers act
at once, the nearest to the player first.

A grown tree is drawn in full out to 40% of its layer's draw distance, a
lighter model of it out to 90%, and past that a simple crown on a trunk --
the far forest keeps its shape. Grass in the test game is drawn to 120 m.

A tree's leaves **fade out near the camera** -- a dither from 2 m, gone by
0.9 m -- so walking through low branches does not fill the view with leaves or
cut through the gun in hand; they still cast their shadows. Trunks stay (they
are solid: the camera never gets inside one). The same is any material's
`NEAR_FADE=<metres>` (in a `.mat`; 0, the default: never).

Trees cast shadows -- and break the sun into light shafts (Volumetric light,
Render Settings) -- from a **directional light** that casts shadows: put a
Light (Directional, Cast Shadow) on the scene's sun. A scene without one is lit
by a fallback sun with no shadows at all.

Placement is `engine/scene/include/foliage.h` (`scatter_foliage`,
`foliage_collider`), checked by `tools/terrainbrush_check`; the solid shapes
go into Play's physics world in `editor/src/scene_playback_manager.cpp`.
