# Shader hot reload

Edit a shader in `tools/` (`.frag`, `.vert`, `.comp`, or a `.glsl` it
includes), save it, and the running editor shows the change within about a
second. You don't need to regenerate the `*_spirv.h` headers or
rebuild the editor.

## Using it

It turns on by itself when the editor runs from a source checkout: the
`tools/` folder is found above the editor, and `glslangValidator` is found
through `VULKAN_SDK`. The log says:

```
[shaders] hot reload on: 88 of 88 shaders from C:\...\tools (88 files watched)
```

When you save a file, the editor shows a short message with what reloaded and
how long it took. **View > Shaders (hot reload)** shows the last reload. It has
**Recompile all**, and **Back to the shipped shaders**, which returns every
shader to the code built into the editor.

A compile error leaves the running shader as it was. The message names the
file, and the Shaders window opens with the compiler's errors and line
numbers. Fix the error and save again.

Turn it off with `GWS_SHADER_HOT=0`. To point it at another sources folder, set
`GWS_SHADER_SOURCE=<folder>`. An installed engine has no sources, so the
feature stays off there.

## How it works

- **Which shaders exist.** [shader_table.h](../../engine/renderer/gpu/vulkan/shader_table.h)
  is the one list of every shader the engine ships. Each row gives the array in
  its `*_spirv.h` header, the GLSL file the array is built from, and the flags it
  is built with (defines, or the cloud shaders' Vulkan 1.0 target).
  `shadersource_check` compiles every row and compares the result with the
  array, so the list can't drift. All 88 rows match.
- **Watching.** A small thread checks each source, and every file it
  `#include`s, for a new save a few times a second. It runs off the frame:
  checking those ~90 file times on the main thread cost 1.1–1.4 ms every
  300 ms. What's left on the frame is under 2 µs. A changed file is compiled on another
  thread, once for each shipped shader built from it (lighting_pass.frag is
  built three times, with different defines). The compiler and flags are the
  same as the regen scripts use.
- **Swapping it in.** `gws_vk_track.h` is force-included into the renderer,
  and it now also routes these calls through the reload layer:
  `vkCreateShaderModule`, `vkCreate{Graphics,Compute}Pipelines`,
  `vkDestroyPipeline`, `vkDestroyRenderPass`, `vkDestroyPipelineLayout` and
  `vkCmdBindPipeline`. Doing this keeps three records:
  - It knows which shipped shader each module was made from, found by
    matching the module's code.
  - It keeps a copy of the create info of every pipeline made from those
    modules.
  - After a reload, it remakes those pipelines with the new code, all at once,
    at the start of a frame while the GPU is idle. From then on, any bind of an
    old pipeline binds its remade one.

  No pass knows about any of this. A pass that later makes its pipelines again,
  for example after a resize or a setting change, gets the new code anyway,
  because its modules are made from it.

## What it can't do

- **Interface changes need a rebuild.** If you change bindings, push
  constants, vertex inputs or outputs, the C++ that sets the shader up has to
  change with them.
- **One-time work isn't redone.** For example, the IBL maps are made once at
  startup.
- **Saves aren't shipped.** A saved edit isn't written into the `*_spirv.h`
  headers. Regenerate those (the regen scripts, `tools/spv_to_header.py`) to
  ship it. `shadersource_check` fails until you do.
- **Identical shaders reload together.** `transparent_composite.vert`,
  `ddgi_composite.vert` and `ssr_composite.vert` ship the same code (a
  fullscreen triangle). A module made from them can't be told apart, so an edit
  of one runs for all three, and the log says so. `shadersource_check` lists
  such groups.
- **Some pipelines aren't remade.** A pipeline whose render pass or layout has
  been destroyed since it was made, or that uses extension structs, keeps its
  old code until its pass makes it again.

## Measured

These numbers are from MyGame, `water.frag`, on this machine:

| step | time |
|---|---|
| compile | 210–255 ms |
| remake its 4 pipelines, code the driver hasn't seen before | 840 ms |
| remake its 4 pipelines, code the driver has cached | 15–30 ms |

Most of the 840 ms is the driver compiling the 70 KB water fragment shader.
Smaller shaders take less time. The four pipelines are already made side by
side; made one after another, they took 1027 ms.

An include change (`water_surface.glsl`) recompiled the 2 shaders that include
it and remade 6 pipelines. **Recompile all** (88 shaders, 3–4 s) remade all 64
pipelines, graphics and compute, from their copies. The scenarios `reload_all`
(`GWS_TEST_SHADER_RELOAD=50`) drew exactly the same pictures as without it,
with no validation messages. An edit made after the viewport was resized still
remade that pass's pipelines. A run with the validation layers through an edit, an
error and a revert reported nothing new. The scenarios still pass with the same
pictures and frame times.
