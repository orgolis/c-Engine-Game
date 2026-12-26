# Lighting

What a light can do, how shadows and ambient light work, and what each quality
preset switches on. The lighting itself is one deferred pass
(`vulkan_lighting_pass.*`, `tools/lighting_pass.frag`). How a surface answers
light is in [MATERIAL-AND-PBR-SYSTEM.md](MATERIAL-AND-PBR-SYSTEM.md).

## Lights

A light is a component on an entity. It shines along the entity's forward
direction, so the entity's rotation aims it.

| Type | Settings of its own | Its shadow |
|---|---|---|
| Directional (the sun) | | rays, or a shadow map near the camera |
| Point | range | rays only |
| Spot | range, inner and outer angle, a cookie texture | rays only |
| Area (a rectangle) | size, range, two-sided | none |

- All of them have a colour, an intensity and **Cast Shadows**. **Temperature**
  (in Kelvin) sets the colour; a colour picked after it stays, also in the file.
- Up to 128 lights are lit in a frame. A light whose range cannot reach the view
  is left out before that.
- Every lit pixel goes through every light in the list, so the cost grows with
  the number of lights in view.
- All spot lights share one cookie texture: the last one loaded.
- A scene without a directional light gets a default sun that casts no shadow.

A scene file also keeps a light's shadow quality, bias, filter radius, planes and
cascades, its volumetric intensity and a spot light's falloff. The renderer reads
none of them, so since 0.9.52 the Inspector does not show them.

## Shadows

**With ray tracing** (Post-Processing > Ray-traced shadows) a pixel asks the
scene directly. *Shadow rays* is how many rays a pixel spends on each light, 1 to
8, and the cost grows with it. *Light scattering* softens the edge, and *Light
persistence* is how much light still reaches the core of a shadow.

**Without it** only the sun casts a shadow: one 2048 x 2048 map that follows the
camera and covers about 30 m around it, with contact shadows up to 40 m away.
Point and spot lights then light through walls.

**What the rays see** (`vulkan_rt_scene.cpp`) takes memory for every model in it,
so only what a ray can meet is there (`vulkan_rt_reach.cpp`):

- The sun's rays start within the shadow distance and go 1000 m towards the sun:
  what stands in that tube is in, a good way beyond the shadow distance's edge
  too, and the rest of the map is not.
- A lamp's rays end at the lamp: what stands as near to it as its light can be
  seen.
- With DDGI, ray-traced reflections or ray-traced occlusion, everything.

Some frames after it was built, a structure is copied to one of the size it really
needs. One that was in no reach for ten seconds is let go, and one goes with its
mesh. New ones take at most 128 MB a frame; a large scene fills over a few frames.
When nothing traces rays for two seconds, all of it is let go. The debug switch
*Ray tracing keeps everything* (`GWS_RT_ALL`) does none of this, to compare.

GPU-drawn foliage is not in the ray-tracing scene. While rays are on, the shadow
map carries the foliage and covers up to 160 m, and a pixel takes the darker of
the two answers. Clouds dim the sun under both.

## Ambient light and global illumination

- **Ambient / sky light.** One strength for both the flat ambient light and the
  light from the sky. At 0 a surface that no light reaches is black.
- **Sky.** A scene's HDR image (`SKY_HDR`), or a procedural sky without one.
- **Ambient occlusion.** Six techniques: SSAO, HBAO, HDAO, GTAO (the default),
  VXAO and ray-traced. The choice is remembered. A technique the GPU cannot run
  falls back to GTAO.
- **Global illumination (DDGI).** 864 probes in a grid measure the light around
  them every frame. It needs ray tracing and is off in every preset; drag its
  intensity above 0 to switch it on. *Fit grid to scene* places the probes.
- **Clouds.** Volumetric, drawn at half size and smoothed over time. They cast
  shadows on the ground.

## What each quality preset switches on

| | Low | Medium | High |
|---|---|---|---|
| Render scale | 0.5 | 0.75 | 1 |
| Ray tracing | off | off | on |
| Shadow rays | 1 | 4 | 8 |
| Ambient occlusion | off | on | on |
| Reflections | off | off | on |
| Clouds | off | off | on |
| Light shafts | off | off | on |
| Volumetric fog, where the scene has fog | off | on | on |
| Caustics | off | low | medium |
| Shadow distance | 60 m | 120 m | 250 m |
| Detail distance | 0.75 | 1 | 1.5 |

Render scale and ray tracing take effect at the next start. The settings are kept
per machine (`editor/src/render_settings.cpp`), and an exported game has its own
file.

## Light through things (0.9.3)

### Caustics

The sun through glass and water, and off mirrors, lands focused and coloured.
`VulkanCausticsPass` (`vulkan_caustics_pass.cpp`, shaders `tools/caustic_*`)
works in an orthographic light space fitted to the casters within 16 m of the
camera:

1. **Casters** -- transmissive materials (`CAUSTICS=auto`), anything with
   `CAUSTICS=on` (a mirror, polished metal), and water -- are drawn from the sun
   into a small G-buffer: depth, normal, what each lets through (its tint).
   Transmissive volumes also draw their backs, so light bends twice.
2. **Receivers** -- the opaque surfaces under them -- are drawn into a depth map
   with no bias (the shadow map's bias showed as stripes beside shadows in water).
3. **Photons** (`caustic_photons.comp`): a grid of rays from the sun, one per two
   texels, each refracted or reflected by the caster it meets and followed to the
   receiver it lands on. A ray that leaves the sun's view (a mirror throwing
   light onto a wall in shade, water lighting the underside of a bridge) is
   followed in the camera's depth instead and lands in a screen-space buffer.
4. **Splats**: the photon grid is drawn as a mesh of triangles where the rays
   landed; each triangle's brightness is its area at the caster over its area
   where it landed -- light converging is bright, spreading is dim.

The lighting (`caustics.glsl`, bindings 19-24) replaces the sun's shadow test
behind a caster with the caustic: a point behind glass gets what the glass let
through, where it went (`caustic_sun`). Only the first opaque surface under a
caster receives it; deeper points keep the shadow map's answer. The screen
buffer adds what mirrors and water threw where the sun cannot see.

Transmissive casters in the caustics' range are left out of the sun's shadow
map: their caustic is their shadow.

Setting: Post-Processing > Caustics (Off, Low 512, Medium 1024, High 2048
texels; the presets pick Off / Low / Medium). About 1 ms of GPU at Medium in the
test game. `GWS_CAUSTICS_DEBUG=1|2` shows the screen caustics / the sun's
caustics.

### Pictures that are only there when used

Some effects draw into pictures of their own. Those of the caustics (up to 260 MB),
of the water (12 bytes for each pixel of the scene), of see-through surfaces (33
bytes a pixel) and of the volumetric fog (21 MB) are made when the scene first has
such a thing, and let go 7200 frames after the last of it; a texel stands in for
them meanwhile. Making them waits for the GPU once. The debug switch *Keep every
effect's pictures* (`GWS_KEEP_TARGETS`) holds them always, to compare.

### Light shafts and volumetric fog

Both read the same caustics (`caustic_sun_volume`): between a caster and what it
lights, the light in the air goes from the caster's tint (near it) to the
caustic it makes where it lands -- a shaft under stained glass is its colour,
shafts down through water are the caustic's lines drawn out.

The **light shafts** (`volumetric_light.comp`) march the sun's shadow from the
eye. In a scene with fog (its Atmosphere, below) they are in that air -- its
density, its glow toward the sun, its sunlight; in a scene without, the pass's own
haze (Post-Processing > Volumetric Light). Before 0.9.4 they always used that haze,
0.03 per metre with a strong forward glow, and a low sun in view whited out half
the screen.

The **volumetric fog** (`VulkanFroxelFogPass`, rebuilt in 0.9.3) is a 160x90x64
froxel grid:

- **Scatter** (`froxel_scatter.comp`): per froxel, the medium -- the height fog,
  drifting wisps (noise moved by the wind), the scene's fog volumes -- lit by the
  sun (filtered shadow, the clouds' shadow, glass and water), every point and
  spot light from the lighting's own light buffer (cones and cookies), and the
  sky. Two Henyey-Greenstein lobes (forward, plus a share scattered back).
- **Temporal**: each frame samples a different depth inside each froxel (a
  Halton sequence) and blends with last frame's volume reprojected; smooth, no
  slices. A camera jump (over 8 m) or a resize starts over.
- **Integrate** front to back, **composite** onto the lit image; transparent
  surfaces fog themselves from the same volume.

Before 0.9.3 the fog's phase function took the scattering angle with the wrong
sign: fog was darkest looking toward the sun. It is now brightest there, like
the light shafts and clouds.

### A scene's atmosphere (0.9.4)

The fog is the scene's, saved with it like its sky: Inspector > Scene Environment
(nothing selected) > **Atmosphere** -- Fog on or off, density, the height it lies
below and how fast it thins above, range, colour, the sky's light in it, sunlight,
glow toward the sun, back scatter, lamps, wisps and their size and wind. In the
scene file:

```
FOG=1,0.0032,14,0.07,260         # on, density, height, thins above, range
FOG_COLOUR=1,0.98,0.95
FOG_AMBIENT=0.32,0.38,0.48       # the sky's light in it
FOG_LIGHT=1.1,0.55,0.25,1.5      # sunlight, glow toward the sun, back scatter, lamps
FOG_WISPS=0.3,26,1.0,0,0.45      # amount, size (m), wind (m/s)
```

The volumetric fog runs where the scene has fog or fog volumes, and the player's
quality allows it: Post-Processing > Volumetric Fog **Allowed** (the render
setting `FROXEL`; on at Medium and High, off at Low). A scene without fog costs
nothing and looks as it did. Before 0.9.4 the fog was one global setting, off at
every preset; a settings file from then gets what its preset gives now. About
0.2 ms of GPU at 1080p.

### Fog volumes

`FogVolumeComponent` (Add Entity > Fog Volume, or Add Component > Fog Volume): a
box or sphere of its own fog, placed, turned and scaled by its entity -- mist in a
hollow, smoke in a hall, a glowing cloud. Shape, size, colour, density (per
metre), glow (its own light) and a soft edge. The 16 nearest the camera within
the fog's range render. They show where the quality allows the volumetric fog,
with or without the scene's own fog.

## Shadow and detail distance (0.9.5)

Post-Processing > Quality:

- **Shadow distance** (`SHADOW_DISTANCE`, metres; Low / Medium / High 60 / 120 / 250): how far
  from the camera the sun's shadow reaches. It fades over the last 15%; beyond it the ground is
  lit and no shadow ray is traced. Carried in the directional light's record (its unused radius).
  Without ray tracing the shadow map covers about 30 m around the camera; its edge now fades
  instead of cutting off. Contact shadows stop at 40 m.
- **Detail distance** (`DETAIL_DISTANCE`, a multiplier; x0.75 / 1 / 1.5): every mesh's LOD
  distances (`Mesh::set_lod_distance_scale`), how far out the ground stays fine
  ([The ground](WORLDS_AND_WATER.md#how-it-is-stored-and-drawn)), every foliage layer's draw
  distance (and the instance budget with it), the light shafts' reach. glTF and cooked meshes
  switch LOD by their own size (16, 40, 90 times their bounding radius) instead of fixed metres.
- Caustics cover 16 / 24 / 36 m around the camera at Low / Medium / High.
- **Skip back sides early** (`CLUSTER_BACKFACES`, 0 or 1; off to begin with, in no preset, in
  exported games too): a detailed model's groups of about 100 triangles that only show their
  backs are left out before the graphics card gets them (`VulkanGBuffer::set_cull_cluster_backs`).
  Without it the card drops those triangles one by one, after working out their corners. The
  picture is the same either way. It is asked of models in full detail that are drawn from one
  side: glTF and the built-in shapes, OBJ when its normals agree with its triangles; not of
  characters, terrain and plants, nor of an open part whose material has
  [two sides](MODELS_AND_COLLIDERS.md#surfaces-with-two-sides).

Ray-traced shadow rays start lifted off the surface by an amount that also grows with the
distance from the camera. Far ground is drawn with fewer triangles than the rays meet, up to
half a pixel off. Without the lift it shadowed itself in speckles that crawled whenever the
camera moved.
Particles have no distance limit.

## Ray-traced AO cost (0.9.21)

RT AO (AO technique 5) runs at half the view's resolution, and casts 8 rays a
pixel when it has a history to blend into (32 on the first frame or after a
cut). The bilateral blur and the lighting's filtered read hide the step. It
went from 11.5 to 0.7 ms at 1920x1032 on an RTX 3060.

## The camera's depth (0.9.52)

The depth buffer holds 1 at the camera's **Near** and 0 at its **Far**: nearer is greater. A
pixel where nothing was drawn, the sky, holds 0. This way round a 32-bit float is as exact far
away as it is up close, to about a ten-millionth of the distance. So **Far** can be what the
map needs, 20 or 100 km, and **Near** can stay at 10 cm.

- The engine's cameras make their projection as glm does. `camera_depth()`
  (`engine/renderer/gpu/vulkan/camera_depth.h`) turns its depth round, once, where the frame's
  camera is handed to the renderer.
- Pipelines that test against it use `GREATER`, and it is cleared to `kFarDepth`.
- Shaders include `tools/depth.glsl`: `depth_is_sky()` and `depth_view_ray()`.
- The shadow map, the caustics and the voxels have a depth of their own, the usual way round.

`cameradepth_check` holds the rules.

## Changing the shaders

`python tools/regen_spirv.py` builds every shader that changed, so also all three
variants of the lighting shader (ray tracing with and without the subgroup vote, and
no ray tracing). `shadersource_check` fails when one is out of date.
