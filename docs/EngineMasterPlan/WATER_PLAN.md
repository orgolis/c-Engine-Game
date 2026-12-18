# Water: report, research and work plan (after 0.9.26)

Why: water still does not read as one body where two meet, its edges show
lines and steps, the tools leave joins to luck, and what you swim in is not
always what you see. This document is the current state (section 1), what is
lacking with evidence (2), targeted research (3), the first plan (4), broader
research (5) and the plan as revised by it (6) -- the one to work from.
Follows [TERRAIN_WATER_PLAN.md](TERRAIN_WATER_PLAN.md) (A, B, C done).

Evidence: MyGame `scenes/main.scene` (Lake 2: one shaped lake, level 12.0;
River 3: 27 points, 11.4 m down to -1.6 m; terrain sea on at -0.81), v0.9.26
release build, `GWS_TEST_CAMERA` shots, each compared with `GWS_NO_WATER=1`
(the same frame without water) where the cause was in doubt. Images in
[water_report/](water_report/).

The views (from `GameWorldshaper Projects/MyGame`; viewport crop 360,330 to
1515,750):

```
GWS_TEST_ASSUME_FOCUS=1 GWS_TEST_CAMERA="<eye x,y,z>,<target x,y,z>" \
  editor.exe --scene scenes/main.scene --frames 90 --screenshot <name>.tga
```

| View | Camera | Shows |
|---|---|---|
| shore | 38,15.5,66 -> 47,12,79 | lake edge (rim, foam) |
| mouth | 56,17,58 -> 50,11.5,70 | lake -> river outflow, carved walls |
| bank | 70,16,40 -> 78,9,44 | river bank, pit, shadow teeth |
| graze | 40,12.6,79 -> 60,12,82 | across the lake at 0.6 m (cracks, far shore) |
| top | 50,60,60 -> 50,10,61 | river from above (sea pull) |
| endtop | 87,30,34.5 -> 87,-1,34 | river into the sea |

---

## 1. How it is now

**Data.** `WaterComponent` (engine/scene/include/water_component.h) is one of:
a rect (the entity's Y is the level), a shaped lake (rect + `nx`x`nz` cell
mask, one terrain cell per mask cell, padded 2 cells under the shore), or a
river (path of points: local x, z, level, half width). Separately, a terrain
can have its own sea (`TERRAIN_WATER=on,level`, a rect over the whole terrain
with its own colour and wave settings). Look settings: deep/shallow colour,
wave height/speed/scale, clarity, reflectivity.

**Made by.** World presets (`world_preset.h`, `trace_water` + `carve_river` +
`river_paths`) or the editor water tool (0.9.25): *Draw river* (click points,
water runs from the higher end, bed cut if *Cut the bed*), *Lake* (fill a
hollow to its rim or a depth, then a Depth slider for the last lake made),
*Follow downhill*. A river can be reshaped later by dragging handles, with
*Width at handle* and *Cut the bed where it moves*.

**Drawn by** `VulkanWaterPass` (engine/renderer/gpu/vulkan/vulkan_water_pass.*):
- Rect: a 128x128 procedural grid per surface (any size), swell from three sines.
- Shaped lake: marching-squares mesh, cached; runs of wet squares merged into
  long quads (0.9.26).
- River: a ribbon rebuilt on the CPU **every frame** (`build_river`): joins to
  lakes/seas/other rivers found by distance and a 2.5 m level window; the
  joined end eases to the other water's level, runs on into it and is drawn
  last, without depth test, fading out (0.9.26 overlay); free ends taper to a
  round tip; steep drops become waterfall sheets.
- Two passes: nearest-water depth, then shading with EQUAL; manual depth test
  against the G-buffer. Shading (tools/water.frag): refraction of a copy of the
  lit scene, per-channel absorption by **view-ray thickness**, screen-space
  reflection (40 steps), sun glint, ripples = 9 directional sines at one fixed
  wind angle, two flow phases (Vlachos-style), foam from view-ray thickness and
  river speed, edge alpha over 6-16 cm of view-ray thickness. Caustics from the
  same surface function.

**Behaviour in Play** (editor/src/scene_playback_manager.cpp): physical water
gives swimming and buoyancy (lift + drag at the body's centre). `WaterLevelAt`
reads the raw river path (nearest segment within its width), the lake mask, or
the rect. Splashes and rings on contact.

## 2. Where it is lacking

C = confirmed (code and/or A/B image), S = suspected (seen, cause not proven).

### Boundaries and look

| # | Finding | | Evidence |
|---|---|---|---|
| F1 | **The terrain sea counts as water everywhere in its rect.** `LakeRef::water_near` returns true for any point in a rect without a mask, so a river whose level comes within 2.5 m of the sea is "in the sea" from there on: for River 3 (levels 3.2 -> -1.6, sea at -0.81) the ease and the fade are measured from about point 13, not from the coast -- calmed, pulled toward sea level (raised at the end, lowered under its banks higher up), faded. Its visible share in these views is not isolated. | C (code) | vulkan_water_pass.cpp:432-446, 488-538; [07](water_report/07_river_into_sea.jpg) |
| F1b | **A smooth, ripple-less teal stretch with a dark band** on River 3 seen from above. *Correction (W0.1b):* the "sea off" test behind [08](water_report/08_tube_sea_on_vs_off.jpg) was invalid -- `TERRAIN_WATER=0,...` only makes the sea non-physical; the line itself turns it on. With the line removed the pale stretch is gone: it is F1, plus the sea standing in River 3's carved channel, which near the coast lies below sea level (the over-deep trench, F10). The remaining band is the trench's round end. | C | GWS_WATER_LOG: River 3 "end open water"; sea removed: river rippled to a tip |
| F2 | **A thin dark rim along every shore.** Not in the ground (gone with water off). Candidates: the edge alpha fades over only 6-16 cm of *view-ray* water, and the sun through the water's caustic caster darkens ground just under the level where the water has already faded out. | S | [01](water_report/01_shore_rim_vs_dry.jpg), [02](water_report/02_boundaries_zoom.jpg) |
| F3 | **Edge fade and shore foam depend on the view angle**, not on how deep the water is: band width changes with slope and angle; at grazing angles the far shore breaks into dashes. | C (code) / S (dashes) | water.frag foam/edge lines; [06](water_report/06_grazing_lake.jpg) |
| F4 | **Shaped lakes barely swell and crack.** Wet squares are merged into long quads, the swell is applied per vertex, so it moves only their corners; neighbouring rows have vertices mid-edge (T-junctions), which open into thin lines. | C (code) / S (lines are those cracks) | add_lake; [06](water_report/06_grazing_lake.jpg), [03](water_report/03_sea_pull_and_lake_cracks.jpg) bottom |
| F5 | **Ripples are one corduroy pattern**: the same wind angle (0.35 rad) and wave set on every body, every metre; no variation, no calming near the shore. | C | water_surface.glsl `ripple_normal`; all shots |
| F6 | **Lakes drift one fixed world direction** `(0.10, 0.04)*speed`; no current toward an outlet. A river leaves a lake against the lake's drift; the overlay hides the break, it does not remove it. | C | water.vert, add_lake, build_river `still` |
| F7 | A joined end has no depth test against nearer water (known, 0.9.26). | C | WORLDS_AND_WATER.md |
| F8 | Two lakes overlapping at the same level with different waves fight for "nearest" (known). | C | WORLDS_AND_WATER.md |
| F9 | The terrain sea is a second water system (terrain fields, not a WaterComponent): own settings, no shape, not editable by the water tool -- and the root of F1. | C | terrain_component.h, main.cpp water submit |

### Ground at the water's edge (shows at every boundary)

| # | Finding | | Evidence |
|---|---|---|---|
| F10 | **Carved beds have vertical walls and a trench.** `carve_river` cuts `bed + depth*t^2` out to the half width and stops: no outer bank slope (unlike `carve_path`), so on a cross slope the uphill side is a wall; it also starts cutting inside the lake bed. Clear water shows the trench and pits as dark shapes. | C | terrain_hydrology.h:325-360; [04](water_report/04_bank_vs_dry.jpg), [05](water_report/05_outflow_vs_dry.jpg) bottom halves |
| F11 | **Toothed shadows along steep banks** -- not water (still there with water off). Whether it is acne at the light's terminator on the carved walls or aliasing of the shadow those walls cast is not known; they may go with the walls (F10). | C (not water) / S (mechanism) | [04](water_report/04_bank_vs_dry.jpg) bottom |

### Behaviour

| # | Finding | | Evidence |
|---|---|---|---|
| F12 | **What you swim in is not what you see** at boundaries: `WaterLevelAt` uses the raw path (no ease to the lake level, no run-on, no taper), so at mouths and tips the level and width differ from the drawn surface. | C | scene_playback_manager.cpp:1142-1170 vs build_river |
| F13 | **No current**: rivers never push swimmers or floating things; buoyancy is lift + drag at one point. | C | scene_playback_manager.cpp:1324-1340 |
| F14 | Rivers are rebuilt on the CPU every frame; the join search is all rivers x all rivers x points. Fine for one river, poor for a world preset with many. | C | upload_rivers, build_river |

### Tools

| # | Finding | | Evidence |
|---|---|---|---|
| F15 | **A drawn river does not snap to water.** It joins only if its end lies within about half its width + 0.5-1 m of other water and within 2.5 m of its level; a river ended 2 m short gets a tapered tip, with no hint beforehand. | C | upload_rivers, build_river `join` |
| F16 | After creation a river can only be dragged and widened at a handle: no inserting/removing points, extending an end, splitting/merging, per-point depth, or flipping direction. | C | main.cpp river handles (~6750, ~9300) |
| F17 | A lake's level can be changed only right after making it (the tool remembers the last lake); afterwards only by remaking it. | C | main.cpp `water_lake_entity` |
| F18 | Drawn rivers and lakes get fixed hard-coded looks; no presets (mountain stream, muddy river, swamp, alpine lake, sea) and no "match the water it joins". | C | MakeWaterFromRun, LakeWaterLook |
| F19 | Nothing shows flow direction, which end will join what, or water depth while editing. | C | |

### Missing altogether

Underwater view (fog, surface from below, waterline at the camera); wet ground
at the shore; waves that shrink in shallows; level of detail for big water (a
1 km sea is still 128x128 cells, the view ends at 1 km); flow around rocks and
piers; dry holes in water (a boat's hull, a cave). Housekeeping: the swell
function is copied in three shaders; water_component.h still says "no
buoyancy/swimming yet".

## 3. Research, round 1 (aimed at the findings)

- **Shore by vertical depth, not view thickness.** Crest drives shoreline foam
  by a threshold on *water depth* from a top-down seabed capture, and notes the
  band then varies with slope; waves are attenuated when depth is under half
  their wavelength, smoothed to a *Shallows Max Depth*. [Crest: Shorelines and
  Shallows](https://crest.readthedocs.io/en/stable/user/shallows-and-shorelines.html).
  Unreal water bodies have a *Wave Attenuation Water Depth*.
  [Unreal: Water Body Actors](https://dev.epicgames.com/documentation/en-us/unreal-engine/water-body-actors-in-unreal-engine).
  -> F2, F3. We already have the G-buffer position: vertical depth = level -
  ground height is free.
- **Shore distance fields.** Practitioners build a 2D distance field to the
  shore (offline or on the fly), not a global SDF, and use it for foam bands and
  for flow along the shore (Sobel of the distance). Depth-fade alone only works
  where water and shore share pixels.
  [Unreal forum: distance field foam](https://forums.unrealengine.com/t/distance-field-based-foam-for-water-shader/133034/4),
  [shore detection thread](https://forums.unrealengine.com/t/shore-detection-for-water-surfaces/64505/29). -> F3, F5.
- **Flow maps.** Valve (L4D2/Portal 2): a 2D vector per point distorts the
  normal map rather than scrolling it; low resolution (about 4 texels per
  metre), generated in Houdini or painted -- details as summarised by search,
  the slides themselves not read here. [Vlachos, SIGGRAPH 2010](https://www.advances.realtimerendering.com/s2010/Vlachos-Waterflow(SIGGRAPH%202010%20Advanced%20RealTime%20Rendering%20Course).pdf),
  [Grimes, GDC 2011](https://www.hlportal.de/files/GDC2011_BronwenGrimes_NonstandardTextures.pdf).
  Our ripples already use the two-phase scheme per vertex; a flow *map* is
  what lakes need for currents toward outlets (F6).
- **River into lake in Unreal.** Rivers have no waves and use dedicated
  *River to Lake* / *River to Ocean* transition materials; elsewhere an
  *Overlap Material Priority* decides. Users still report hard seams at such
  junctions (2026 threads), so a transition material alone does not solve it.
  [Unreal: meshing and surface rendering](https://dev.epicgames.com/documentation/en-us/unreal-engine/water-meshing-system-and-surface-rendering-in-unreal-engine),
  [forum: hard transition river/lake](https://forums.unrealengine.com/t/hard-sharp-visual-transition-between-river-and-lake-components/2731263). -> F7, F8.
- **Crack-free water meshes.** CDLOD: quadtree of regular grids, vertices
  morph between levels, no T-junctions. [Strugar CDLOD code + paper](https://github.com/huiwy/CDLOD). -> F4.
- **Shadow acne on steep slopes.** Slope-scaled depth bias plus a small
  normal offset is the robust combination; keep both minimal to avoid peter-panning.
  [Microsoft: improving shadow depth maps](https://learn.microsoft.com/en-us/windows/win32/dxtecharts/common-techniques-to-improve-shadow-depth-maps),
  [DigitalRune: shadow acne](https://digitalrune.github.io/DigitalRune-Documentation/html/3f4d959e-9c98-4a97-8d85-7a73c26145d7.htm). -> F11.
- **Riverbeds.** Procedural Riverscapes carves beds by combining compact
  elevation modifiers along the course, cross-sections by Rosgen class and flow;
  the water surface is a blend of flow primitives (ripples, turbulence, eddies),
  editable per primitive. [Peytavie et al. 2019](https://www.cs.purdue.edu/homes/bbenes/papers/Peytavie19CGF.pdf).
  Unreal carving has falloff by width or angle, an edge offset (flat shore) and
  blend modes. -> F10.

## 4. Work plan v1 (after round 1)

A patching plan: fix each finding where it is.

| Step | What | Fixes |
|---|---|---|
| v1-1 | Open water (a rect without mask, the terrain sea) is water only where the ground is below its level | F1 |
| v1-2 | Isolate the dark rim (edge alpha vs caustic transmittance), fix it | F2 |
| v1-3 | Edge fade and foam by vertical depth in metres | F3 |
| v1-4 | Lake mesh without T-junctions (uniform cells, or subdivided runs) | F4 |
| v1-5 | Ripples: per-body wind, a second scale, slow variation, calm by depth | F5 |
| v1-6 | Per-lake flow map solved toward outlets | F6 |
| v1-7 | Overlay depth-tested against other water | F7 |
| v1-8 | Bank slope + no trench under lakes in `carve_river` | F10 |
| v1-9 | Terrain shadow: slope bias + normal offset | F11 |
| v1-10 | Physics uses the river as drawn (eased path shared CPU-side) | F12 |
| v1-11 | River current pushes swimmers and floaters | F13 |
| v1-12 | Snap a drawn river to water, with a "joins Lake 2" preview | F15 |
| v1-13 | Path editing: insert/remove/extend/split/merge, depth per point | F16 |
| v1-14 | Lake level in the Inspector for any lake | F17 |
| v1-15 | Look presets, "match what it joins" | F18 |
| v1-16 | Cache river builds; grid for the join search | F14 |

## 5. Research, round 2 (broader)

**How shipped systems put many bodies together.** All three looked at
converge on one idea: *the bodies are inputs; one top-down data layer is the
truth; one surface reads it.*
- Unreal: rivers, lakes and oceans "use the same mesh" so they "blend
  seamlessly together" -- a camera-centred quadtree of tiles, each lower level
  half the vertices, morphing between levels. Each body renders itself into a
  *Water Info Texture* through its *Water Info Material* (with *Shape
  Dilation*); river point velocity "is written to a flow map"; *Affects
  Landscape* makes the terrain height part of the water depth; *Exclusion
  Volumes* cut dry holes; priority decides overlaps.
  [Meshing](https://dev.epicgames.com/documentation/en-us/unreal-engine/water-meshing-system-and-surface-rendering-in-unreal-engine),
  [Water Body Actors](https://dev.epicgames.com/documentation/en-us/unreal-engine/water-body-actors-in-unreal-engine),
  [AWaterZone API](https://dev.epicgames.com/documentation/unreal-engine/API/Plugins/Water/AWaterZone).
- Crest: inputs are "rendered from a orthographic top down perspective to
  'print' the data onto the water" -- height, flow, foam, clip; water bodies
  switch off tiles outside their area; a clip surface carves dry holes.
  [Crest: Water Inputs](https://crest.readthedocs.io/en/stable/user/water-inputs.html),
  [Clipping](https://crest.readthedocs.io/en/stable/user/clipping.html),
  [Water Bodies](https://crest.readthedocs.io/en/stable/user/water-bodies.html).
- Unity HDRP has current maps, deformers and foam generators for its water
  surfaces (from documentation listings only; that they write into the
  surface's data rather than add geometry is our reading, and the Unity 6
  rename to "water decals" is a forum claim).
  [HDRP Water](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.0/manual/water.html),
  [Deform a water surface](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.0/manual/water-deform-a-water-surface.html),
  [2022 LTS water blog](https://unity.com/blog/engine-platform/new-hdrp-water-system-in-2022-lts-and-2023-1).

This answers the design question v1 left open. v1 keeps every body its own
mesh with its own settings and adds special cases where they meet (overlay,
run-on, ease, priority). The engines above give the blend **one place**: where
two bodies touch, the surface, the shading and the physics all read one level,
one flow and one look from the same texel. That does not make joins free --
Unreal users still report hard seams at river/lake junctions (section 3) --
but it turns F6, F7, F8, F12 and most of F1/F3 from per-case patches into one
blend to get right. So the map is gated by a spike (W2.0) before anything is
retired for it.

What a 2D level map cannot hold, and how the plan keeps it:
- **Waterfalls** -- near-vertical sheets are not a height per texel: they stay
  separate geometry (from the river path, as now).
- **Narrow streams** -- at the presets' 2 m cells a 1-2 m stream is one or two
  texels: rivers narrower than about three texels keep their ribbon (shaded
  from the map), or the map gets finer tiles along rivers.
- **Water not over a terrain** -- pools and rects on structures keep their own
  draw; the map is per terrain.
- **Across-the-river position** -- the shaders use `inAlong.y` (-1..1 across)
  for rapids foam and bank swell: the map gets a channel for it, or ribbons
  keep providing it.

**Simulating the water instead of describing it.** The virtual-pipe shallow
water model (Mei et al., PG 2007; Stava et al. 2008: interactive, tiled, >= 20
fps) moves water between heightfield columns as flux -- lakes fill to their
rims, rivers find their channels, velocity comes out for free.
[Stava 2008](https://www.cs.purdue.edu/homes/bbenes/papers/Stava08SCA.pdf),
[Dagenais 2018](https://diglib7.eg.org/bitstream/handle/10.2312/vriphys20181067/045-054.pdf).
Too costly and unpredictable to own the runtime look, but a good *editor bake*:
settle the water once, write its flow (around rocks, through confluences) into
the flow layer.

**Waves for big water.** Tessendorf FFT with a JONSWAP spectrum and
directional spreading; several cascades with different tile sizes hide the
repeat. [Tessendorf notes](https://jtessen.people.clemson.edu/reports/papers_files/coursenotes2004.pdf),
[ocean rendering part 1](https://rtryan98.github.io/2025/10/04/ocean-rendering-part-1.html),
[Godot ocean cascades](https://github.com/sebbasim/GodotOceanWaves),
[Atlas GDC 2019 (WaveWorks: wakes, explosions, buoyancy)](https://gpuopen.com/gdc-presentations/2019/gdc-2019-agtd6-interactive-water-simulation-in-atlas.pdf).
Our three sines stay for ponds; seas and big lakes need this.

**Wet shore.** Porous ground (sand, soil) gets darker and more specular when
wet. [Jensen et al., Rendering of Wet Materials](https://graphics.cs.yale.edu/publications/rendering-wet-materials),
[Real-time wetting of porous media](https://hal.archives-ouvertes.fr/hal-01026512).
A band above the waterline, from the same water-level data, sells the edge
more than any water-side fade.

**Underwater.** Snell's window (~97 degrees) with total internal reflection
outside it; a practical two-phase method (flat-surface Snell transform, then a
screen-space wave pass). [Snell's window](https://en.wikipedia.org/wiki/Snell%27s_window),
[Liu et al. 2020](https://hanhonglei.github.io/Resources/author%20copy-2020%20VRIH-Two-phase%20real-time%20rendering%20method%20for%20realistic%20water%20refraction.pdf),
[Monzon et al. 2024](https://graphics.unizar.es/papers/Monzon2024underwater.pdf).
Unreal notes its underwater post-process switches hard between bodies with
different looks -- one more argument for one data layer.

**Gameplay queries.** Unreal exposes the water at a point (level, depth,
velocity, normal) to gameplay ([GetWaterSurfaceInfoAtLocation](https://dev.epicgames.com/documentation/unreal-engine/BlueprintAPI/WaterBody/GetWaterSurfaceInfoatLocation));
Atlas exposes enter/leave events. Physics and rendering read the same thing.

## 6. Work plan v2 (the plan to work from)

### What changed after round 2

- **New core step: the water map (W2).** One top-down data layer per terrain
  that every body renders into. If the W2.0 spike passes, it replaces v1-6
  (lake flow becomes a channel of the map), v1-7 (the overlay is retired:
  joined water reads one surface), v1-10 (physics samples the map), and covers
  F8 (priority in the map). If it fails, v1-6 and v1-7 come back as they were.
- **v1-1 widened:** the terrain sea becomes an ordinary water body (an
  "ocean" WaterComponent, like Unreal's) that renders into the map where the
  ground is below it; the stop-gap fix stays in W0 because it is small and the
  bug is visible now.
- **v1-3 / v1-5 moved onto the map:** vertical depth and shore distance come
  from it; wave attenuation in shallows added (Crest, Unreal).
- **v1-4 split:** a quick crack fix now (W0); the lasting fix is one surface
  mesh for lakes and the sea over a terrain (W5, CDLOD-style).
- **F11's fix made conditional** on the bank slope (W0.4) not removing it.
- **v1-8 widened:** bank falloff (width or angle) and a flat shore edge, as
  Unreal's carving; cross-section by river type later (Peytavie).
- **Added:** body priority; gameplay water query; wet shore; FFT cascades for
  big water; underwater; flow bake by a pipe-model simulation; dry holes.
- **Dropped:** a per-lake flow solver separate from the map; depth-testing the
  overlay.

### W0. Fix what is visibly wrong now (small, each its own commit)

Done for 0.9.27 (uncommitted until released):
- **W0.1** done -- `VulkanWaterPass::set_ground_height` (the editor passes the
  terrains), `lake_has_water`; `GWS_WATER_LOG=1` logs what each river joined.
- **W0.1b** answered -- see F1b.
- **W0.2** done -- the rim was the caustics (gone with `GWS_CAUSTICS=0`, a new
  per-run override): `caustic_sun` now grows from the plain sun over the first
  30 cm of water (caustics.glsl).
- **W0.3** done -- runs stay merged, but every vertex a neighbouring row puts on
  a shared line is on the run's edge too, plus one every quarter swell length
  (capped near 64k quads); the cache key now includes the wave scale.
- **W0.4** done -- `carve_river`: banks at about 35 degrees out to 2.5 half widths;
  the bed set by dry points only and carried flat through standing water
  (`keep` mask from the editor: lakes, the terrain sea). Two new
  terrainbrush_check cases.
- **W0.5** not needed -- the teeth went with the walls on new rivers. Old
  rivers keep their already carved ground.
- **W0.6** done -- `tools/water_swell.glsl`; water_component.h comment.

| Step | What | Verify |
|---|---|---|
| W0.1 | Open water (no mask) counts as water only where the ground is below its level: `LakeRef` gets the ground height there (terrain sampler from the submit loop). River 3 keeps its own flow to the coast. | endtop view A/B: the lower river keeps ripples and flow to the coast; a log of where each join's ease starts |
| W0.1b | Find the teal stretch (F1b): per-draw debug (overlay off, calm/fade written as colour) on the top view; fix what it is | [08](water_report/08_tube_sea_on_vs_off.jpg) view: rippled water throughout |
| W0.2 | Find the dark rim: render with caustics off and with the edge alpha off; fix the one it is (edge alpha by vertical depth, or no caster attenuation where the water has faded) | [01](water_report/01_shore_rim_vs_dry.jpg) view: rim gone, edge still soft |
| W0.3 | Lake mesh cracks: drop the run merging -- one quad per wet square, which shares only whole wet-wet edges with the marching-squares shore polygons, so the mesh is crack-free by construction (~3.5k cells for Lake 2), and the swell moves every cell | [06](water_report/06_grazing_lake.jpg) view: no lines; lake swells |
| W0.4 | `carve_river`: outer bank slope like `carve_path` (falloff width), never cut under a lake's level | [04](water_report/04_bank_vs_dry.jpg)/[05](water_report/05_outflow_vs_dry.jpg) dry views: no walls, no pit |
| W0.5 | Only if the teeth survive W0.4: re-shoot the bank and mouth views dry, tell acne from shadow aliasing, then the smallest fix for that (slope-scaled bias + normal offset, or filtering). The shadow settings reach every object, so check a character and a building too | [04](water_report/04_bank_vs_dry.jpg) dry: no teeth; TestGame contact shadows unchanged |
| W0.6 | Housekeeping: swell function in one include; water_component.h comment | shadersource_check |

### W1. One water query (behaviour)

| Step | What | Verify |
|---|---|---|
| W1.1 | `WaterAt(p)` in scene code: level, depth, flow velocity, normal, which body -- the river as drawn (ease, run-on, taper moved out of the renderer into a shared helper) | new water_check: points at a mouth, a tip and mid-river match the drawn surface |
| W1.2 | Play uses it: swimming, buoyancy, splashes; current pushes swimmers and floaters (drag toward the flow velocity) | TestGame: a crate dropped in River 3 drifts downstream into the sea |

Done for 0.9.27:
- **W1.1** done -- `engine/scene/include/water_shape.h` (`schizo::scene::water`):
  `link_rivers`, `shape_river` (join, ease, run-on, taper, falls, and now a
  per-point `flow`), `river_at`. The renderer builds its ribbons from it and
  play shapes the same rivers at play start (`ScenePlaybackManager::WaterAt`:
  level and current). Normal and "which body" wait for the water map (W2).
  Nine terrainbrush_check cases: mid-river, tip, beside, rapid, into a lake,
  mouth, upstream, open water over high ground.
- **W1.2** done -- swimmers are carried by the current (added to the stroke);
  floating bodies' water drag pulls toward the current, so they drift. Checked
  in MyGame with `GWS_WATER_LOG=1 GWS_TEST_PLAY=5`: River 3 shaped 27 -> 39
  points as drawn; 4.6 m/s down the rapid, the slow drift in the lake and sea.
  Splashes already use `WaterCrossing`, which now reads the shaped river.

### W2. The water map (the core change)

| Step | What | Verify |
|---|---|---|
| W2.0 | **Spike, pass/fail gate.** A minimal map (level, flow, body blend) for MyGame only; draw the Lake 2 -> River 3 outflow and the River 3 -> sea end from it, the overlay off | Pass: both joins at least as clean as the 0.9.26 views ([05](water_report/05_outflow_vs_dry.jpg), [07](water_report/07_river_into_sea.jpg)) and no new seam. Fail: keep the per-body path (v1-6, v1-7) |
| W2.1 | Per terrain, a top-down map over its extent (~1 texel per terrain cell, finer near water later): surface level, flow xy, body id + blend weight, priority; built on the CPU from all bodies (rivers as their drawn ribbons, lakes by mask, ocean where ground < level), rebuilt only when a body or the ground changes | sceneio/terrainbrush checks; debug view of each channel |
| W2.2 | Shore distance (jump flood or CPU BFS from the wet/dry edge) and vertical depth into the map | debug view |
| W2.3 | Lake currents: flow solved over each lake's cells from inlets to outlets (relaxation of a potential), written into the flow channel; rivers write their point velocity | flow overlay arrows bend into the outlet |
| W2.4 | `WaterAt` (W1.1) reads the map; GPU gets it as a texture | water_check unchanged |
| W2.5 | Bodies with priority (Inspector); the higher one wins where they overlap at one level | two overlapping lakes: one clean surface |

W2.0 result (0.9.28): **pass** -- the map goes ahead.
- `engine/scene/include/water_map.h`: a 512x512 grid over where rivers run into
  still water (their stretches with calm < 1): river level, current and look
  (deep, clarity, shallow, wave scale), all stored times w so filtering does
  not pull them to zero. w is 1 as far as the river is drawn, then fades over
  the run-on, its sides softening. Rebuilt only when the rivers change.
- Renderer: a 3-layer RGBA16F image at binding 4, `map_rect` in the frame
  block; lakes and the sea take on the river's current, colour, ripples and
  calm (no swell) by w. A river ending in still water stops where it has
  eased to that water's level -- the overlay is off for those ends (still on
  for river-into-river).
- Views: [09](water_report/09_spike_outflow.jpg) (Lake 2 -> River 3) and
  [10](water_report/10_spike_into_sea.jpg) (River 3 -> sea), 0.9.26 above, the
  map below. The outflow's diagonal edge in the lake is a soft plume now; the
  sea end has no seam (a first try cut the ribbon where it entered the sea and
  showed a step -- it was still above the sea's level there).
- Three terrainbrush_check cases for the map.

W2.1-W2.5 done (0.9.28):
- **W2.1** `WaterField` (water_map.h): one 512x512 grid over the terrains'
  extent (MyGame: 402 m, 0.8 m texels). Per texel: which still body (index),
  its level, current, river flag, depth over the ground, shore distance. Built
  from all bodies: lakes by mask, open water where the ground is below it,
  rivers as drawn. The editor passes the terrains' extent and a version
  (`set_ground_extent`); the renderer rebuilds when the water or the ground
  changes, at most every ten frames (29 ms for MyGame). Uploaded as a second
  2-layer image (binding 5, `field_rect`).
- **W2.2** shore distance (two-pass chamfer) and depth are in the field; W3
  uses them for edge fade and foam.
- **W2.3** lake currents: per body, from the rivers running in to those
  running out -- a relaxed Laplace potential when it has both, else the way
  through the water to / from the one kind, dying away over a few river
  widths; a gentle share (30 %, 0.1-0.8 m/s) of the river's speed. Lakes
  drift their ripples along it. Lake 2 (outlet only): ~0.5 m/s toward River 3
  at its centre.
- **W2.4** play reads the field for still water (level, which body, current)
  and the join map near mouths; rivers stay on their shaped path (narrow).
- **W2.5** `WaterComponent` priority (Inspector, `WATER_PRIORITY=`): in the
  field the higher priority wins, then the higher surface; the losing body's
  fragments are discarded (both passes), so overlaps show one clean surface --
  [11](water_report/11_priority.jpg): a red sheet 0.3 m above Lake 2 at
  priority -1 (top) and +1 (bottom).
- Debug view `GWS_WATER_DEBUG=1..4` (current, shore distance, depth, which
  body) -- [12](water_report/12_field_debug.jpg).
- Four more terrainbrush_check cases (priority, equal priority, depth/shore,
  lake current).
- Left for later: the field is one grid for all terrains (coarser on big
  worlds; per-terrain tiles in W5); its 29 ms rebuild while sculpting could
  move to a job.

### W3. The look from the map

| Step | What | Verify |
|---|---|---|
| W3.1 | Every water draw takes level, flow and look (colour, clarity, wave strength) from the map, blended where bodies meet; the river-end overlay and ease special cases go | river->lake, river->river, river->sea views: one surface, no fade band |
| W3.2 | Edge fade and foam by vertical depth and shore distance (metres, view-independent); foam lines along the shore; waves shrink below half their wavelength of depth | shore + grazing views |
| W3.3 | Ripples: wind per body, two scales, slow variation over the surface, calm near shore, flow-carried | lake + river close-ups: no corduroy |
| W3.4 | Wet shore: ground darkens and shines in a band above the waterline (terrain shader reads the map) | shore view |

W3 done (0.9.29) -- views in [13](water_report/13_w3_lake_before_after.jpg)
(0.9.28 left), [14](water_report/14_w3_tributary_before_after.jpg) (a test
tributary into River 3, 0.9.28 top-left), [15](water_report/15_w3_wet_shore.jpg):
- **W3.1** every draw, rivers too, takes the map's look and current the same
  way, so where two overlap both show one surface; a river into a river now
  stops at the other's level like one into a lake, and the bigger river
  carries its plume. The river-end overlay pipeline and its fade are gone.
  The ease itself stays (it is the shape, not a special case of the look).
- **W3.2** foam band by the field's depth (< 0.4 m) and shore distance
  (< 1.8 m), lines washing in on still water; the edge fades over 8 cm of
  vertical depth (was depth along the view: hard at a grazing look); swell
  x `swell_shoal(depth)` in both water.vert (from the field, per body) and the
  normal.
- **W3.3** two wave sets (the short ones turned 0.8 rad off the wind), each
  wave length jittered, a slow warp, calm and rough patches; still water's
  wind per body (rivers one shared wind); ripples calm toward a shore; each
  wave faded as it nears a pixel. Two fixes found on the way: (1) the rings
  in Lake 2 (also in 0.9.26, stronger since the map) were p = xz * scale with
  a scale blended over the surface -- 50 m from the origin a 1 % change moves
  the pattern half a metre. Now p is xz at one scale and the wave scale shifts
  the strength along the octaves; where two winds meet, both sets are
  evaluated and blended. (2) the ripple cycle must be one constant: the phase
  is t / cycle, so a cycle varying over the surface shears more the longer
  the editor runs. And seen low, the sky reflection takes a toned-down
  normal (a pixel's footprint averages ripples) and a softly folded,
  blurred horizon -- bright arcs before.
- **W3.4** wet shore as a full-screen step at the start of the shaded water
  pass (water_wet.vert/.frag), not in the terrain shader: the field gives
  dry texels their distance to the nearest water and its level (`land`,
  `near_level`, a second chamfer); the shore channel is uploaded signed (+ in
  the water, - on land). Darkens upward-facing ground up to ~0.4 m over the
  water and ~3 m in, with a little sun and sky shine.
- Debug views 5-10 (normal tilt, view depth, refraction only, reflection
  only, swell only, ripples only). One more terrainbrush_check case (135).
- Left: the dark end where River 3's carved channel meets the shallow sea is
  real depth (the channel is deeper than the beach) -- bed shaping (W6.3)
  would soften it.

### W4. Tools

| Step | What | Verify |
|---|---|---|
| W4.1 | Snap: an end drawn near water joins it (end moved in, level matched), with a "joins Lake 2" marker before Finish; same when dragging an end handle | draw a river ending 2 m short of the lake: it joins |
| W4.2 | Path editing: insert / remove / extend / split / merge points, depth per point, flip direction; one undo step each | terrainbrush_check for path ops |
| W4.3 | Any lake: level in the Inspector (seed kept in the component), re-fills its basin | sceneio round trip of the seed |
| W4.4 | Look presets (stream, muddy river, swamp, alpine lake, tropical sea) and "match what it joins" | |
| W4.5 | Editor overlays: flow arrows, depth colours, join markers (from the map) | |
| W4.6 | Optional *Settle water*: a pipe-model shallow-water run on the terrain, baking flow (around rocks, through confluences) into the map | flow overlay around a stamp hill in a river |

W4.1-W4.4 done (0.9.30):
- **W4.1** `snap_to_water` (`water_shape.h`): the nearest still water (its
  shape; open water where the ground is below it) or river within 3 m, and
  a point a little inside it. Only ends snap: the first point when placed,
  the last on Finish, a dragged end handle; Ctrl = as clicked; a ring and a
  "joins Lake 2" label first. `match_river_ends` meets that water's level
  (an end raised to it, a start brought to it); `settle_river_levels` is the
  drag release (in-water end points take the level instead of being sunk to
  the floor). `water_run_along` counts a snapped end at the water's level for
  the direction. `MakeWaterFromRun` keeps other rivers' channels from being
  carved. Tested: a tributary ending 2.0 m short of River 3 and an outlet
  starting 2.2 m outside Lake 2 both join (`GWS_TEST_WATER_CLICKS`).
- **W4.2** Flip, extend (Shift+click from the nearer end, snapping), split
  at a handle, merge (one river's end at another's start): pure functions in
  `water_shape.h`, one undo step each. Inserting or removing single points
  was left out: the path is resampled every 2 m and the handles are every
  Nth point, so the drag already does that job. Depth per point is left for
  a later scene-format change.
- **W4.3** `WaterComponent` seed (`WATER_SEED`, sceneio round trip); the
  Inspector's Level re-fills the basin through `lake_at`, as one undo step.
- **W4.4** Five look presets, and Match what it joins (sea included).
- 12 more terrainbrush_check cases (147), 2 more in sceneio_check (79).

W4.5-W4.6 done (0.9.30) -- views in
[16](water_report/16_w45_overlays.jpg) (depth + joins; flow after Settle) and
[17](water_report/17_w46_settle.jpg) (a rock in River 3: the drawn current,
Settle with the flow arrows, the surface after Settle):
- **W4.5** The renderer keeps the field it last built (`VulkanWaterPass::field()`);
  the Water tool's Flow / Depth / Joins draw from it: arrows at ~30 px over
  wet texels, a depth ramp with metre lines (water view 11, blended over the
  shaded water), and each river end's join from `snap_to_water`.
- **W4.6** `settle_water` (`water_settle.h`): pipe model over the field's wet
  texels (dry = walls, wet but < 3 cm deep = walls), damped flux, CFL step,
  120 s of water time, the last fifth averaged and smoothed one 3x3 pass.
  Held: river ends that join nothing (at their level), the sea and still
  water no river runs into (whole). Speeds scaled to the rivers' drawn mean,
  capped at 2.5x the drawn maximum. The editor runs it on a thread, bakes the
  result per terrain (`TerrainComponent` settled flow, `TERRAIN_FLOW`
  sidecar, sceneio round trip), one undo step. `build_water_field` takes it
  (`SettledAt`); the field marks those texels (river = 2 on the GPU) and the
  river shader takes their direction and half their change of speed (fast
  mid-stream against slow banks sheared the ripples into streaks); Play's
  `WaterAt` takes it too. A baked value running against the drawn current
  (cos < -0.5: a river flipped or redrawn since) is left out, so a stale bake
  never runs a river backwards. MyGame: River 3, 378 cells, 1849 steps,
  10 ms; settled median 3.4 m/s, max 6.4 (drawn mean 3.7, max 4.6). A run
  that ends after another scene was loaded is dropped.
- 5 more terrainbrush_check cases (152: a channel with a rock -- dry on it,
  downstream everywhere, faster beside it, aside just before it; a bake
  against a flipped river gives way, one across it stays), 1 more in
  sceneio_check (80).
- Left for later: Settle is not re-run by itself after the water or the
  ground changes; the bake is on the field's grid (0.8 m texels in MyGame),
  so streams under ~2 m wide get little detail.

### W5. Big water

| Step | What | Verify |
|---|---|---|
| W5.1 | One surface mesh per terrain: a quadtree of morphing grids (CDLOD) drawing lakes and the sea where the map says wet; per-lake meshes retire. Waterfalls, narrow rivers and water off the terrain keep their own geometry (section 5) | perf: water pass ms at 1080p; no cracks at LOD steps |
| W5.2 | FFT waves (JONSWAP, 2-3 cascades) for the sea and big lakes; sines kept for ponds | sea view |
| W5.3 | Far sea to the horizon; far plane past 1 km for water | |

### W6. Later

| Step | What |
|---|---|
| W6.1 | Underwater: fog and colour by the body above, surface from below with Snell's window, waterline across the camera |
| W6.2 | Dry holes (boat hulls, caves) as clip shapes into the map |
| W6.3 | Riverbed cross-sections by river type (Peytavie / Rosgen) |
| W6.4 | Cache river builds; grid for joins (only if W5.1 has not retired them) |

W5 done (0.9.31) -- the sea in [18](water_report/18_w5_sea.jpg) (v0.9.30's
sines, the FFT waves to the horizon, close up):
- **W5.1** `water_lod.h`: `select_water_lod` -- roots on a world-aligned
  lattice, a node split while the camera is within `range(level - 1)`
  (3 sqrt2 node sizes, doubling a level), 32 x 32 quads a node, 0.5 m
  quads at level 0, 10 levels; `lod_vertex` slides odd vertices onto the
  coarser grid from 70 % of a level's range (CDLOD). Nodes the field says
  are dry (prefix sums of its wet texels) and those out of view (four
  frustum planes) are left out. The vertex shader builds the grid from the
  node (no vertex buffer). Rect water and the sea use it; **lakes keep their
  marching-squares meshes** (their shoreline is exact; a CDLOD lake would
  need its edge clipped per pixel against the shape -- not done, no A/B
  showed it better) and rivers their ribbons. terrainbrush_check: every
  place covered once over 8 km, neighbours at most one level apart, no
  cracks (fine edge vertices land on coarse ones: 487 nodes, levels 0-7,
  236 level edges), dry nodes left out. MyGame: water 0.32 ms before and
  after; the 4 km test scene with the whole screen sea: 1.8 ms.
- **W5.2** `water_fft.h` (spectrum: JONSWAP, cos^2 spreading downwind,
  wind 10 m/s, fetch 100 km, 256^2 per patch, patches 250 / 37 / 5.3 m, each
  taking one band of wavelengths), `VulkanWaterWaves` (three compute
  passes a frame: spectrum at time t from a fixed Gaussian draw; radix-2
  inverse FFT in shared memory, rows then columns; sign and pack into
  displacement (x, height, z) and slope (x, z), rgba16f arrays, bindings 6
  and 7). Units: significant height 1 m, times 2 x *Wave height*; *Wave
  scale* / 14 stretches the patches. Used where `big_water` (the sea, or
  150 m+ both ways): `water.vert` / `water_river.vert` move each vertex
  (height and sideways), the fragment stage takes the slope at the rest
  position (passed as `inAlong`, also used for the field and map lookups,
  so they stay put under the sideways shift); the finer patches fade by
  distance (37 m at 400-1200 m, 5.3 m at 40-160 m). The caustic casters
  see the eye's position (last frame's) so they fade the same. Play keeps
  the flat level. terrainbrush_check: the spectrum's peak at the JONSWAP
  peak frequency (62 m waves), nothing upwind, bands within each patch's
  resolution. The compute runs once a frame in its own GPU zone
  (*WaterWaves*: 0.12 ms), only when some water has the waves
  (`GWS_WATER_FFT=0` turns them off); MyGame's water and caustics passes the
  same within noise (900-frame medians: water 0.33 / 0.31 ms, caustics
  2.58 / 2.75 ms with / without).
- **W5.3** `TerrainComponent` *Sea to the horizon* (`TERRAIN_WATER_HORIZON=1`,
  sceneio round trip): the grid runs 40 km round the camera; the water pass
  draws with its own projection, far plane 60 km (`extend_far`), and keeps
  the scene's for reading depth (SSR uses only xy). The caustics see 250 m
  of it round the camera.

W6 done (0.9.31) -- [19](water_report/19_w6_underwater.jpg) (under Lake 2
across and up, the waterline, under the sea),
[20](water_report/20_w6_dry_volume.jpg) (a dry volume in Lake 2):
- **W6.1** `VulkanWaterPass::find_camera_water`: over the terrains the
  field (the still body there, or the river whose ribbon holds the camera,
  and the level), off them open water whose rect or horizon holds it over
  ground below it. Then, at the end of the water pass, `water_under.frag`
  over the screen twice (the scene x what gets through, then + what
  scatters in): per pixel the near-plane point against the waves there
  (the waterline, with a thin dark line), the water to the scene or to the
  surface plane, water.frag's absorption (1.6, 0.85, 0.55) / clarity, its
  deep-to-shallow colour lit by sky and sun, dimmer with depth, brighter
  toward the sun. `water.frag` from below: refract out (1.333) with half
  the ripples' tilt; inside Snell's window the sky (or the scene above) and
  the sun, Fresnel toward the mirror at the edge; past it the water below.
  The editor skips clouds, shafts and froxel fog while no wave can reach
  the lens (`air_hidden()`: more than twice the wave height + 0.3 m under).
  Validation clean.
- **W6.2** `DryVolumeComponent` (box / ellipsoid, size; `DRY_VOLUME=`,
  sceneio round trip; Create menu, Add Component, Inspector). The 8
  nearest the camera go to the water pass as world-to-unit rows in the UBO;
  `water.frag` (both phases) and `water_caustic.frag` discard inside, and a
  camera inside one is not under the water. Play's
  `WaterAt` answers "no water" inside one (`UpdateDryShapes` each frame).
  Not in the map or the field (shores and currents stay). terrainbrush_check:
  a turned, scaled box and an ellipsoid.
- **W6.3** `RiverBed` (`terrain_hydrology.h`): Round / V / Flat / Meander
  after Rosgen's A-B, D-F, C-E types and Peytavie et al.'s cross-sections.
  `river_bed_depth(shape, across, bend)`, `path_bend` (turn over a reach,
  times the half width), `river_bed_at` (the section, rounded off ahead and
  behind so the points' cuts join; Round stays the exact old disc). Both
  `carve_river` and `carve_path` take it; `WaterComponent::river_bed`
  (`WATER_BED=`), the tool's choice for new rivers, the Inspector for
  later cuts. terrainbrush_check: in the middle every shape is its depth;
  half way out Round 3/4, V 1/2, Flat 1; in a 12 m bend Meander 0.66 m deeper
  outside and 0.24 m shallower inside than Round.
- **W6.4** `upload_rivers` keeps its last build (shaped rivers, their
  vertices and draws) and reuses it while a key of everything it reads is
  the same (the rivers' paths and looks, the still water and its masks, the
  ground's version). Timed first: joining and shaping is ~0.04 ms for
  MyGame's one river, 3.6 ms for 40 rivers of 200 points; with the cache
  0.014 ms (the key). `GWS_WATER_LOG=1` prints it every 120 frames. The grid
  for joins is not done: with the cache, linking runs only on an edit.

The rest of W5/W6 (0.9.31) -- [21](water_report/21_w5_w6_rest.jpg) (shafts
under the sea; Play under the sea; Lake 2 as its mesh and on the grid):
- **Big lakes on the grid.** `add_lake` draws a lake 150 m or more across
  over the terrains as open water (the LOD grid) with `river.y = -1`:
  `water.frag` and `water_caustic.frag` keep only where the field's signed
  shore distance (bilinear: a smooth line between texels) is in the water
  and the body is this lake. Smaller lakes keep their mesh (an exact shore
  however coarse the field). `GWS_WATER_GRID_LAKES=1` puts every lake on
  the terrains on the grid, 0 none: Lake 2 both ways matches (water
  0.44 / 0.48 ms grid / mesh).
- **Play on the waves.** `VulkanWaterWaves` copies the shift images back
  each run (a ring of 3 host buffers, 1.5 MB, read two runs back: two frames
  in flight); `VulkanWaterPass::surface_offset(xz)` finds the still water
  there (as `find_camera_water`) and gives the height the waves lift it --
  the FFT waves (one step back to the rest position, the patches weighted
  by distance as drawn) or a pond's three sines, by the field's depth as
  `swell_shoal`. Play's `WaterAt` adds it to still water (`SetWaveOffset`),
  so swimming, floating, splashes and crossings follow the drawn surface.
  The terrain's sea to the horizon goes on past the terrain in Play too
  (it stopped at the terrain's edge). The 4 km test scene, Play, the sea at -0.81:
  the water at the player -0.67 .. -0.93 over 7 s (`GWS_TEST_LOG_PLAYER`
  prints it).
- **Wave speed.** The FFT waves run on their own clock: the frame's time
  stepped at the *Wave speed* of the biggest water that has them (one set
  of waves serves all of it; a change carries on from where they are).
- **Light shafts under the water** (`water_under.frag`): 20 steps along the
  view, the first 30 m; at each the sunlight let down through a moving
  focus pattern where it came in, dimmed down from the surface and on to
  the eye; brighter toward the sun. Interleaved-gradient offsets. Under
  the sea full screen the water pass is 1.07 ms (0.72 without). Each step
  tests the sun's shadow map (binding 8, the matrix in the UBO): a bank, a
  rock or a swimmer between it and the sun cuts the shaft.
  `GWS_WATER_DEBUG=13` shows that test on what the eye sees under the water
  (lit white, shade red); it matches the bed's own shadows. A 3 x 12 x 6 m
  pillar in the sea, sun 25 degrees: behind it the shafts drop by up to
  27/255 over 13% of the view; in Lake 2 (1.5 m deep) under 1/255.
  [22](water_report/22_w6_shade_waterline.jpg)
- **No sparkle in the waves' slope:** `fft_slope` reads with `textureGrad`
  from derivatives taken where every pixel runs them.
- **Play under the water** seen: `GWS_TEST_PLAY` + `GWS_TEST_PLAY_CAMERA`
  under the sea -- Snell's window, the shafts, the player swimming.
- **The air's effects stop at the waterline.** The under-water view is its
  own pass (`execute_under`) after the clouds, air shafts and froxel fog:
  right after the water draws, the view is copied into the scene copy, and
  below the waterline the pass writes that copy seen through the water
  (no blending; above it, it discards). A straddling camera in thick fog:
  above the line fogged, below it the same as with the fog off but for
  exposure (one ratio, 1.10-1.15, spread under 0.01). Under the sea full
  screen: water 0.70 ms + under 0.42 ms. The transparent pass still draws
  after it, so glass and particles within wave reach of the surface keep
  the air's fog (as within 0.5 m before).

**Order.** W0 now (one release; each step small and visible). W1 next, since
it fixes behaviour with no renderer risk. W2.0 decides whether W2-W3 go
ahead as written. W2 before W3 -- the map must exist before the look can come
from it. W4.1-W4.3 can go alongside W2/W3. W5 and W6
when the map has held up.

**Every step:** build; terrainmat, terrainbrush, sceneio, shadersource,
includes, componentstamp checks; A/B screenshots of the views in
[water_report/](water_report/) against v0.9.26 (the commands are in this
document's evidence note); water pass GPU time.
