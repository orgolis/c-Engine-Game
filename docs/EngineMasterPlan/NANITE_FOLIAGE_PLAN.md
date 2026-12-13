# Foliage rework: development plan

Status: plan (2026-12-10). Research and rationale: NANITE_FOLIAGE_RESEARCH.md.

## Goal

Forests and fields drawn the way Unreal's Nanite Foliage draws them, adapted
to an engine without Nanite:

- trees built from reused parts on a skeleton (assemblies);
- wind and contact that move bones, not vertices (skinning);
- distant foliage as pixel-sized voxels, not crown blobs and LOD meshes;
- hundreds of thousands of instances, culled and drawn on the GPU.

It must stay generic engine functionality: every behaviour is driven by
foliage layers, scene settings and the script API, never by TestGame code.

## Out of scope

- Full Nanite: cluster DAG for all meshes, software rasterizer, visibility
  buffer, geometry streaming.
- Mesh shaders. The plan only uses compute + indirect draws, which every
  GPU we support has.
- Imported skeletal trees (USD/JSON). Imported Model layers keep working as
  today; only grown kinds (Conifer, Broadleaf, Bush) get the new path at
  first.

## Ground rules for every phase

- **A switch, not a cut-over.** Each phase lands behind a render setting
  (`FOLIAGE_PATH=classic|gpu`, later `FOLIAGE_FAR=mesh|voxel`). The old path
  stays until the new one has matched it in TestGame for a release.
- **Measure before and after.** Phase 0's benchmark is run at the end of
  every phase. A phase is done when it meets its numbers, not when its code
  compiles.
- **All consumers, not only the G-buffer.** Foliage is drawn by the G-buffer,
  the shadow map, the RT scene (BLAS/TLAS) and caustics. Each phase states
  how each of them gets the new data.
- **Pure parts are checked headless.** Growing, baking and simulation are
  CPU-pure where possible and covered by a new `tools/foliage_check`.
- One phase is one release (or two, where noted). It ships when the user
  asks, through the normal release recipe.

---

## Phase 0: baseline (small, before any rework)

Purpose: know what "better" means.

1. Release the v0.9.13 wind work as it is. Its scene wind, `set_wind` and
   `foliage_push` become the inputs to Phase 2's bone simulation.
2. Add a benchmark scene to the scratch TestGame copy: a 1×1 km forest at
   3 densities (sparse, TestGame today, 5×), camera on a fixed path.
3. Add `GWS_TEST_FOLIAGE_STATS=<file>` to the editor: per frame, foliage
   CPU ms, G-buffer GPU ms, shadow GPU ms, instances drawn, draws issued.
4. Record the baseline in this document (table below).

Recorded 2026-12-10 (v0.9.13, RT off, 1440p fullscreen, median of frames
150–400). Run: `GWS_TEST_WORLD=0 GWS_TEST_TERRAIN_GEN=3 GWS_TEST_FOLIAGE=near
GWS_TEST_FOLIAGE_DENSITY=<0.3|1|5> GWS_TEST_FOLIAGE_STATS=<csv>`, 400 frames.
"CPU foliage" is only the foliage draw-list build; the general draw path
(sort, HZB test, per-object recording) also grows with the draw count.

| Density | Frame ms | CPU foliage ms | GPU G-buffer ms | GPU shadow ms | Instances | Draws |
|---|---|---|---|---|---|---|
| 0.3× | 13.3 (capped) | 0.39 | 1.43 | 0.29 | 9,629 | 10,323 |
| 1× | 13.4 (capped) | 1.34 | 3.45 | 0.82 | 32,259 | 34,787 |
| 5× | 23.2 | 3.08 | 10.00 | 3.27 | 68,984 | 81,942 |

At 5× most of the forest past the near cells is cut by the distance-scaled
budget, which is why instances grow 2× rather than 5×.

---

## Phase 1: GPU-driven foliage instances (one release)

Purpose: take foliage off the CPU draw path and lift the 40,000-instance
budget. Everything after this builds on it.

### Work

1. **Instance buffer** (new `engine/renderer/gpu/vulkan/foliage_gpu.h/.cpp`)
   - When a FoliageComponent's scatter changes, upload every instance of
     every layer once: `{mat4x3 model, uint layer, uint variant, float seed}`.
   - Per cell: bounds and the instance range, so the compute pass can
     reject a whole 32 m cell before looking at its instances.
2. **Cull pass** (new `tools/foliage_cull.comp`)
   - One thread per instance in visible cells.
   - Tests: frustum, distance (layer draw distance × detail scale),
     HZB occlusion, sampling the GPU pyramid that `VulkanHzbCuller` already
     builds (today only its CPU readback is used).
   - Picks the LOD (near, middle, far) by projected size, not distance.
   - Appends to one visible list per (mesh, LOD) and writes
     `VkDrawIndexedIndirectCommand` instance counts.
3. **Draw** through the existing instanced pipeline
   (`gbuffer_scene_instanced.vert`), reading the model from the visible list
   instead of the per-frame CPU ring. One `vkCmdDrawIndexedIndirect` per
   (mesh, LOD, material).
4. **Shadows:** a second cull with the light's frustum, no HZB, into its own
   lists; the shadow pass draws from them.
5. **RT:** keep the current behaviour (nearby foliage as BLAS instances from
   the CPU side), but limited to a radius around the camera. Far foliage was
   never useful in RT shadows at its size on screen.
6. **Editor:** foliage painting still edits the scatter on the CPU; a change
   re-uploads only the changed cells.
7. **Remove** the CPU per-instance DrawItem path for grown kinds when
   `FOLIAGE_PATH=gpu`. Model layers stay on the CPU path in this phase.

### Done when

- TestGame looks the same (screenshot diff at 4 fixed views; only
  sub-pixel noise).
- At 5× density: foliage CPU time is under 0.5 ms, and no budget cut
  ("over_budget" never set).
- GPU G-buffer time at TestGame density is no worse than the baseline.
- `foliage_check`: the cell ranges cover every instance exactly once.

### Result (Phase 1 built, 2026-12-10)

Built as planned, with these differences:

- No cell ranges on the GPU. Each scatter cell is one **batch** uploaded once
  (keyed by the cell, re-uploaded when its scatter changes) into 256-instance
  blocks of a growable pool. So `foliage_check` was not needed: the CPU only
  decides which batches are in reach.
- Occlusion uses the CPU copy of last frame's HZB (the readback mip the CPU
  culler already pulls), uploaded with the cull's tables. It is skipped on
  the same frames the CPU culler skips it (camera cut or fast turn).
- A mesh's own LOD tiers become extra prototype LODs, so meshes with LODs
  change tier as they do on the classic path.
- Off by default: `FOLIAGE_PATH=gpu` in the render settings, the "GPU
  foliage" box in Graphics settings, or `GWS_FOLIAGE_GPU=1` (`=0` forces it
  off). Model layers stay on the classic path.

Measured on the Phase 0 bench (medians, ms; classic in brackets):

| Density | Frame | Foliage CPU | G-buffer GPU | Shadow GPU | Draws |
|---|---|---|---|---|---|
| 1× | 13.3 (13.3, capped) | 0.14 (1.34) | 3.33 (3.45) | 0.89 (0.82) | 57 (34,787) |
| 5× | 17.4 (23.2) | 0.14 (3.08) | 8.85 (10.00) | 3.45 (3.27) | 57 (81,942) |

Screenshots at 1× and 5× match the classic path. Shadows cost slightly
more: the light view has no occlusion test.

### Risks

- HZB on the GPU is one frame old: on fast turns, foliage may pop in for a
  frame. Same as the existing CPU culler. If it shows, add a second
  "re-test the culled ones" pass after depth (two-phase occlusion).
- Indirect draws and the material sort: each (mesh, LOD) has one material
  today, so this is fine. Revisit if layers get several.

---

## Phase 2: assemblies and bone wind (two releases)

Purpose: trees that move as trees, many more variants for the same memory,
and branches that part when something pushes into them.

### 2a. Grown trees as parts on a skeleton (first release)

1. **Grower output** (`engine/scene/include/tree_mesh.h`)
   - `generate_*_tree` returns a `TreeAssembly` alongside today's mesh:
     - `bones`: one per branch segment chain, with parent, rest transform,
       length, stiffness group (trunk, limb, branch, twig);
     - `parts`: a few unique meshes per kind (twig with leaves, needle tuft,
       branch segment of a given taper);
     - `placements`: `{part, bone, transform relative to bone}`.
   - The trunk and limbs stay one generated mesh, each vertex weighted to
     at most 2 bones. They are too individual to reuse as parts.
   - Kept CPU-pure and checked in `foliage_check` (bones form a tree, every
     placement has a valid bone, regenerating the same seed gives the same
     result).
2. **Variants:** raise `kTreeVariants` from 3 to 16+, since a variant is now
   a placement list (kilobytes) rather than a full mesh.
3. **Drawing:** the cull pass from Phase 1 expands a visible tree into its
   placements (one indirect instance per placement), drawing all trees'
   twigs with one draw per part mesh.
4. Still static in this release: bones in rest pose. Wind stays as the
   v0.9.13 shader sway so nothing regresses.

### Result (2a built, 2026-12-10)

- Broadleaf: 26 bones, 20 branch placements per detail (4 branch parts).
  Conifer: 78 bones, 78 near / 45 middle placements (9 parts). 16 shapes
  per kind on the GPU path; the classic path bakes the same assemblies.
- First try placed single twigs (80 per broadleaf): the G-buffer got slower
  than classic at 5× from the many tiny instances. Whole branches as parts
  fixed that.
- Shadow map draws the middle parts at every distance (`kShadowOnly`).
- Bench, test forest, median ms (classic in brackets, same session):

| Density | Frame | Foliage CPU | G-buffer | Shadows | Draws |
|---|---|---|---|---|---|
| 1× | 13.3 (16.3) | 0.35 (1.52) | 3.65 (4.10) | 0.52 (0.85) | 225 (34,787) |
| 5× | 16.3 (28.8) | 0.34 (3.70) | 8.80 (7.93) | 1.46 (3.14) | 225 (81,942) |

  G-buffer at 5× is still 0.9 ms above classic (more varied, fuller trees,
  and every part drawn per placement); the frame as a whole is 12 ms
  faster. Checks: `terrainbrush_check` assembly checks (bones form a tree,
  same placement counts over 16 shapes, deterministic), `shadersource_check`
  36/36.
- Fixed on the way: the draw descriptor layout lacked the placements
  binding; foliage GPU meshes were freed after the device at exit (hang).

### Result (2b built, 2026-12-10)

- **Deviation:** the bend is stateless, computed in the vertex shaders
  (`gbuffer_scene_instanced.vert` with `GWS_GPU_INSTANCES`,
  `shadow_caster_instances.vert`) from bones (`GpuInstances::set_bones`) and
  a per-frame block (`set_deform_frame`: time, tree stiffness, wind,
  pushers). No compute pass and no per-tree spring state: a tree bends with
  the wind and pushers of this frame and straightens when they stop, with no
  swing-back. Springs need a state slot per visible tree; left for later if
  the stateless bend looks too stiff.
- Each point walks up to 6 bones (branch -> limb -> trunk); group reach
  0.035 / 0.07 / 0.12 rad, rhythm 0.8 / 1.4 / 2.4 Hz, per-bone phase.
- Pushers bend the nearest bones away; bushes part round pushers on both
  paths. Shadows bend too. "Tree stiffness" (0.5-2) in Atmosphere -> Wind.
- Not done: per-layer stiffness; bounds inflation (bends are small, the
  cull spheres already have margin); `foliage_check` spring tests (no
  springs).
- Bench, GPU path, median ms: 1× frame 13.3, G-buffer 3.68, shadows 0.50;
  5× frame 15.0, G-buffer 8.04, shadows 1.51 (2a: 16.3 / 8.80 / 1.46;
  classic 5×: 28.8 / 7.93 / 3.14). The bend costs nothing measurable.
  `shadersource_check` 36/36, `terrainbrush_check` OK.

### 2b. Bone simulation (second release)

1. **Simulation pass** (new `tools/foliage_bones.comp`)
   - Runs only for trees whose projected size is above a threshold
     (setting, default ≈ Unreal's 0.1 screen size). Others stay in rest
     pose.
   - Each bone is a damped angular spring toward its rest orientation:
     `angle'' = -k·angle - d·angle' + torque`. Each stiffness group has its
     own k, d and response to wind.
   - Torque comes from:
     - the wind field: scene wind direction × `foliage_wind` × a gust noise
       travelling across the world (same noise the grass uses, so fields and
       trees still move together);
     - the pushers: each pusher pushes every bone within its radius away from
       it, scaled by bone length and inverse stiffness.
   - State (angle, angular velocity) lives per (visible tree, bone) in a
     GPU pool; trees that leave the simulated set ease back to rest and free
     their slot.
   - Parent to child: bones are stored by depth, one dispatch per depth
     level (a tree is 4–6 levels deep).
2. **Skinning** in `gbuffer_scene_instanced.vert`: a placement reads its
   bone's world matrix; trunk vertices blend 2 bones. The v0.9.13 shader
   sway for trees (codes 3 and 4) is removed. Grass keeps it.
3. **Bounds:** the cull pass uses each tree's rest bounds inflated by the
   maximum bend its bones reached last frame, instead of a worst-case
   constant.
4. **Shadows** use the same bone matrices, so shadows move with the
   branches.
5. **Script API:** no new functions needed. `set_wind` and `foliage_push`
   now reach the bones. Document that a push bends trees.
6. **Editor:** Scene settings → Atmosphere → Wind gains "Tree stiffness"
   (0.5–2). Layer settings gain "Stiffness" per foliage layer.

### Done when

- TestGame: walking into a bush visibly parts it; a grenade's
  `foliage_push` bends nearby trees; trees and grass sway together in gusts.
- 500 simulated trees × ~60 bones: simulation under 0.2 ms GPU.
- Memory: 16 variants per kind take less GPU memory than today's 3.
- `foliage_check`: the spring settles to rest with no wind; a constant
  wind gives a steady lean in its direction; a pusher bends away from itself.

### Risks

- Branches clipping through each other when bent hard. Mitigate by limiting
  per-bone angle by group (twigs bend most, trunk least).
- Leaves hung on twig bones may look stiff compared to today's flutter.
  Keep a small per-vertex flutter on leaf parts only (cheap, bounded,
  doesn't widen the bounds noticeably).

---

## Phase 3: voxel far field (two releases, highest risk)

Purpose: forests to the horizon without the crown-on-a-trunk far mesh,
without LOD pops, at lower cost than triangles at distance.

### 3a. Baking (first release, no drawing yet)

1. **Voxelizer** (new `engine/scene/include/foliage_voxels.h`, CPU-pure)
   - Input: a tree assembly in rest pose.
   - Output: a brick hierarchy. Level 0 voxel ≈ leaf size; each level up
     doubles the voxel size, down to one brick for the whole tree.
   - A brick: 4×4×4 voxels, `uint64` occupancy, the bone it follows, and per
     filled voxel `{rgb colour, mean normal (oct 16-bit), normal spread}`.
   - Occupancy at coarser levels uses coverage (a voxel is filled when
     enough of its volume is leaf or bark), so far crowns don't swell or
     thin out.
2. **Storage:** baked per variant when trees are grown (startup / layer
   change). Done on worker threads; cached to disk by
   (kind, seed, grower version).
3. `foliage_check`: coverage is preserved across levels within a tolerance,
   occupancy bits match the source, baking the same tree twice gives the same
   bricks.

### Result (3a built, 2026-12-10)

- `engine/scene/include/foliage_voxels.h` + `tools/foliage_check` (11 checks,
  in CI). `kTreeGrowerVersion` added to `tree_mesh.h` for the cache key.
- **Deviations from the plan:**
  - A voxel stores a bark/leaf share, not an rgb colour: the renderer mixes
    the layer's own bark and leaf materials, so a material change needs no
    rebake.
  - Two opacities per voxel (side, top) instead of one coverage value:
    conifers are strongly anisotropic. Packing: normal 6+6, side 7, top 7,
    leaf 3, spread 3 bits.
  - Coverage alone (merging columns of children) swelled coarse crowns by up
    to 47 % (conifers from the side). Each level now gets a fitted exponent,
    `1 - (1-o)^k`, separately for side and top; worst drift 3.1 %.
  - Not yet wired into the editor or threaded: nothing consumes the bricks
    until 3b, which will bake per variant on load and cache to
    `.cache/foliage/`.
- **Cost:** 12.7 ms and 22.5 KB per tree (16 conifer + 16 broadleaf
  variants: 0.41 s single-threaded, 721 KB, 6,883 bricks).

### 3b. Drawing (second release)

1. **Selection** in the cull pass: per visible tree, pick the level where a
   voxel is about one pixel. Near trees stay triangles. The switch point
   is where the voxel error is lower than the triangle LOD's error, as in
   Unreal. Start with a per-kind distance tuned by screenshot.
2. **Brick draw** (new `tools/foliage_voxel.vert/.frag`)
   - Each visible brick is drawn as a box (indirect instanced, 36 indices).
   - The fragment shader walks its 4×4×4 voxels along the view ray (DDA over
     the 64-bit mask), discards on a miss, and writes
     `gl_FragDepth` with `layout(depth_greater)` so early-Z still rejects.
   - G-buffer normal: picked per pixel from the voxel's distribution with
     blue noise, so TAA resolves it into a soft canopy.
   - Bricks are sorted front to back by tree distance (coarse buckets, not
     a full sort) for early-Z.
3. **Animation:** a brick follows its bone's matrix, so far trees still sway
   if they are within the simulation set; otherwise rest pose.
4. **Transition:** a short dithered blend between triangles and voxels over
   a few metres, so the switch doesn't pop.
5. **Shadows:** the shadow pass draws the same bricks with a depth-only
   variant.
6. **RT:** not in this phase. Far foliage stays out of the RT scene as in
   Phase 1. (Later: bricks as a BLAS with an intersection shader.)
7. **Removed** when `FOLIAGE_FAR=voxel`: the middle LOD and the
   crown-on-a-trunk far mesh for grown kinds.

### Done when

- Screenshot comparison at 4 views: far forests keep their silhouette and
  colour; no popping on a fly-through (frame diff along the camera path
  shows no single-frame jumps).
- At 5× density, the far field costs less GPU time than Phase 1's far meshes.
- Hardware without `shaderInt64`: works with the mask as two `uint32`
  (checked by forcing it off).

### Result (3b built, 2026-12-11)

- `tools/foliage_voxel.vert/.frag` (+ `GWS_VOXEL_SHADOW` variant), compiled
  into `foliage_voxel_spirv.h` and covered by `shadersource_check`. Brick
  records live in GpuInstances draw-set binding 4; `Bucket::voxel` picks the
  voxel pipeline in the G-buffer and shadow map.
- `foliage_render.h` bakes all variants of a kind on worker threads when the
  foliage is built; a brick is a placement (after the variant's parts),
  padded per level to the kind's largest count.
- **Selection:** by distance over scale, not in the cull shader: the switch
  to level 0 is where its voxel is `voxel_switch_px` (1 since 0.9.17, was 2) wide at 1080 lines;
  each coarser level takes over at its own size.
- **Deviations from the plan:**
  - Shadows use the simple crown (`kShadowOnly`), not depth-only bricks:
    bricks in every cascade took 17.9 ms against the crown's 1.4 ms.
  - The transition is general, not voxel-only: across the last 12% before
    any GPU-instance LOD switch the cull emits the instance into both LODs
    with a fade code (vis bits 24..31), and both fragment stages discard
    complementary pixels of the same noise. No front-to-back sort yet; no
    disk cache (the bake is fast enough on threads).
  - Normals turned by the voxel's spread, fixed per voxel (see Phase 4).
- **Measured** (5x density, GPU path): frame 13.3 vs 14.8 ms with crowns,
  G-buffer 5.74 vs 7.87 ms, shadow 0.68 vs 1.41 ms. Silhouettes and colour
  hold in the far field.
- **Not done:** the fly-through frame-diff test for popping, and the
  forced-off `shaderInt64` check (the mask is two `uint32` throughout, so it
  never needs it).

### Risks

- Fragment-shader DDA cost on large bricks close to the switch distance.
  Mitigate by switching only where voxels are ≤ 2 px.
- Noise from stochastic normals without TAA (TAA off in settings). Fall back
  to the mean normal when TAA is off.
- Bake time and cache size with many variants. Measure in 3a before 3b.

---

## Phase 4 (only if needed): thin-geometry stability

After Phase 3, record a slow pan over dense grass and needles. If TAA
smears or flickers them, mark foliage pixels in the G-buffer and reduce TAA
history rejection on them, as UE 5.7's TSR thin-geometry detection does.

### Result (Phase 4 checked, 2026-12-11)

- The premise does not hold: the engine runs no TAA (the post chain's TAA
  is switched off and the projection is not jittered), so nothing smears.
- What the pan did show: 3b's per-pixel voxel noise was fixed to the
  screen, so with no TAA to average it the far canopy wore a speckle that
  stood still while the trees slid under it.
- Fix (0.9.16): the opacity threshold is hashed from a half-voxel cell
  where the ray enters, and the normal turn from the voxel: both live on
  the tree. No cubes show (half a voxel is about a pixel at the switch),
  and the holes move with the canopy. Same cost (13.3 ms at 5x density).
- `GWS_TEST_CAMERA_PAN=<yaw per frame>` with `GWS_TEST_SHOTS` records the
  pan; the frame-to-frame residual is judged by eye, because any metric
  that cancels smooth motion also rewards noise fixed to the screen.

### Follow-up (0.9.17, after user feedback: voxels looked blurry, switch too visible)

- Bug: the switch distance used the tree's local size, but the cull
  compares distance / instance scale and a scale-1 tree is the layer's
  `size` (6 m) tall. Voxels took over about 6x too near, as blocks.
- Now: switch where a level-0 voxel is 1 px (45 degree view), bake at 64
  voxels across, one opacity threshold per voxel, mean normal, alpha-
  weighted leaf colour. The far field matches the crown-mesh look.
- Cost moved with it: voxels only start far out, so the saving is gone
  (5x density: 15.8 ms against 15.1 with crowns). Quality first, as asked.
- Second feedback (still fragmented; more steps, start farther): steps of
  sqrt(2) from two interleaved bakes (64, 45), triangles to 1.5x past the
  1 px point, even coverage thresholds. 5x density: start 1.0 15.7 ms,
  1.5 15.9 ms, 2.0 32.5 ms (G-buffer 17 ms: too many full trees) -> 1.5.

---

## Timeline

| Release | Phase | Visible result |
|---|---|---|
| 0.9.13 | 0 | Wind and grass pushers (already built) + benchmark |
| 0.9.14 | 1, 2a, 2b, 3a | Far more foliage, less CPU; many more tree variants, trees as parts; bone wind, bushes part round the player, blasts bend trees; voxel baking (no visible change; checked headless). Released together at the user's request. |
| 0.9.15 | 3b | Voxel forests to the horizon; dissolving LOD switches |
| 0.9.16 | 4 | Checked: no TAA to smear; voxel noise moved from the screen onto the trees |
| 0.9.17 | 3b/4 | Switch distance uses the layer size (voxels took over 6x too near); 64-voxel bake, sqrt(2) steps, start 1.5x out, even coverage, stem stays a mesh |
| 0.9.18 | -- | Ray-traced sun shadows of GPU foliage (shadow map tested alongside the ray); layer growth: groves, lean, width (see FOLIAGE.md) |
| 0.9.19 | -- | Bark wound outward; per-layer crowns (branch angle, droop, crown start) as shared tree sets with their own voxel bakes; wider sun shadow map under RT |
| 0.9.20 | -- | Bark materials (PBR, UVs by length, UV tangents); crown Leaves (fullness); sky ignores exposure (tone map) |
| 0.9.21 | -- | Performance: level-0 voxels at 4 px, full tree detail only above 300 px tall, RT AO at half resolution and 8 rays with history (53 -> 17 ms GPU at the TestGame spawn) |

Each release follows the usual recipe: version bump, docs (FOLIAGE.md,
and RENDERING docs for the new passes), the checks, then TestGame content
changes on top (denser forests, more variants, wind in its scenes).

## Open questions for the user

1. Should Model layers (imported trees) get the GPU path in Phase 1, or
   stay on the CPU path until there is a skeleton import?
2. Is a disk cache for baked voxels acceptable in the project folder
   (`.cache/foliage/`), or should it live in the user's AppData?
3. Phase 2b's contact: should NPCs and the player only push foliage, or
   should dense bushes also slow movement (a gameplay hook, opt-in per
   layer)?
