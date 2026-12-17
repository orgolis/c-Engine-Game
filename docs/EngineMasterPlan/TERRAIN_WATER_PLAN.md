# Terrain and water plan

Why: water does not read as water (sky-only reflection, no refraction, blobby
noise ripples), rivers and lakes meet in hard seams and cut-offs, and the
terrain tool is slow to drive (no keys, panel checkboxes). Research: Unreal
Water / Landmass, MicroVerse, Terrain3D, Horizon Forbidden West (SIGGRAPH
2022), Unreal Single Layer Water. Everything below is a generic engine
feature; TestGame changes are data only.

Next for water (after 0.9.26): [WATER_PLAN.md](WATER_PLAN.md) -- report,
research and the W0-W6 plan.

## A. Water look (vulkan_water_pass, water.frag, water_surface.glsl)

| Step | What | Done |
|---|---|---|
| A1 | Scene copy before the water: the lit HDR image copied once a frame when there is water | 0.9.22 |
| A2 | Refraction: the bed seen through the water, bent by the surface normal; samples in front of the water are rejected | 0.9.22 |
| A3 | Colour by depth per channel (red lost first) plus in-scattered water colour; light through backlit crests | 0.9.22 |
| A4 | Screen-space reflection of the scene (banks, trees) on the water, sky where the ray finds nothing | 0.9.22 |
| A5 | Ripples from a generated tiling normal map (two layers, flow-advected), not value noise | 0.9.22 |

## B. Water bodies (terrain_hydrology.h, water_component.h, editor)

| Step | What | Done |
|---|---|---|
| B1 | Joins: a river's last metres blend into the lake it enters (flow, waves, colour fade; level matched) | 0.9.22 |
| B2 | Softer banks: edge fade by depth and normal, foam band; no cut ends where a stretch stops | 0.9.22 |
| B3 | Editable river path: drag points, width and depth per point; the bed re-carves on change | 0.9.22 |
| B4 | Waterfalls: where a river drops steeply, a falling sheet and spray at the foot | 0.9.22 |

## C. Terrain tool (editor)

| Step | What | Done |
|---|---|---|
| C1 | Keys: [ ] size, - = strength, Shift smooth, Ctrl invert, 1-0 brush | 0.9.22 |
| C2 | Viewport toolbar for Sculpt / Paint / Water instead of the Inspector checkboxes | 0.9.22 |
| C3 | Brush falloff shown on the ground; slope and contour overlay | rings 0.9.22; Slope / Lines overlay 0.9.23 |
| C4 | More ground texture layers than 4 | 8 layers, 0.9.23 |
| C5 | Non-destructive stamps and splines, MicroVerse-style | 0.9.24 |

### C5 design (done, 0.9.24)

- Data on the terrain: `TerrainStamp` (Hill, Mountain, Crater, Plateau,
  Flatten; blend Add / Max / Min; position, radius, height, soft edge, turn,
  stretch, roughness + seed for mountains, optional paint layer) and
  `TerrainSpline` (Road flattens to the points' heights, Ridge raises or with a
  negative height cuts a valley; points vec4(x, z, y, half width), shoulder,
  optional paint layer), in terrain_component.h. Evaluation and the rebuild are
  in engine/scene/include/terrain_stamps.h.
- Rebuild keeps the ground beneath them ("base") and what was last written
  ("last"): `base += heights - last`, `heights = apply(base)`, `last = heights`.
  So sculpting, carving and erosion done on top are kept wherever they are, and
  moving or deleting a stamp gives back exactly the ground beneath it. Same for
  the splat when a stamp or spline paints a layer. Nothing extra is stored for
  a terrain without stamps; a resize resets the base to the ground as it is.
- Scene file: `TERRAIN_STAMP=` / `TERRAIN_SPLINE=` lines (name last, may hold
  commas) and `TERRAIN_STACK=terrain_<id>.stack` (base heights + base splat) so
  loading does not rebuild. Without the sidecar, the stamps' effect is taken
  off once on the next change (exact for added shapes).
- Editor: Inspector "Stamps and splines" (add, edit, delete, copy, bake into the
  ground), viewport handles (drag a stamp's centre or a spline point; Ctrl+click
  adds a point, Alt+click removes one). Every change is one undo step.
- Checks: terrainbrush_check (move restores, sculpt kept, road flattens and
  paints, delete restores, line and sidecar round trips), sceneio_check (round
  trip with no rebuild on load). Test hooks: `GWS_TEST_TERRAIN_STACK=1` (a
  mountain, crater and road on the first terrain, panel open),
  `GWS_TEST_VIEWPORT_HOVER=1` (viewport mouse-over work without a mouse).

### C4 design (done, 0.9.23)

- 8 layers: `kTerrainLayers` 4 -> 8 in engine/scene/include/terrain_component.h.
  In memory the splat is one byte per layer per texel (`kSplatChannels` = 8);
  `SplatRGBA(0|4)` / `SetSplatRGBA` convert to and from the two RGBA8 maps used
  for files and the GPU, `UsesUpperLayers()` says whether 4-7 hold any weight.
  Weights across all 8 sum to 1 (PaintSplatLocal renormalises all 8).
- Scene file: `TERRAIN_SPLAT` keeps layers 0-3 in the pre-0.9.23 format;
  `TERRAIN_SPLAT2=terrain_<id>.splat2` (same format, layers 4-7) only when
  `UsesUpperLayers()`. Layer keys 4-7 use the same keys with higher indices;
  old readers ignore them.
- GPU: TerrainMaterialUniforms is now `tiling[2]`, `tint[8]`, `mrno[8]`,
  `triplanar`, `overlay` -- 320 bytes, offsets 0/32/160/288/304 (were 0/16/80/144;
  the shader and the struct change together, terrainmat_check pins both).
  Binding 14 = splatMap2, 15-26 = albedo/normal/mr 4-7; layers 0-3 keep 1-13.
  splatMap2 is always bound (zeros when unused) and the shader skips a layer
  whose weight is under 1e-3 at a pixel.
- Ray tracing: terrain hits shade through the white proxy Material built in
  scene_render_bridge.h, not the layers, so nothing there changes.
- Editor: Paint toolbar Layer 1-8 (keys 1-8), Inspector layer list 8.
- Users updated: biome.h, foliage.h, terrain_brush.h, world_preset.h (presets
  still colour layers 0-3), scene_render_bridge.h, scene_serializer.cpp,
  terrainmat_check, terrainbrush_check, sceneio_check (.splat2 round trip, and a
  four-layer terrain writes no .splat2). Editor test hook:
  `GWS_TEST_TERRAIN_LAYERS8=1` paints eight coloured bands on every terrain.

## Verification

Each step: build, includes/sceneio/terrainbrush/shadersource checks, one A/B
screenshot of the TestGame river and lake views (RT on), GPU time of the water
pass from [health].
