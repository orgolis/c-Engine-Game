# Foliage: trees, bushes, grass and rocks

A terrain's **Foliage** (Inspector, on the terrain) holds layers. Each says
what grows -- a grown conifer or broadleaf tree, a bush, grass, a rock, or a
model file -- how big (`Size` is the height at scale 1; each instance gets a
scale between the layer's smallest and largest), how many per 100 m², and
where: a placement rule (height, slope, noise), a painted texture layer, and a
density mask painted with the brush. The same settings on the same ground
always grow the same forest.

## How a layer grows (0.9.18)

Under **How it grows** on a layer:

- **Groves** (-1..1). Above 0 the layer gathers into groves with open ground
  between them; at 1 nearly all of it stands in groves. The layer keeps about its
  density over the whole ground, so the groves themselves are denser. Below 0 it
  grows in the gaps instead. Layers with the same **grove seed** share one pattern:
  ferns and mushrooms under the conifers (positive), a meadow of flowers in their
  clearings (negative). Seed 0 is the layer's own seed.
- **Grove size**: about how wide a grove is, in world units.
- **Old in the middle** (0..1): instances deep in a grove are larger, those at its
  edge smaller, as a stand of trees grows outward.
- **Lean** (degrees): a random tilt from straight up, at most this much; most
  instances lean far less.
- **Width** and **Width varies**: how wide an instance is against its height, and
  how much that differs between instances. With one tree kind this gives narrow
  poplars and wide oaks from the same broadleaf grower. Keep width between about
  0.5 and 1.7: lighting and wind treat the shape as evenly scaled.

All of these go through the instance's matrix, so the classic, GPU and voxel paths
all see them. A tree's solid trunk grows with its width. In the scene file they
are seven numbers after `solid`, written only when not at their defaults, so older
scenes load unchanged.

### A tree layer's crown (0.9.19)

Under **How it grows**, **Crown** on a conifer or broadleaf layer changes how
the tree branches, not only its proportions:

- **Branch angle** (0.2..2): below 1 the limbs and branches reach up into a
  narrow, columnar crown (poplar, cypress); above 1 they reach out into a wide,
  spreading one (oak, acacia).
- **Droop** (0..1): limbs and branches bend down; at 1 the tree weeps (willow).
  On a conifer the whorls hang (an old spruce).
- **Crown starts** (0.3..2.5): how high the crown begins; above 1 a longer bare
  trunk.

Each distinct crown (values rounded to 0.05) is grown, uploaded and baked into
far voxels once, when a layer first asks for it, and shared by every layer with
that crown. It is grown beside the picture: the plants of the layer appear when it is there, and the
log says how long that took. What takes long in it, the bake of the far trees (2 to 3 s of
one core), is kept in a file and read the next time ([below](#tree-files)). The editor's sliders
take the new value when let go, not at every step. At most 32 crowns per session:
past that a layer draws with its kind's own (restart the editor to start over). The default values grow exactly the
kind's own trees. In the scene file the crown is three numbers after the growth
numbers, written only when not at their defaults.

- **Leaves** (0.5..2, 0.9.20): how full the crown is. Above 1 every branch
  carries more and slightly larger leaf clusters (a conifer: more needle sprays);
  below 1 a sparse crown. It is part of the crown's key, so it is grown and baked
  like the other three; in the scene file a fourth crown number, written only when
  not 1.

## Bark material (0.9.20)

A conifer, broadleaf or bush layer can take a **Bark material** (a `.mat`, after
**Material**), drawn on its trunk, limbs and branches with its albedo, normal and
roughness/AO maps. Empty: the plain `color_b` bark, as before. The grower lays
bark UVs by length (u around the wood, v along it, one repeat per circumference),
so a texture keeps its proportions on a long trunk and a thin twig alike, and the
tree's tangents follow those UVs so a normal map lights correctly. Use `UV_SCALE`
in the `.mat` to make the pattern finer or coarser. Far voxel trees keep the
plain bark colour. In the scene file it is the sixth `|` field, after the leaf
material.

## Bark faces outward (0.9.19)

Before 0.9.19 the grower wound tree and bush wood inside out, so with back faces
culled a trunk showed its far inner side, dark and wrong. The winding is fixed
(and checked in `foliage_check`); far voxels are rebaked.

## The sun's shadow map under ray tracing (0.9.19)

With ray tracing on, GPU foliage gets its sun shadows from the shadow map (see
below). That map now covers half the render settings' shadow distance around the
view (between 30 and 160 m), shifted ahead of the camera, and snapped to texels
so it does not shimmer as the camera turns. The depth bias stays in metres however
far the map reaches. On a GPU that can ray trace the map is 4096 texels (2048
elsewhere); with ray tracing off it keeps its old 30 m reach.
Small plants cast into the wide map only near the camera: an instance with
bounding radius r casts within max(30 m, 25 r) (a grass clump about 30 m, a tree
well over 100 m), since a small plant's far shadow is too small to see
(`GpuInstances::set_shadow_reach`). Even so the wider map costs shadow time: at a
shadow distance of 1000 the pass went from about 0.7 to 5.3 ms on an RTX 3060 at
the TestGame spawn; a shorter shadow distance in the render settings costs less.

## Shadows of GPU foliage under ray tracing (0.9.18)

GPU-instanced foliage is not in the ray-tracing acceleration structure. Since 0.9.14,
with ray tracing on and `FOLIAGE_PATH=gpu`, trees and grass therefore cast no
shadow. The foliage is still drawn into the sun's shadow map, so when a frame has
GPU foliage the lighting pass now tests the sun against both the traced ray and the
shadow map (with contact shadows), and takes the darker. Point and spot lights
still do not see GPU foliage under ray tracing.

## Solid in Play

Each layer has **Solid**: in Play, solid foliage stops the player, rounds,
thrown and flying things, line of sight, and creatures (they steer round it).

- **By kind** (the default): trees, rocks and model files are solid, grass
  and bushes are not.
- **Yes / No**: for any layer.

A tree is solid at its trunk (an upright capsule, from the ground to about
half its height), a rock as a whole. The shapes are built from the layer when
Play starts; on a large map those far away come [while it runs](MODELS_AND_COLLIDERS.md#play-on-a-large-map).

To keep a path, a doorway or a camp clear, paint the layer's density mask
there. A mask has 128 x 128 dots over the terrain. **Where it grows, Painted density**
gives a layer up to 2,048 x 2,048: on a terrain of 4 km a dot is then 2 m wide and not
32. A `.mask` file from another program can have any square size up to that, one byte a
dot. One that is not square is refused with an error in the log, and the layer grows
everywhere.

A layer has at most 1,000,000 plants on one terrain. Where more would grow they are
thinned out evenly, and the Inspector says how many are left.

Plants are placed in cells of 32 m, and only around the camera: each layer as far as it is
drawn, and a little further. That happens in regions of 4 to 16 cells a side, on
threads beside the picture, the nearest first and what is ahead before what is behind, so a
picture never waits for plants. What is left far behind is dropped again. A brush shows in the
same frame: the cells it touched are placed anew at once, and only for the layers that depend on what
changed. When all of the ground or a layer's settings change, the plants of before stay until their
region is done. A plant stands where it stood when all of them were placed at once, to the last bit.

How far a layer is thinned out depends on how many would grow on the whole terrain. They are
counted beside the picture too. Until that is done the share is a guess from 256 cells, so a layer of
that size can change a little once, some moments after a scene has been opened. The Inspector counts all
plants while it shows a terrain's foliage, and says "counting" until it has.

For code: `foliage_regions.h` has the regions, and `plants_in` gives the plants of a rectangle, now, wherever
the camera is. `FoliageComponent::Scatter` still places everything at once, which takes seconds
and hundreds of megabytes on a large map. `GWS_LOAD_AT_ONCE=1` draws from that, to compare.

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
to the scene with a negative strength. In a logic graph: **Set Wind**.

### Pushing grass aside (0.9.13)

In Play, grass bends away from whoever walks through it: the player and every
NPC agent, by themselves. A script adds more with
`foliage_push(ctx, pos, radius, seconds)` (a blast, a landing ship, a
helicopter's downwash); its push fades over its seconds. Up to 16 pushers act
at once, the nearest to the player first. In a logic graph: **Push Grass Aside**.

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
`foliage_collider`) and `foliage_regions.h`, checked by `tools/terrainbrush_check`; the solid shapes
go into Play's physics world in `editor/src/scene_playback_manager.cpp`.

## GPU foliage (0.9.14)

With **GPU foliage** on (Graphics settings, or `FOLIAGE_PATH=gpu` in the
render settings; it takes effect on the next start), trees, bushes, grass and
rocks are no longer sent as one draw per plant. Neighbouring plants go to the
card in stretches of up to 256 (`FoliageScatter::Node`), once, when they can
first be seen, and stay there. Every frame the processor leaves out whole
squares of the map that are too far, beside the picture or
[behind something](../architecture/HZB_OCCLUSION_CULLING.md); of the rest a compute pass culls each plant
against the camera, the sun's shadow view and last frame's depth, picks its
level of detail, thins it with distance, and writes the lists the G-buffer
and shadow passes draw with a few dozen indirect draws. In a dense forest
this takes foliage from several milliseconds of CPU time to about 0.15 ms.
It looks the same as before. Model layers are drawn the classic way either
way.

What a layer looks like (its materials, meshes and levels of detail) is worked
out when something about it changes, not every frame. On a map with 51 layers
that alone was a third of the time.

The engine side is generic: `GpuInstances`
(`engine/renderer/gpu/vulkan/vulkan_gpu_instances.h`) takes buckets (a mesh,
its tier, a material), prototypes (LODs listing buckets, a bounding sphere
and box, a draw distance) and batches of instances, and any renderer can
feed it. `VulkanGBuffer::draw_gpu_instances` and
`VulkanShadowMap::draw_gpu_instances` draw its lists. The shaders are
`tools/gpu_instances_cull.comp`, `tools/shadow_caster_instances.vert` and
`tools/gbuffer_scene_instanced.vert` built with `-DGWS_GPU_INSTANCES`.

For measuring: `GWS_TEST_FOLIAGE_STATS=<file.csv>` writes per-frame foliage
CPU time, G-buffer and shadow GPU time, instances and draws;
`GWS_TEST_FOLIAGE_DENSITY=<x>` scales the test forest; `GWS_TEST_FOLIAGE=overview|eye` frames it from 20 m up or just over the canopy.

## Trees as parts on a skeleton (0.9.14)

A grown tree is now an *assembly* (`engine/scene/include/tree_mesh.h`):
a skeleton of bones (trunk, limbs, branches), the wood of trunk and limbs
as one mesh per detail with a bone per vertex, and a list of *placements*,
each putting a shared part mesh on a bone. Broadleaf parts are 4 whole
branches with their twigs and leaves; conifer parts are 8 branch shapes (4
height classes) and the leader. Every tree of a kind uses the same parts,
and places each part the same number of times, so the GPU path draws one
part for every tree with a single indirect draw (`GpuInstances::Bucket`
`repeat` and `placement_offset`; the placements live in one GPU buffer set
by `set_placements`, and each instance names its first placement).

On the GPU path there are now 16 tree shapes per kind (was 3) for about the
same memory: only the trunk-and-limbs wood is per shape. The shadow map
draws the middle-distance parts even close up (`Lod::kShadowOnly`): half the
geometry, and a shadow can't tell. The classic path bakes the same
assemblies into whole meshes (`generate_*_tree`) and keeps 3 shapes.

### Bone wind (0.9.14)

On the GPU path the tree's bones bend, and everything on them follows: a
point on a branch turns about the branch's foot (more toward its tip), then
about its limb's foot, then the trunk's -- so twigs swing with their branch
and branches with the limb. The trunk wood carries its bone in each vertex
(tangent w = 8 + bone); a placed part takes its placement's bone. Each
stiffness group (trunk, limb, branch) has its own reach and rhythm, and each
bone its own phase, so no two trees move in step. Gusts are the same rolling
wave the grass uses, so fields and trees still move together. Leaves keep
their 0.9.13 flutter on top.

- **Pushers** (`foliage_push`, and what walks through foliage) turn the bones
  near them away: a pushed tree bends, a blast bends the trees round it.
  Bushes (no bones) part round pushers too, on both paths.
- **Shadows** bend with the same bones.
- **Tree stiffness:** Scene settings -> Atmosphere -> Wind (0.5 supple .. 2
  stiff; saved in the scene as the third `WIND=` value).
- The bend is computed in the vertex shader from the wind and pushers of
  this frame (`GpuInstances::set_deform_frame`, bones from `set_bones`):
  there is no spring state, so a tree does not swing back after a push ends,
  it straightens with it. The classic path keeps the 0.9.13 sway.
  All three shaders that need it (near trees, shadows, voxel bricks) include
  `tools/foliage_bend.glsl`.
- **Only pushers that can reach a tree** are worked out for it. `set_bones`
  finds how far bones get from a tree's foot, and a pusher further away than
  that plus its own radius is skipped. Before, every corner of every tree in
  view went through all 16. In the test game's Coop Expedition, looking at the
  middle of the map, geometry went from 8.2 to 4.6 ms and shadows from 2.9 to
  1.5 ms on an RTX 3060, with the same picture.

## Far trees as voxels: the bake (0.9.14)

The groundwork for drawing distant forests as voxels instead of triangles.
`engine/scene/include/foliage_voxels.h` bakes a grown tree (its assembly at
rest, full detail) into a hierarchy of voxel bricks. The drawing came in
(0.9.15, below).

- **Levels:** level 0 has 64 voxels across the tree's largest side (the
  foliage renderer's bake; the function's default is 32); each
  level up doubles the voxel size, until one 4x4x4 brick holds the tree.
- **Bricks:** 4x4x4 voxels with a 64-bit mask of the filled ones, the bone
  the brick follows (so far trees can sway with the same bones), and one
  32-bit voxel per filled bit: mean normal, how scattered the normals are,
  bark/leaf share, and two opacities.
- **Two opacities, side and top:** how much light the voxel stops crossing it
  level or upright. A conifer's flat branch layers block the view from above
  far more than from the side, and one value can't be right for both.
- **No swelling at a distance:** merging voxels makes a crown look denser
  than it is (gaps between leaves line up). Each coarser level is fitted so
  the whole tree, seen from the side and from above, covers what level 0
  covers -- within 3% on the 32 test trees.
- **The bone** of a brick is the one carrying most of what is in it, or the
  bone its contents all hang from when they span several branches.
- **Cache file:** `save_foliage_voxels` / `load_foliage_voxels`; a cut-short
  file or another format is refused.
- **Cost:** about 13 ms and 22 KB per tree (32 variants: 0.4 s, 0.7 MB).
- **Checked by** `foliage_check`: deterministic, every surface lands in a
  filled voxel, every filled voxel's parent is filled, coverage holds across
  levels (within 5%), the cache round-trips.

## Far trees as voxels: the drawing (0.9.15)

On the GPU foliage path (`FOLIAGE_PATH=gpu`), grown trees past a set
distance are drawn as their voxel bricks instead of triangles.

- **When:** a tree switches to voxels where a level-0 voxel would be about
  1 pixel across (at 1080 lines and a 45 degree view); farther out, each
  coarser level takes over where its voxels shrink to that size again. The
  switch goes by distance over the tree's world size (layer size x scale),
  so a big tree switches later. At a pixel a voxel reads as a pixel of
  canopy, not a block, so the switch is hard to see. Near trees stay
  triangles. (0.9.17: before, the layer size was left out, and voxels
  took over about 6x too near, where they showed as blurry blocks.)
- **Steps:** two bakes per variant (64 and 45 voxels across) interleave,
  so each voxel step is sqrt(2) coarser than the one before instead of 2x:
  twice as many, gentler steps. Triangle trees reach 1.5x past where a
  level-0 voxel is a pixel (`GWS_FOLIAGE_VOXEL_START=<x>`, default 1.5);
  voxels start at the step that is a pixel there.
- **Coverage:** a voxel's opacity threshold steps evenly through the brick
  (golden ratio by voxel), so holes in a crown scatter evenly instead of
  clumping into a fragmented look.
- **Stem:** the trunk and branches stay the middle mesh at voxel distance
  (a few hundred triangles); the bricks skip bark voxels. A trunk thinner
  than its voxel had a low opacity and broke into dots up the stem.
  Near trees stay triangles.
- **How it draws:** each brick is a box; the pixel shader walks the
  brick's 4x4x4 voxels along the view ray and stops at a voxel with a
  chance of its opacity (side or top, by how steep the ray is). The gaps
  in a crown stay gaps. The chance is decided once per voxel, on the tree,
  not per screen pixel, so the holes move with the canopy (there is no TAA
  to average screen noise). Each voxel shades with its mean normal and the
  leaf texture's colour where it is leaf (weighted by alpha), so it matches
  the triangle tree it replaces.
  Depth is written at the hit, so bricks hide each other correctly.
- **LOD fade:** on the GPU path every LOD switch is a dissolve, not a pop:
  over the last 12% of a LOD's range the instance draws in both LODs and
  each keeps the pixels the other drops (meshes and voxel bricks alike).
- **Shadows:** a far tree's shadow is its simple crown mesh, drawn only
  into the shadow map. Walking bricks in every cascade cost far more
  (18 ms against 1.4 ms at 5x density) for a shadow nobody can tell apart.
- **Colour:** the leaf material's colour (its texture's average) mixed
  with the bark colour by each voxel's leaf share; normals are the
  voxel's mean, scattered by how varied they were.
- **Wind:** each brick follows its bone, so far trees sway with the same
  wind as near ones.
- **Baked when a layer first asks for the shape**, beside the picture, all variants of a kind at
  once on some worker threads (80 to 100 ms a bake).
- <a id="tree-files"></a>**Kept in a file:** the bakes of a shape go to the folder `trees` in the user's cache, about
  2.5 MB each (`engine/scene/include/tree_files.h`). The name is made from the trees themselves and the version of
  the bake, so a file that no longer fits is never found. One that is damaged is made anew. The folder
  keeps at most 256 MB; the oldest go first. It can be deleted at any time. The rest of a tree grows in
  some milliseconds and is not kept.
- **Off:** `GWS_FOLIAGE_FAR=crown` gives back the old crown-on-a-trunk far
  mesh. `GWS_FOLIAGE_VOXEL_PX=<px>` moves the switch (larger: nearer).
- **Detail budget (0.9.21):** a level-0 voxel switches in at 4 pixels
  across (was 1), and a tree leaves its full detail once it is under 300
  pixels tall (`GWS_FOLIAGE_NEAR_PX`), not at 40% of the draw distance --
  with a 2.5x detail distance that held every leaf to 300 m. In the
  TestGame forest with ray tracing (RTX 3060, 1920x1032) the G-buffer went
  from 28 to 7 ms and the shadow map from 7 to 3 ms. The trees were the
  cost (grass, bushes and models together are about 2 ms); the voxels at
  a pixel each were most of it.
- **Cost** (5x density, GPU path): frame 13.3 ms against 14.8 ms with the
  crown far mesh; G-buffer 5.7 against 7.9 ms; shadows 0.7 against 1.4 ms.
