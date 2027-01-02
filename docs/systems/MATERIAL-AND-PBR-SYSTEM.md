# Materials and physically based shading

Every lit surface in the engine is shaded by one model: one GLSL file,
`tools/pbr_brdf.glsl`, included by the deferred lighting pass, the forward
transparent pass, the reflection passes and the DFG table's compute shader, so
a surface looks the same whichever pass draws it. Its CPU mirror,
`engine/renderer/include/pbr_brdf.h`, is what `tools/pbr_check` integrates to
prove the model conserves energy. (0.9.2 rebuilt the model; this page describes
the engine as it is.)

## The surface model

| part | what |
|---|---|
| specular | GGX (Trowbridge-Reitz) distribution, height-correlated Smith visibility, Schlick Fresnel |
| multiple scattering | the energy a single-scatter GGX lobe loses on a rough surface is put back in proportion to F0 (Fdez-Agüera); a rough white metal reflects all the light it receives, not 37% less |
| diffuse | Lambert, weighted by what the specular lobe does not reflect (its directional albedo) -- diffuse plus specular never exceeds the light received |
| F0 | metals: their base colour; dielectrics: `0.16 · reflectance²` (reflectance 0.5 = F0 0.04, an IOR of 1.5) |
| F90 | 1, except below F0 0.02 (no real material): there the grazing reflection fades too, `saturate(50 · F0)` -- a reflectance of 0 is fully matte |
| clearcoat | a second GGX lobe on top (F0 0.04, its own roughness); the layer below is darkened by what the coat reflects |
| sheen | a Charlie lobe of its own colour (cloth, velvet, dust); the layer below is scaled by what the sheen takes |
| image light | split-sum: the irradiance map for diffuse, the prefiltered map at the surface's roughness for specular (at the coat's and the sheen's for theirs), weighted from the DFG table |
| occlusion | SSAO times the material's own occlusion darkens the image light; specular occlusion (Lagarde) and a horizon term keep reflections out of creases and out of the surface; the material's occlusion also micro-shadows direct light (Chan) |

Roughness is perceptual (what the material says); the lobes use `α = roughness²`,
clamped so a mirror's highlight stays finite.

### The DFG table

`ibl_brdf_lut.comp` bakes a 256² RGBA16F table indexed by (N·V, roughness):
`x, y` the split-sum scale and bias of the GGX lobe (with the same visibility
term the lights use), `z` the sheen lobe's directional albedo. It is baked once
with the environment (`VulkanEnvironmentMap`).

## Materials

A material is a `.mat` file: text, one key per line, changed in the Inspector
or by hand. The surface model's keys:

```
BASE_COLOR=0.55,0.02,0.03,1
METALLIC=0.3
ROUGHNESS=0.6
REFLECTANCE=0.5            # a dielectric's F0 = 0.16 r^2: 0.5 plastic, stone, wood, skin;
                           # ~0.35 water; up to 1 gems. (IOR=1.33 is read as the same F0.)
CLEARCOAT=1                # a clear layer: car paint, varnish, lacquer (0 none)
CLEARCOAT_ROUGHNESS=0.03
SHEEN_COLOR=0.9,0.45,0.75  # cloth, velvet (black: none); a clearcoat wins when both are set
SHEEN_ROUGHNESS=0.55
EMISSIVE=1,0.45,0.1
EMISSIVE_INTENSITY=3       # HDR: past 1 the surface glows (bloom)
OCCLUSION=1                # multiplies the AO map: a material without one can still say
                           # how much sky reaches it (a grass clump: 0.55)
TRANSMISSION=1             # light THROUGH it (0.9.3): 0 none .. 1 clear glass
THICKNESS=1                # in the object's units; 0 thin-walled (a pane, a bubble)
ATTENUATION_COLOR=0.2,0.85,0.35   # what white light turns into after...
ATTENUATION_DISTANCE=0.6          # ...this many metres inside (0: no absorption)
DISPERSION=1               # the IOR per colour: a crystal's rainbow (0 none)
CAUSTICS=auto              # auto (transmissive ones do) | on (a mirror too) | off
DOUBLE_SIDED=0             # 1: the backs are drawn too ("Two sides" in the editor)
```

Plus the maps (base colour, normal, metallic-roughness, occlusion, emissive,
detail, height), UV tiling and the alpha mode -- see `engine/core/assets/material_desc.h`.

On the GPU a material is `MaterialUniforms` (160 bytes):
`pbr = (reflectance, clearcoat, clearcoat roughness, sheen roughness)`,
`sheen = (sheen colour, two sides)`, `transmission = (transmission, thickness,
attenuation distance, dispersion)` and `attenuation = (colour, caustics mode)`
follow the original factors. Every shader that
declares the block (`gbuffer_scene.frag`, `transparent_pass.frag`, the shader
graph's preamble) mirrors it; `tools/regen_spirv.py` rebuilds them together.

### Two sides

*Two sides* is for what has no thickness: a leaf, a flag, a sheet of paper. The backs of its
triangles are drawn, and their normal is turned round, so they are lit as the side that is seen.
Until now the setting was in the file and did nothing.

- The g-buffer has pipelines of their own for it (`scene_pipeline_turned_` and its like), with the
  turning compiled in (`kTurnBacks` in `gbuffer_scene.frag`). Materials with one side are drawn by
  the ones they had, and pay nothing.
- `draw_sides()` in `two_sided.h` decides for each draw. Draws with different answers use different
  pipelines, so they are never in one batch. Parts of a model that are
  [closed bodies](MODELS_AND_COLLIDERS.md#surfaces-with-two-sides) are drawn from one side.
- Rays: the record of a part says that it has two sides (`emissive.w`, 2 beside the 1 for corner
  colours). A probe that sees the back of a leaf then sees a surface, not the inside of a body.
- A material graph draws the front only. A mesh whose corners run either way (some OBJ files) is
  drawn from both sides as ever, without turning a normal: its fronts are not known.

### Changing one in the Inspector

Select an object that uses it, or the file itself in the Asset Browser. While a slider
is dragged, everything that uses the file shows it. When the drag ends the file is
written, and that is one undo step (0.9.53). If the file has been changed somewhere else
since, undo leaves it alone, and the status line says so.

An object without a file has a few settings of its own: a colour, metallic, roughness,
occlusion, glow and one texture. **Create** writes them into a new `.mat` and gives it to
the object. It never writes over a file that is there (0.9.53).

### As a graph

**View > Material Graph** puts a material together from nodes. **Preview on the selected
object** shows the object that is selected in the scene with it, and nothing else (it was
the whole scene until v0.9.54); the object keeps its own material. A *Time* node gives
seconds that go on, the same as the water's and the wind's. A terrain and a character with
bones are not shown with a graph. There is no file format yet that gives a graph to an
object for good.

Right-click on the canvas adds a node. Draw a wire from an output on the right of a node to an input on the left of another.
What matters is what reaches **Output**: *base color*, *metallic*, *roughness*, *emissive*, *alpha*. An input without a wire
keeps its usual value.

| Node | Gives |
|---|---|
| **UV** | where on the surface this is, 0 to 1 in both directions |
| **Time** | seconds |
| **Vertex Color** | the colour in the model's corners |
| **Float**, **Color** | a fixed value |
| **Texture Sample** | the colour of a picture at a place (wire a UV into it) |
| **Add**, **Multiply** | two values together, number by number |
| **Lerp** | a mix of two, by a third from 0 to 1 |
| **One Minus** | 1 minus the value: light becomes dark |
| **Saturate** | the value, kept between 0 and 1 |
| **Dot** | how much two directions agree |
| **Split**, **Combine** | one channel out of a colour; three numbers to a colour |

A first one: *UV* > *Split* (R) > *Lerp* (the third input), two *Color* nodes into the first two inputs, and *Lerp* into
*base color*: the object goes from one colour to the other. A graph that goes in a circle says so in red at the top and
nothing is drawn with it until the circle is gone.

### glTF

Imported models (static and rigged) read the core metallic-roughness material
and these extensions' factors (`gltf_pbr_extensions.h`):
`KHR_materials_emissive_strength`, `KHR_materials_ior`,
`KHR_materials_specular` (its factor; the model's F0 is grey, so its colour is
not kept), `KHR_materials_clearcoat`, `KHR_materials_sheen`,
`KHR_materials_transmission`, `KHR_materials_volume` (thickness, attenuation),
`KHR_materials_dispersion`. A transmissive primitive is drawn with the
transparent surfaces. Their textures are not read yet. Both kinds of model get
their numbers from `gltf_material.h`. Where a picture lies on the model
(`KHR_texture_transform`, a second layout) is worked into the points; the base
colour's picture decides for all of a material's. A picture that is named but
not found counts as none, and the log names the file.

## The G-buffer

| target | format | holds |
|---|---|---|
| 0 normal | A2B10G10R10 | world normal in two numbers, roughness, whether there is a surface (`normal_target.glsl`) |
| 1 albedo | RGBA8 | base colour, metallic |
| 2 material | RGBA16F | emission (HDR), the material's occlusion |
| 3 surface | RGBA8 | the shading model and its layer: `pbr_pack_surface` -- the model in alpha's low 2 bits, the reflectance (or the sheen's roughness) in its high 6; rgb the clearcoat (strength, roughness) or the sheen's colour |

Every G-buffer shader writes all four (`gbuffer_scene`, `gbuffer_terrain`, the
demo, the shader graph's preamble).

## Reflections

The lighting pass gives every surface its full image-light reflection --
dielectrics included: a glossy floor reflects the sky at a grazing angle, as a
real one does. Screen-space (or ray-traced) reflections then SWAP a sharper
reflection in for it: where a ray finds something on screen, `ssr.comp` adds
`W · so · (hit − image light)` -- the same weight and occlusion the lighting
pass gave the image light (`pbr_reflection_swap`), negative where a dark object
is reflected where the sky was -- and the composite adds it through a small
tent filter. A miss changes nothing: the image light already is the
reflection. Rough surfaces (from roughness 0.7, a clearcoat by its coat) keep
the image light. Without a baked environment (no DFG table) the reflection
pass does not run.

A ray-traced reflection also finds what is not on the screen, and the bounced
light (DDGI) looks things up the same way. There a model has the base colour,
metal, roughness and glow of each of its materials, but not their pictures. A
part that is seen through is not there for rays: no reflection, no shadow.

## Transparent surfaces

The forward transparent pass shades with the same model, split into what passes
into the surface (fading with its opacity) and what its interface reflects
(which does not): glass keeps its full reflection, and what is behind it dims by
what it reflects. The layers resolve by weighted blended order-independent
transparency: the composite is the weighted average scaled by the total
coverage, so a 50% pane over a lit wall shows exactly half of each.

### Transmission and refraction (0.9.3)

A material with `TRANSMISSION` looks through itself. At the start of the
transparent pass the lit scene (with its fog) is copied into a mip-mapped image;
a transmissive surface samples that copy where its refracted eye ray leaves it:

- **Thin-walled** (`THICKNESS=0`: a window, a bubble): light passes straight
  through, tinted by the base colour.
- **A volume** (`THICKNESS>0`: a glass ball, a gem, a liquid): a pre-pass draws
  the volumes' back faces (`transmission_back.frag`: outward normal, eye
  distance). The ray bends in at the front, travels to the back face, and bends
  out again; past the critical angle it reflects instead (total internal
  reflection). A ball shows the world upside down and magnified, as a real one
  does.
- **Absorption**: Beer-Lambert over the distance travelled inside --
  `ATTENUATION_COLOR` after `ATTENUATION_DISTANCE` metres.
- **Roughness** blurs it (the copy's mips), on the IOR's scale: IOR 1 does not blur.
- **Dispersion** refracts red, green and blue by different IORs:
  `half spread = (ior - 1) * 0.025 * DISPERSION`.
- The IOR is the one the reflectance gives: `ior = (1 + 0.4 r) / (1 - 0.4 r)`.

What passes through replaces the diffuse in proportion to the transmission
(weighted by `(1 - E) * albedo * (1 - metallic)`), and the surface then covers
its pixel. Transmissive surfaces throw caustics in sunlight (see the lighting
document) and are left out of the sun's shadow map in the caustics' range: the
caustic is their shadow, coloured and focused.

Surfaces drawn here also fog themselves: the volumetric fog's integrated volume
is sampled at the surface's distance. What a surface shows of the scene behind
it already carries that fog; the rest of it is dimmed by the fog in front and
gets the fog's light.

## Foliage

The engine's generated foliage is made of cards whose normals lean up for even
light; at grazing angles the Fresnel term would turn a meadow into a mirror. Its
materials say so: grass reflectance 0 (matte), leaves and crowns 0.25, bark
0.3; rocks keep 0.5.

## Regenerating the shaders

The SPIR-V is compiled offline and baked into headers. After changing a shader in
`tools/`, or a file it includes such as `pbr_brdf.glsl`, run

```
python tools/regen_spirv.py
```

It compiles every shader in `engine/renderer/gpu/vulkan/shader_table.h` (10 seconds) and
rewrites the arrays whose code has changed. `tools/shadersource_check` fails when a shipped
array no longer matches its source, and when a shader has a second source: a shader file
outside `tools/`, or a shader text in the renderer's code.

## Why it is built this way

- **The shading model sits in the surface target's spare bits** and not in targets
  of its own. Each added render target costs bandwidth on every pixel of every
  frame, whether or not a surface there has a coat or a sheen.
- **A material instance is a set of overridden fields** on the entity, with a bit
  for each. The `.mat` file stays the parent, so a change to it reaches every
  instance that does not override that field.
- **Parallax occlusion is skipped at depth 0**, so a material without a height map
  pays nothing for it.
- **Layered materials and virtual texturing wait for the bindless table.** The
  table is created where the GPU allows it, but nothing reads it yet.
  `GWS_FORCE_NO_BINDLESS=1` runs the engine as on a GPU without it.

## Checks

- `tools/pbr_check` -- the white furnace (white metal ≈ 1 rough or smooth; a
  white dielectric ≤ 1), the compensation's effect, the layers' energy,
  reciprocity, the image light, occlusion and micro-shadowing, reflectance 0
  being matte, the split for transparent surfaces, the reflection swap, the
  G-buffer packing.
- `tools/material_check` -- every `.mat` key round-trips and changes the content hash; IOR reads as reflectance.
- `tools/skinned_import_check` -- the KHR extensions import from a glTF.
- `tools/shadersource_check` -- the shaders that ship are their sources.

## Known limits

- One normal per pixel: a clearcoat shares the base's normal (no separate coat normal map).
- No anisotropy.
- Refraction is image-space: what is behind a transmissive surface must be on
  screen (the edge of the screen clamps), and transmissive surfaces do not see
  each other through themselves (one layer of refraction).
- The KHR extensions' textures are not imported, only their factors.
