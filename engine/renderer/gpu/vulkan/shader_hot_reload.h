#pragma once

// ============================================================
// Shader hot reload: edit a shader, see it in the running editor
// ============================================================
//
// The engine runs SPIR-V baked into the binary. Changing a shader used to mean
// regenerating its header and rebuilding the editor. With the sources at hand
// (a source checkout: tools/*.frag, *.vert, *.comp, *.glsl), this watches
// them, and when one is saved:
//
//   1. compiles each shipped shader built from it (shader_table.h: the same
//      file and flags the regen scripts use) with glslangValidator, on a thread;
//   2. at the start of a frame, waits for the GPU and remakes every pipeline
//      that runs one of them, from the create info it was first made with
//      (remembered as it was made; gws_vk_track.h routes the calls here);
//   3. binds the remade pipeline wherever the old one is bound.
//
// No pass knows about it: the passes keep their pipelines, the binds are
// swapped. A pass that makes its pipelines again later (a resize, a setting)
// gets the new code too, since its modules are made from it.
//
// What it cannot do: a change to a shader's interface (bindings, push
// constants, vertex inputs, outputs) needs the C++ that matches it -- the
// remade pipeline would not fit its layout -- so that still means a rebuild.
// Work done once at startup (the IBL maps) is not redone.
//
// A compile error leaves the running code as it was and reports the error.
// Saved edits are not written into the *_spirv.h headers: regenerate those
// (tools/spv_to_header.py) to ship them.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <vulkan/vulkan_core.h>

namespace gws::shaderhot {

/// Turns it on when the sources and the compiler are found (GWS_SHADER_SOURCE
/// names the folder; otherwise tools/ in a checkout above the executable;
/// GWS_SHADER_HOT=0 turns it off). Call before the renderer makes its
/// pipelines: only those made after this can be remade.
bool start(const std::string& exe_dir);
bool active();

struct Report {
    std::vector<std::string> sources;    // the files that changed
    std::vector<std::string> shaders;    // the shaders compiled ("lighting_pass.frag [-DGWS_RAY_QUERY]")
    int    failed = 0;                   // shaders that did not compile (running code kept)
    int    pipelines = 0;                // pipelines remade
    int    pipelines_failed = 0;
    int    pipelines_stale = 0;              // not remade: their render pass or layout is gone (remade when their pass makes them again)
    double compile_ms = 0.0, apply_ms = 0.0;
    std::string errors;                  // the compiler's messages
};

/// Once a frame, before recording: notices saved sources (a few times a
/// second), compiles them on a thread, and once compiled waits for the GPU and
/// remakes the pipelines. True when it applied a reload (`out` says what).
bool update(VkDevice device, Report& out);

/// True while a compile is running.
bool busy();

struct Status {
    std::string source_dir, compiler;
    size_t shaders = 0, files = 0;       // shipped shaders known, files watched
    size_t pipelines = 0, remade = 0;    // pipelines that can be remade, and that have been
    size_t replaced_shaders = 0;         // shaders running recompiled code
};
Status status();

/// Compile everything now and swap it in (the same as saving every file).
void reload_all();

/// Back to the shipped code for every shader (on the next update).
void revert_all();

}  // namespace gws::shaderhot
