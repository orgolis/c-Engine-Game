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

| Scene | CPU foliage ms | GPU G-buffer ms | GPU shadow ms | Instances | Draws |
|---|---|---|---|---|---|
| sparse | | | | | |
| TestGame | | | | | |
| 5× | | | | | |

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

---

## Timeline

| Release | Phase | Visible result |
|---|---|---|
| 0.9.13 | 0 | Wind and grass pushers (already built) + benchmark |
| 0.9.14 | 1 | Far more foliage, less CPU |
| 0.9.15 | 2a | Many more tree variants, trees as parts |
| 0.9.16 | 2b | Bone wind; bushes part around the player; blasts bend trees |
| 0.9.17 | 3a | Voxel baking (no visible change; checked headless) |
| 0.9.18 | 3b | Voxel forests to the horizon |
| later | 4 | Only if thin geometry flickers |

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
