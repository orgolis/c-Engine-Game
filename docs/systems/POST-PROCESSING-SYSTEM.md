# Post-processing: from the lit scene to the picture

The scene is lit in HDR. The last passes turn that into the picture on screen. The
code is `engine/renderer/gpu/vulkan/vulkan_post_processing.*`, the shaders are
`tools/post_proc_*`, and the controls are in **View > Post-Processing**.

## The order

1. **Auto-exposure** measures how bright the scene is and adapts to it.
2. **Bloom** spreads light from what is brighter than white.
3. **Tone map** brings the HDR colours into the display's range.
4. **FXAA** smooths edges.
5. **Colour effects** in one pass, each off until ticked, in this order: pixelate,
   lens distortion, chromatic aberration, sharpen, colour grading (temperature,
   tint, contrast, brightness, saturation), posterize, vignette, scanlines and film
   grain.

The game's UI is drawn after these and is not changed by them.

## What is kept

The quality preset, render scale, ray tracing, caustics, ambient occlusion,
reflections, clouds on or off, and the fog, shadow and detail settings are kept per
machine. A scene keeps its sky, its fog and **Sky ignores exposure**.

**Not kept anywhere yet:** bloom, FXAA and auto-exposure being on or off, the colour
effects, the ambient strength, the shadows' softness, and how the clouds look. They
last until the editor closes and do not reach an exported game. That is in
[ENGINE_PLAN.md](../ENGINE_PLAN.md).

## Tone map

The curve is ACES. The output is then linear when the window's swapchain is sRGB
(the hardware encodes on write) and gamma 2.2 only when it is not. Encoding in
both places, as before 0.8.45, made every frame milky: blacks grey, colours washed
out. Colours drawn over the game (UI documents, the HUD) are
handed over the same way (`hud32`, `ui_output_srgb`).

### Sky ignores exposure (0.9.20)

The auto-exposure meters the scene, not the sky, so a dark scene (a forest
floor, a night street) pushes the exposure up and the sky with it, until the
tone map washes it out to white. A scene's **Sky ignores exposure** (Scene
settings, under Sky Intensity; `SKY_FIXED_EXPOSURE=1` in the scene file) has
the tone map expose the sky's pixels (depth at the far plane) at a fixed 1
instead: the sky keeps its colour while the ground still adapts, and **Sky
Intensity** becomes the sky's own brightness (about 0.5-1 for a daylight HDR).
Code: `VulkanPostProcessing::set_sky_exposure(float)` (0: the sky follows the
exposure, as before), the tone map's binding 3 (scene depth).

## Bloom

A bright pass keeps only what will look brighter than white, with a soft knee. It
is measured on the exposed image, so it follows the auto-exposure. That metering
leaves out the sky and anything nearer than 1.5 m (gear in hand).

The bright parts are shrunk into five mips (1/2 to 1/32) with a 13-tap filter, then
widened back up with a tent filter, each added into the mip above, and the tone map
adds the result. The glow is wide and soft, and stable as the camera moves: muzzle
flashes, fire, sparks, the sun. Particle colours above 1 bloom.

## Anti-aliasing

FXAA is the only anti-aliasing there is. The renderer has a pass for temporal
anti-aliasing, but it is off: it needs motion vectors and a jittered projection
first, and the engine has neither.
