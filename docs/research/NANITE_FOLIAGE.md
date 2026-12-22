# Nanite Foliage: research, and what it means for GameWorldshaper

Status: research of 2026-12-10, and built since. Steps A to C of the proposal
below shipped in 0.9.14 to 0.9.21; step D turned out not to be needed. How
foliage works now is in [FOLIAGE.md](../systems/FOLIAGE.md), and what is left is
in [ENGINE_PLAN.md](../ENGINE_PLAN.md). The text below is the research as it was
written.

## 1. What Unreal does (UE 5.7+, still Experimental)

Unreal's Nanite Foliage is three systems that only make sense together. Each
one fixes a problem the old way of drawing vegetation had.

### The problems with the old way

| Old technique | Problem |
|---|---|
| Alpha-masked leaf cards | Heavy overdraw, costly mask tests, leaves are flat |
| Plain triangles | Clusters cull badly, thin geometry falls apart when simplified, huge on disk |
| Wind in the vertex shader (WPO) | Culling bounds must assume the worst displacement; every material needs its own raster path |
| Authored LODs / billboards | Pops, cross-fades, artist time |

### Nanite Assemblies: a tree is built from reused parts

- A tree is not one mesh. It is a few unique **parts** (a branch, a twig,
  a frond) placed many times, up to 65k part instances per tree.
- The parts' geometry is stored once. At draw time each part's transform is
  computed while culling walks down the tree's hierarchy.
- Epic's example tree: 41M triangles from 12 unique parts, 2,160 part
  instances, 850 bones.
- Witcher 4 demo: the largest tree went from 3.5 GB to about 29 MB on disk,
  and from about 36 MB to 2.7 MB of streaming memory. That is what made
  500k tree instances of 1–10M polygons each possible.

### Nanite Skinning: wind through bones, not vertex offsets

- Trees are skeletal meshes, and wind moves the **bones**. The parts follow
  the bones they hang on.
- Because the bone matrices are known, exact bounds can be computed. Culling
  stays tight, and all foliage uses the ordinary fixed-function rasterizer.
- Cost: about 100,000 bones updated in about 0.1 ms on the GPU.
- Animation switches off below a screen size (default 0.1). A far tree is
  drawn in bind pose, as a static mesh.
- Dynamic Wind plugin: bones are sorted into simulation groups (trunk,
  limbs, twigs), each tuned separately. Its current limits are one global
  wind direction, no near-field simulation, and **no collision with players
  or objects**.

### Nanite Voxels: the far field is voxels, not simplified triangles

- When the builder simplifies a cluster and triangles would lose too much,
  it switches to **voxels**. It picks whichever has the lower error.
- A voxel cluster holds up to 128 **bricks of 4×4×4 voxels**. Each brick is
  a 64-bit occupancy mask, so each voxel is simply full or empty and there is
  no transparency.
- Farther away, there are fewer and larger voxels, down to one root cluster.
  This even happens inside one tree: the twigs turn to voxels while the
  trunk is still triangles.
- Drawing: voxel clusters are binned separately, sorted into depth buckets
  and traced front to back, so early-Z rejects hidden ones. At distance this
  beats rasterizing triangles.
- Shading: each voxel stores a **distribution of normals** (like roughness
  describes microfacets). One normal is picked at random per pixel when
  writing the G-buffer, and temporal AA averages it out. The result looks
  like a canopy rather than a solid lump.
- The result: no billboards, no authored LODs, no pops, no alpha.

Also in 5.7: TSR "thin geometry" detection, so temporal AA does not smear
needles and blades.

## 2. Where our engine stands

| Area | GameWorldshaper today |
|---|---|
| Trees | Grown procedurally (engine/scene/include/tree_mesh.h): 3 variants per kind, near / middle / far (crown-on-a-trunk) meshes |
| Leaves | Opaque double-sided quads, normals bent out of the crown |
| Instances | Each instance is a CPU draw item through the general path; budget of 40,000 a frame (editor/include/foliage_render.h) |
| Wind | Vertex-shader displacement (tools/gbuffer_scene_instanced.vert), the WPO approach Unreal moved away from; v0.9.13 extended it to trees and added pushers |
| Clusters | Meshlets with CPU frustum culling (vulkan_scene_mesh.h); indirect draws exist (vulkan_indirect_draws.h); HZB occlusion culler exists |
| Not present | Mesh shaders, visibility buffer, software rasterizer, cluster LOD hierarchy, streaming |

Our one real advantage: we **grow** our trees, so we already know every branch,
its parent and where its leaves hang. Unreal needs an import pipeline
(USD/JSON skeletons, a vegetation editor) to get that information. For us it is a
by-product of growing the tree.

## 3. What to take, what to leave

Take the three ideas; do not rebuild Nanite. A full Nanite (cluster DAG,
software rasterizer, visibility buffer, streaming) is a multi-month renderer
rewrite, and the foliage ideas do not depend on it.

### Step A: GPU-driven foliage instances (the foundation)

- Move the foliage instances to a GPU buffer. A compute pass culls them
  against the frustum and the HZB, picks the LOD, and writes the indirect
  draws.
- This lifts the 40k budget (to hundreds of thousands) and takes foliage off
  the CPU draw path.
- Each later step needs this pass.

### Step B: assemblies and bone wind

- **Grow trees as parts plus a skeleton.** The grower emits a handful of
  unique part meshes (twig with leaves, needle tuft, branch segment), and for
  each tree a list of part instances, each hung on a **bone** (a branch node).
  Many more tree variants then cost almost no memory.
- **Wind moves bones.** A compute pass runs each visible tree's bones as
  damped springs (trunk, limbs, twigs in their own groups) driven by the
  wind field. The vertex shader applies the part's bone matrix: rigid per
  part, with a two-bone blend where a branch meets its parent.
- Things go further than Unreal here:
  - The pushers from v0.9.13 act on **bones**, so a player walking into a
    bush actually parts its branches. Unreal does not have collision yet.
  - `foliage_push` from a blast bends trees, not just grass.
  - The scene wind, `set_wind` and gusts from v0.9.13 stay as they are and
    feed the bone simulation. The v0.9.13 work is not wasted.
- Bounds come from the bones, so culling stays tight. Past a screen size,
  bones freeze to bind pose.
- Grass stays on the vertex shader. A blade is one "bone", and the current
  shader already does that cheaply.

### Step C: voxel far field

- **Bake** each tree variant into a brick hierarchy:
  - each level's voxel is twice the size of the one below;
  - each brick is a 64-bit mask plus per-voxel colour and a normal
    distribution (mean normal plus spread).
  - This is offline and CPU-side, at the same place trees are grown today.
- **Draw** far trees as bricks:
  - each visible brick is a box drawn through indirect instancing;
  - the fragment shader steps through its 4×4×4 voxels (DDA over the mask)
    and writes depth and G-buffer, with a stochastic normal from the
    distribution;
  - bricks are sorted roughly front to back for early-Z.
- **Choose the level** so a voxel is about one pixel. Near trees keep real
  geometry. The far crown-on-a-trunk mesh and the middle LOD go away.
- Bone wind also moves bricks, because each brick belongs to a bone.
  Unreal's voxels animate too.
- This also fits our ray tracing: bricks can later be a BLAS with an
  intersection shader, which is what the hair-rendering study did.

### Step D (optional): thin-geometry stability

- Test how our TAA handles blades and needles once there are many more of
  them. Add a thin-geometry flag in the G-buffer if they shimmer.

## 4. Order and size

| Step | Delivers | Size |
|---|---|---|
| A | 5–10× more foliage on screen, less CPU per frame | about one release |
| B | Trees that move as trees; branches part around the player; many more variants | about two releases |
| C | Forests to the horizon with no LOD pops or crown blobs | about two releases, highest risk |
| D | Stable thin geometry | small, only if needed |

The order matters: B and C both need A's GPU instance pass, and C's bricks
animate with B's bones.

## Sources

- Epic, Nanite Foliage documentation: https://dev.epicgames.com/documentation/unreal-engine/nanite-foliage
- Epic, Nanite Foliage & Skinning roadmap entry: https://portal.productboard.com/epicgames/1-unreal-engine-public-roadmap/c/2219-nanite-foliage-skinning-experimental-
- Unreal Fest Stockholm 2025, "The Future of Nanite Foliage": https://www.youtube.com/watch?v=aZr-mWAzoTg
- Unreal Fest Stockholm 2025, "Large Scale Animated Foliage in The Witcher 4 UE5 Tech Demo": https://www.youtube.com/watch?v=EdNkm0ezP0o
- Brian Karis (Nanite's author) on clusters of 128 triangles or 128 voxel bricks: https://bsky.app/profile/briankaris.bsky.social
- M. Zala, "Ray-Tracing Hair Geometry" (4×4×4 uint64 bricks, depth buckets): https://mmzala.github.io/blog/hair-geometry.html
- Tom Looman, UE 5.7 performance highlights: https://tomlooman.com/unreal-engine-5-7-performance-highlights/
