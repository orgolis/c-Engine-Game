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

A material is a `.mat` file (text, one key per line; Material Editor, or by
hand). The surface model's keys:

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
```

Plus the maps (base colour, normal, metallic-roughness, occlusion, emissive,
detail, height), UV tiling and the alpha mode -- see `engine/core/assets/material_desc.h`.

On the GPU a material is `MaterialUniforms` (128 bytes):
`pbr = (reflectance, clearcoat, clearcoat roughness, sheen roughness)` and
`sheen = (sheen colour, -)` follow the original factors. Every shader that
declares the block (`gbuffer_scene.frag`, `transparent_pass.frag`, the shader
graph's preamble) mirrors it; `tools/regen_material_spirv.sh` rebuilds them
together.

### glTF

Imported models (static and rigged) read the core metallic-roughness material
and these extensions' factors (`gltf_pbr_extensions.h`):
`KHR_materials_emissive_strength`, `KHR_materials_ior`,
`KHR_materials_specular` (its factor; the model's F0 is grey, so its colour is
not kept), `KHR_materials_clearcoat`, `KHR_materials_sheen`. Their textures
are not read yet.

## The G-buffer

| target | format | holds |
|---|---|---|
| 0 normal | RGBA16F | world normal, roughness |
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

## Transparent surfaces

The forward transparent pass shades with the same model, split into what passes
into the surface (fading with its opacity) and what its interface reflects
(which does not): glass keeps its full reflection, and what is behind it dims by
what it reflects.

## Foliage

The engine's generated foliage is made of cards whose normals lean up for even
light; at grazing angles the Fresnel term would turn a meadow into a mirror. Its
materials say so: grass reflectance 0 (matte), leaves and crowns 0.25, bark
0.3; rocks keep 0.5.

## Regenerating the shaders

The SPIR-V is compiled offline and baked into headers. After changing
`pbr_brdf.glsl`, run all of them (each compiles from `tools/`):

```
sh tools/regen_material_spirv.sh   # G-buffer writers, transparent, shadow caster
sh tools/regen_lighting_spirv.sh   # the three lighting variants
sh tools/regen_ssr_spirv.sh        # screen-space, ray-traced, composite
sh tools/regen_ibl_spirv.sh        # the DFG table
```

`tools/shadersource_check` fails when a shipped array no longer matches its source.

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
- No anisotropy, no transmission/refraction yet (glass is a transparent surface
  with a full reflection; refraction and caustics come with 0.9.3).
- The KHR extensions' textures are not imported, only their factors.
