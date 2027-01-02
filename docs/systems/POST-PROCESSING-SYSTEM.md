# Post-processing: from the lit scene to the picture

The scene is lit in HDR. The last passes turn that into the picture on screen. The
code is `engine/renderer/gpu/vulkan/vulkan_post_processing.*`, the shaders are
`tools/post_proc_*`, and the controls are in **View > Post-Processing**.

## The order

0. **Upscaling**, with a render scale below 100 % or a held frame rate, makes the full-size picture.
1. **The camera's lens and shutter**, when the scene has them: depth of field and motion blur.
2. **Auto-exposure** measures how bright the scene is and adapts to it.
3. **Bloom** spreads light from what is brighter than white.
4. **Tone map** brings the HDR colours into the display's range.
5. **FXAA** smooths edges.
6. **Colour effects** in one pass, each off until ticked, in this order: pixelate,
   lens distortion, chromatic aberration, sharpen, colour grading (temperature,
   tint, contrast, brightness, saturation), posterize, vignette, scanlines and film
   grain.

The game's UI is drawn after these and is not changed by them.

## Depth of field and motion blur

**View > Post-Processing > The scene's look > Camera**, saved with the scene.

* **Depth of field** blurs what is nearer or farther than the focus. **Focus** is a distance in
  metres; at 0 it is whatever is in the middle of the picture, and the lens gets there over a
  moment. **Blur in front** at 0 keeps a weapon in the hand sharp.
* **Motion blur** smears what moves along its way: everything when the camera turns, a car when
  it drives past. **Shutter** says how long the picture is taken for; 1 is a 60th of a second,
  whatever the frame rate. It is seen in Play, not while you edit.

Both work on the HDR picture before bloom, so a lamp out of focus becomes a bright disc.
Nothing is made or run while a scene has neither. `vulkan_lens.*`, `tools/lens_*.comp`; the
editor's side is `picture_lens.*`. Glass, particles and water leave no depth and no motion:
they are as sharp as what is behind them.

## Photo mode

F8 in Play (the action `photo_mode`) stops the game and frees the camera: W A S D, Space and
Ctrl move it, Shift faster, the wheel zooms, Q and E tilt, F blurs the background, Enter or a
click saves the picture, H hides the line of keys, Esc goes back. A gamepad works too. The
pictures go to `Pictures/<the game's name>` of whoever plays, without the HUD. It also works in
the middle of a replay ([Recordings of Play](REPLAY.md)).

An exported game has it when **Photo mode** is ticked in Project > Export Game; its camera
stays within 40 m of where the player looked from. Not while others play along.

## What is kept

**With the scene:** its sky, its fog, **Sky ignores exposure** and its **look**: bloom,
auto-exposure, the strength of the ambient light, the softness of shadows, the colour
effects, the light shafts and how the clouds look. Each value is a line `LOOK_...=` in the
scene file, only when it is not as it always is. `engine/scene/include/scene_look.h` lists
all of them once, for the file, the undo and the window. Changing one marks the scene as
changed, Ctrl+Z takes it back, and an exported game reads the same lines. Another scene
brings its own.

**With the computer:** the quality preset, render scale, upscaling and its sharpness, the
held frame rate, ray tracing, caustics, ambient occlusion, reflections, whether clouds, fog
and light shafts are drawn at all, and the shadow and detail settings.

FXAA is on again at every start.

## How the pictures are stored

`target_formats.h` says it once for all passes, four bytes a pixel:

| picture | format | why it is enough |
|---|---|---|
| lit scene, its copies, bloom | B10G11R11 | bright values, no alpha |
| finished picture | BGRA8, spaced as the eye sees it | the screen has no more |

What goes on from its own last frame (TAA, the upscaler) stays at 16 bits a channel:
there a small step towards the new frame would be rounded away and leave a trail. So
does what needs its alpha: glass, fog, clouds, light shafts.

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

At 100 % render scale FXAA smooths the edges. Below that, upscaling does it as well.

## Upscaling

With a render scale below 100 % the scene is drawn small. AMD's FSR 3.1 then makes the full-size
picture out of several small ones: the camera is shifted by a part of a pixel in every frame, so
each shows a little more. It runs on every card, as the engine's own shaders; there is no file
of AMD's to pass on.

- **Render scale** sets the size (67 % is a good start), **Upscaling** switches it, and
  **Sharpness** brings back what the averaging takes. Without upscaling, the small picture is
  stretched. All three work at once, without a restart.
- Everything up to the exposure is drawn small. Bloom, tone map, FXAA, the colour effects and the
  game's UI work at full size.
- Textures are read finer than the small picture asks for (`VulkanGBuffer::set_texture_bias`).
- Known limits: glass, particles and water have no motion of their own and may leave a faint trail.

Code: `third_party/fsr3/` (AMD's shaders, changes marked `GWS:`), `tools/upscale_*.comp`,
`vulkan_upscaler.h` (the pass), `upscale_frame.h` (the shift, and what a frame hands over),
`picture_upscale.h` (when, and at which sizes).

## Holding a frame rate

**Hold frame rate** draws the scene smaller while the graphics card needs too long for a frame, and
larger again when there is time. Upscaling makes the full size out of it, so it is always on then.

- **Frames per second** is what shall be reached. A tenth of the time is kept in hand.
- **Render scale** is the largest size, **Smallest size** a part of that which it never goes below.
- Games set it by name: `hold_fps` ([GAME_UI.md](GAME_UI.md)).
- It helps when the graphics card is the slow part. Scripts, physics and a slow processor are not
  made faster by it.
- The number of frames is not capped by it. VSync does that.

The pictures the scene is drawn into keep their size; a frame fills their upper left part
(`drawn_part.h`), in steps of 8 pixels. A new pass asks `drawn(width, height)` how much to fill
and calls `draw_into_part()`; its shader includes `drawn_part.glsl` and reads screen pictures with
`seen()`. While a frame rate is held, `GWS_TEST_PART=0.6` draws that part of each side, and
`0.5,1,120` goes there and back in 120 frames.

Code: `held_share.h` (how large the next frame is), `held_rate.h` (the card's time).

## How the picture moves

`VulkanMotionPass` can tell for each point how far it has come on the screen since the last
frame. Upscaling uses it. Without that it is off, and an off pass costs nothing and takes no memory.

- **The camera** first: every point, worked out from the finished depth.
- **What moved itself** is drawn again over that. `SceneDraws::moves()` lists where moved
  objects were a frame ago.
- **Characters** are drawn with the pose they had in the last frame.
- **When there is no last picture** (the first frame, another scene, another window size,
  Play that begins or ends, a jump of more than 8 m), nothing has moved. `LastView` decides that.

**View > Debug switches > Rendering > Motion view** (`GWS_MOTION_VIEW=1`) shows it as colours:
grey stands still, redder goes right, greener goes down.

Plants that sway and the sea's waves count as standing still. Their motion is a few
millimetres in a frame.
