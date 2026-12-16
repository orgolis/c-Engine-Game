# Terrain and water plan

Why: water does not read as water (sky-only reflection, no refraction, blobby
noise ripples), rivers and lakes meet in hard seams and cut-offs, and the
terrain tool is slow to drive (no keys, panel checkboxes). Research: Unreal
Water / Landmass, MicroVerse, Terrain3D, Horizon Forbidden West (SIGGRAPH
2022), Unreal Single Layer Water. Everything below is a generic engine
feature; TestGame changes are data only.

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
| C3 | Brush falloff shown on the ground; slope and contour overlay | ring on the ground + falloff ring, 0.9.22; slope/contour overlay open |
| C4 | More ground texture layers than 4 | |
| C5 | (later) Non-destructive stamps and splines, MicroVerse-style | |

## Verification

Each step: build, includes/sceneio/terrainbrush/shadersource checks, one A/B
screenshot of the TestGame river and lake views (RT on), GPU time of the water
pass from [health].
