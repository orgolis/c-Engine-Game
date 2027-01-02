# Offline content tools (Master Plan Stage 2.2)

# assetcook: import -> cook -> bundle, with incremental cook DB.
# gltf_import is the single TU compiling tinygltf here; OBJ, FBX and USD come
# from gws_model_import, as in the editor.
add_executable(assetcook
    assetcook/main.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../engine/core/asset_pipeline/gltf_import.cpp)
target_link_libraries(assetcook PRIVATE gws_model_import bc7enc stb_image tinygltf gws_assets)
target_compile_features(assetcook PRIVATE cxx_std_20)

# Self-contained on MinGW so the CLI runs without the toolchain's runtime DLLs
# alongside it (the editor links static too). Linux uses its system libraries.
if(MINGW)
    target_link_options(assetcook PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# componentsync_check: every scene component kind must reach the ECS (3.6). Four
# of thirteen used to -- a gameplay system could not see a light, could not tell
# whether an entity had a collider, and could not read a camera's FOV. Asserts
# both halves: every kind ARRIVES with its values, and no kind appears on an
# entity that does not have one (or a query for "every light" returns the scene).
add_executable(componentsync_check componentsync_check/main.cpp)
target_include_directories(componentsync_check PRIVATE ../editor/include)
target_link_libraries(componentsync_check PRIVATE editor_core)
target_compile_features(componentsync_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(componentsync_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# presentsync_check: the submit/present semaphore is per swapchain image, not
# per frame in flight (VUID-vkQueueSubmit-pSignalSemaphores-00067).
add_executable(presentsync_check presentsync_check/main.cpp)
target_compile_features(presentsync_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(presentsync_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# rtsync_check: the RT scene never writes or frees memory a frame in flight
# still uses (host ring deeper than kMaxFrames, pre-build barrier, drain on
# growth, the bound SSBO filled by a fenced GPU copy).
add_executable(rtsync_check rtsync_check/main.cpp)
target_compile_features(rtsync_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(rtsync_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# shadowvote_check: the soft-shadow warp vote never costs a ray, leaves split
# warps exact, and only reaches GPUs with fragment-stage subgroup vote/ballot.
add_executable(shadowvote_check shadowvote_check/main.cpp)
target_compile_features(shadowvote_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(shadowvote_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# shadowskip_check: the lighting pass returns before tracing shadow rays for a
# surface facing away from the light (its result is multiplied by NdotL = 0).
# Pins the skip ahead of every shadow call and the premises that keep it exact.
add_executable(shadowskip_check shadowskip_check/main.cpp)
target_compile_features(shadowskip_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(shadowskip_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# primitivelod_check: the curved primitives' LOD tiers switch in only where the
# tier's deviation from LOD 0 projects under half a pixel. The error formula
# deciding that is measured against the real tessellation (sampled triangles)
# for every tier -- the first version underestimated a UV sphere's bulge ~2x.
add_executable(primitivelod_check primitivelod_check/main.cpp)
target_include_directories(primitivelod_check PRIVATE ../editor/include)
target_link_libraries(primitivelod_check PRIVATE renderer scene)
target_compile_features(primitivelod_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(primitivelod_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# assetbrowserpaths_check: the asset browser's breadcrumbs, now computed lexically
# once per folder change, must equal what fs::relative produced every frame
# (which went through the file system: ~0.65 ms a frame in every scene).
# Asserted against the old algorithm on real directories, with '.' and '..'.
add_executable(assetbrowserpaths_check assetbrowserpaths_check/main.cpp)
target_include_directories(assetbrowserpaths_check PRIVATE ../editor/include)
target_compile_features(assetbrowserpaths_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(assetbrowserpaths_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# draworder_check: the radix front-to-back draw order (draw_order.h) must equal
# the std::sort(depth, then material) order it replaced -- negative depths,
# signed zeros (which must tie), mass ties falling back to material, and inputs
# large enough that every radix byte varies. Header-only and Vulkan-free.
add_executable(draworder_check draworder_check/main.cpp)
target_include_directories(draworder_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan)
target_compile_features(draworder_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(draworder_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# hzbstreak_check: the HZB hysteresis hash table (hzb_streak.h) must give the
# same keep/drop verdicts and streaks as the sorted vector it replaced, over
# many frames of random occlusion, duplicate keys and forced growth.
add_executable(hzbstreak_check hzbstreak_check/main.cpp)
target_include_directories(hzbstreak_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan)
target_compile_features(hzbstreak_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(hzbstreak_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# componentlookup_check: GetComponent<T>() must agree with a dynamic_cast scan
# and keep its fast path. The scene probes ~10 component kinds per entity per
# frame; as RTTI scans that was 15 ms at 20k entities. Asserts agreement for
# every kind (first-found, duplicates, removal, the non-final path) and that
# every leaf component is `final` -- losing it is correct-but-slow, so nothing
# else would ever notice.
add_executable(componentlookup_check componentlookup_check/main.cpp)
target_link_libraries(componentlookup_check PRIVATE scene gws_logging)
target_compile_features(componentlookup_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(componentlookup_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# hierarchygen_check: every change to the entity tree's shape bumps
# detail::hierarchy_generation() (the hierarchy panel's cache key), and nothing
# else does.
add_executable(hierarchygen_check hierarchygen_check/main.cpp)
target_link_libraries(hierarchygen_check PRIVATE scene gws_logging)
target_compile_features(hierarchygen_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(hierarchygen_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# scenehooks_check: Scene::Update visits only entities whose components
# override each hook, from lists cached until the entity list or a component
# set changes. Asserts the compile-time override detection, that each hook runs
# where (and only where) it did, that additions/removals/Destroy() are picked
# up, that active state is respected, and that an unchanged scene does not
# rebuild its lists every frame -- a cache that does is correct and useless.
add_executable(scenehooks_check scenehooks_check/main.cpp)
target_link_libraries(scenehooks_check PRIVATE scene gws_logging)
target_compile_features(scenehooks_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(scenehooks_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# ecssync_check: the ECS mirror's persistent slots across syncs. Removal,
# deactivation, a remove-and-add in one frame (counts stay equal), identity
# kept across syncs, a moved parent, and sampled verification that still
# covers everything -- the ways a persistent table goes quietly stale where
# the old rebuild-every-frame maps could not. And that a switched-off object
# keeps its gameplay components, in the scene file too.
add_executable(ecssync_check ecssync_check/main.cpp)
target_include_directories(ecssync_check PRIVATE ../editor/include)
target_link_libraries(ecssync_check PRIVATE editor_core)
target_compile_features(ecssync_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(ecssync_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# componentstamp_check: the change-driven ECS mirror skips entities whose
# Transform and content stamps predate the last sync, so every way of changing
# component data must stamp. Source half: every component mutator calls
# MarkChanged(). Behaviour half: one change per component kind on the mirror's
# parallel (skipping) path must reach the ECS; a sync must not stamp what it reads.
add_executable(componentstamp_check componentstamp_check/main.cpp)
target_include_directories(componentstamp_check PRIVATE ../editor/include)
target_link_libraries(componentstamp_check PRIVATE editor_core)
target_compile_features(componentstamp_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(componentstamp_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# ecsincremental_check: incremental transforms in the ECS mirror (only what was
# stamped since the last sync, propagated parent to child) must give the same
# world matrices as the scene, through 300 frames of random edits on a 3000-
# entity forest, and must actually run incrementally.
add_executable(ecsincremental_check ecsincremental_check/main.cpp)
target_include_directories(ecsincremental_check PRIVATE ../editor/include)
target_link_libraries(ecsincremental_check PRIVATE editor_core)
target_compile_features(ecsincremental_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(ecsincremental_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# ecsauthority_check: an ECS write to a Transform must survive the frame. The
# assertions are symmetric on purpose -- a flip that quietly changed behaviour
# for UNtagged entities would be far worse than one that did nothing.
add_executable(ecsauthority_check ecsauthority_check/main.cpp)
target_include_directories(ecsauthority_check PRIVATE ../editor/include)
target_link_libraries(ecsauthority_check PRIVATE editor_core)
target_compile_features(ecsauthority_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(ecsauthority_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# vehiclemove_check: the authority flip seen from the outside. Driving a vehicle
# integrates its ECS transform every frame and the editor exposes that to
# scripts -- so before the flip, a script called drive(), the speed climbed, and
# the car on screen did not move. Asserts the OUTCOME (the scene transform ends
# where the drive model says) rather than the tag, since a tag-only assertion
# would still pass with the sync running the wrong way.
add_executable(vehiclemove_check vehiclemove_check/main.cpp)
target_include_directories(vehiclemove_check PRIVATE ../editor/include)
target_link_libraries(vehiclemove_check PRIVATE editor_core)
target_compile_features(vehiclemove_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(vehiclemove_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# scenereflect_check: scene components describe themselves (3.7, tractable half).
# Adding one field used to mean four hand edits with a silent failure mode -- a
# component that saves but does not load. The load-bearing assertion is that an
# UNREGISTERED field is caught, since that is the mistake this prevents.
# reflectio_check: reflected components survive save and load. Particle emitters
# and NPC agents were never written to the scene file at all -- configure one,
# save, reopen, and every setting was silently back at its default. The
# assertion that earns its keep is that a field NO serializer code names still
# round-trips, because the text is generated from the reflection.
# sceneio_check: the scene FILE gives back the scene that was saved. The format
# had no round-trip test, which is how emitters and NPC agents came to be
# missing from it entirely. reflectio_check covers the reflection layer; this
# covers the wiring -- a library that round-trips perfectly and a serializer
# that never calls it look identical from the library's side.
add_executable(sceneio_check sceneio_check/main.cpp)
target_include_directories(sceneio_check PRIVATE ../editor/include ../engine/scene/include)
target_link_libraries(sceneio_check PRIVATE editor_core)
target_compile_features(sceneio_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(sceneio_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# savescene_check: a save is all of a scene's files or none. One that cannot be
# written (write-protected, in use, no folder) leaves the old ones as they were,
# and the scene still counts as changed. The editor's own save code, no window.
# And what is not saved goes only after the question about it is answered.
add_executable(savescene_check savescene_check/main.cpp)
target_include_directories(savescene_check PRIVATE ../editor/include ../engine/scene/include)
target_link_libraries(savescene_check PRIVATE editor_core gws_world)
target_compile_features(savescene_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(savescene_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# autosave_check: what was not saved is there after the editor went down. The editors
# are processes that are ended the hard way; the next one finds the last whole copy, and
# nothing of one that runs or was closed.
add_executable(autosave_check autosave_check/main.cpp)
target_link_libraries(autosave_check PRIVATE editor_core gws_diagnostics)
target_compile_features(autosave_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(autosave_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# assistant_check: what an AI assistant asks of the open editor arrives, is read as it was
# meant, and several changes are one undo step or none.
add_executable(assistant_check assistant_check/main.cpp)
target_link_libraries(assistant_check PRIVATE editor_core gws_platform)
target_compile_features(assistant_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(assistant_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# objectedit_check: undo for what the Inspector changes on an object. It reads the
# editor's source for every setter that is called there, sets it, takes it back, and
# compares the object's text.
add_executable(objectedit_check objectedit_check/main.cpp)
target_link_libraries(objectedit_check PRIVATE editor_core)
target_compile_features(objectedit_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(objectedit_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_executable(reflectio_check reflectio_check/main.cpp)
target_include_directories(reflectio_check PRIVATE ../engine/scene/include)
target_link_libraries(reflectio_check PRIVATE gws_reflection gws_ecs glm)
target_compile_features(reflectio_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(reflectio_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_executable(scenereflect_check scenereflect_check/main.cpp)
target_include_directories(scenereflect_check PRIVATE ../engine/scene/include)
target_link_libraries(scenereflect_check PRIVATE gws_reflection gws_ecs glm)
target_compile_features(scenereflect_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(scenereflect_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# locomotion_check: idle-vs-walk must not flicker. The rule looks trivial and
# its failure mode is purely visual -- a standing character twitching between
# clips every frame. Pure function of position deltas, so it is assertions
# rather than something a human notices later.
add_executable(locomotion_check locomotion_check/main.cpp)
target_include_directories(locomotion_check PRIVATE ../editor/include)
target_link_libraries(locomotion_check PRIVATE glm)
target_compile_features(locomotion_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(locomotion_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# footik_check: feet on the ground (foot_placement.h) on a small biped, headless:
# flat ground, a step, a drop, a slope, a placed model, a lifted foot, a landing.
add_executable(footik_check footik_check/main.cpp)
target_link_libraries(footik_check PRIVATE renderer)
target_compile_features(footik_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(footik_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# projectfile_check: a project file read without losing a line (another tool's
# key, a comment), and Esc given to the game when its logic answers Esc and the
# file does not say (project_file.h).
add_executable(projectfile_check projectfile_check/main.cpp)
target_include_directories(projectfile_check PRIVATE ../editor/include)
target_compile_features(projectfile_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(projectfile_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# springbones_check: secondary motion (spring_bones.h), headless: lengths kept,
# a sag under gravity, trailing and settling after the body moves, colliders,
# frame-rate independence, the .springs file.
add_executable(springbones_check springbones_check/main.cpp)
target_link_libraries(springbones_check PRIVATE renderer)
target_compile_features(springbones_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(springbones_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# animgraphrt_check: the animation graph runtime (anim_graph_runtime.h), headless:
# blend spaces, sync markers, transitions, layers and masks, montages, in step.
add_executable(animgraphrt_check animgraphrt_check/main.cpp)
target_include_directories(animgraphrt_check PRIVATE ../engine/renderer/include)
target_link_libraries(animgraphrt_check PRIVATE glm)
target_compile_features(animgraphrt_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(animgraphrt_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# ragdoll_check: a character going limp (ragdoll_rig.h on Jolt's ragdolls),
# headless: its parts by name, a fall onto a floor, joints joined, knees and
# elbows bending only their way, the bones following the bodies.
add_executable(ragdoll_check ragdoll_check/main.cpp)
target_link_libraries(ragdoll_check PRIVATE renderer gws_physics)
target_compile_features(ragdoll_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(ragdoll_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# animhooks_check: animation hooks (clip events) and inertialization, headless.
# A clip event is gameplay -- a bolt leaving its port, the jaws closing -- so it
# must be heard exactly once a pass at any frame rate; the spring decides whether
# a change of clip pops or flows.
add_executable(animhooks_check animhooks_check/main.cpp)
target_include_directories(animhooks_check PRIVATE ../editor/include)
target_link_libraries(animhooks_check PRIVATE glm)
target_compile_features(animhooks_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(animhooks_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# npcagent_check: perception, decision and movement, connected. Each part was
# verified separately and driven by nothing. Asserts OBSERVABLE behaviour --
# the failure mode is an agent that ticks happily and never moves.
add_executable(npcagent_check npcagent_check/main.cpp ${CMAKE_SOURCE_DIR}/editor/src/nav_cut.cpp)
target_include_directories(npcagent_check PRIVATE ../editor/include)
target_link_libraries(npcagent_check PRIVATE editor_core gws_ai)
target_compile_features(npcagent_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(npcagent_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# emitter_check: particles must actually simulate on real entities. The system
# was verified and then referenced only by a feature-toggle enum. Pins the
# connection -- especially the rebase contract, whose failure is silent.
add_executable(emitter_check emitter_check/main.cpp)
target_include_directories(emitter_check PRIVATE ../editor/include)
target_link_libraries(emitter_check PRIVATE gws_vfx scene gws_logging)
target_compile_features(emitter_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(emitter_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# trace_check: the tracking tool's trace says what happened -- every thread's
# zones nest, the GPU sits on the CPU's clock, counters and warnings arrive, and
# the totals are the profiler's. With a file argument it checks and summarises
# a real trace (frames, costliest zones on CPU and GPU, counters, warnings).
add_executable(trace_check trace_check/main.cpp)
target_include_directories(trace_check PRIVATE ${CMAKE_SOURCE_DIR}/third_party/tinyusdz/src/external/jsonhpp)
target_link_libraries(trace_check PRIVATE gws_trace gws_memhook gws_jobs)
target_compile_features(trace_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(trace_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# watch_check: a program is looked at from another one (watch.h): the code, a capture that
# arrives whole, one viewer at a time, and recording as it was before when the viewer leaves.
add_executable(watch_check watch_check/main.cpp)
target_link_libraries(watch_check PRIVATE gws_trace)
target_compile_features(watch_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(watch_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# scenario_run: render a project's scenarios (scenarios/*.scenario: a scene, a
# camera, frames, switches) with the editor and compare each to its baseline --
# the viewport pixel by pixel, every zone's cost, the errors in the log -- with
# a text and an HTML report. A scenario can also say what must come while it is
# played (engine/core/playtest). scenario_check tests the comparing and the judging
# on made-up inputs (no editor, no GPU), so CI can run it.
add_library(gws_scenario STATIC scenario_run/scenario.cpp)
target_include_directories(gws_scenario PUBLIC scenario_run)
target_link_libraries(gws_scenario PUBLIC gws_trace gws_playtest)
target_compile_features(gws_scenario PUBLIC cxx_std_20)
add_executable(scenario_run scenario_run/main.cpp)
target_link_libraries(scenario_run PRIVATE gws_scenario gws_memhook gws_jobs gws_platform)
add_executable(scenario_check scenario_check/main.cpp)
target_link_libraries(scenario_check PRIVATE gws_scenario gws_memhook gws_jobs)
if(MINGW)
    target_link_options(scenario_run PRIVATE -static -static-libgcc -static-libstdc++)
    target_link_options(scenario_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# includes_check: a file naming a fixed-width type must include <cstdint>. This
# is the lint for the bug that broke the v0.6.0 release. Compiling headers alone
# does NOT catch it -- verified, not assumed: on this toolchain <memory> pulls
# <cstdint> in transitively so the header compiles fine, while CI's libstdc++
# does not. Anything depending on which standard header leaks which type can
# only reproduce it by luck; a text scan cannot.
add_executable(includes_check includes_check/main.cpp)
target_compile_features(includes_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(includes_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# notices_check: THIRD_PARTY_NOTICES.md has the licence of everything in third_party/, word
# for word, and every package and exported game gets it.
add_executable(notices_check notices_check/main.cpp)
target_compile_features(notices_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(notices_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# animgraph_check: a state machine fails QUIETLY. A transition left pointing at
# a deleted state never fires; an unreachable state is authored work that never
# plays; a transition with no conditions fires the instant it is entered. None
# throws, none logs, and the symptom is always "the character does not do the
# thing" -- which points at the animation rather than the graph.
add_executable(animgraph_check animgraph_check/main.cpp ../editor/src/anim_graph.cpp)
target_include_directories(animgraph_check PRIVATE ../editor/include ../engine/renderer/include)   # two_bone_ik.h
target_compile_features(animgraph_check PRIVATE cxx_std_20)
target_link_libraries(animgraph_check PRIVATE glm)
if(MINGW)
    target_link_options(animgraph_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# sequence_check: the property a sequencer lives or dies on -- scrubbing to t
# must give exactly what playing to t gave. If it does not, the preview
# disagrees with the result and neither can be trusted, and the disagreement is
# invisible until someone compares frame by frame. Evaluation is therefore a
# pure function of time, and these tests keep it that way.
add_executable(sequence_check sequence_check/main.cpp ../editor/src/sequence.cpp)
target_include_directories(sequence_check PRIVATE ../editor/include ../engine/core)
target_link_libraries(sequence_check PRIVATE glm)
target_compile_features(sequence_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(sequence_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# leveltools_check: arrays, scatter and splines place MANY objects, so an error
# is multiplied rather than isolated -- spacing that drifts down a long fence, a
# scatter that clumps toward its centre, a spline that misses its own control
# points. None looks broken in a screenshot; all of it is arithmetic. Also pins
# scatter REPRODUCIBILITY, without which nobody can build a level on it.
add_executable(leveltools_check leveltools_check/main.cpp ../editor/src/level_tools.cpp)
target_include_directories(leveltools_check PRIVATE ../editor/include)
target_link_libraries(leveltools_check PRIVATE glm)
target_compile_features(leveltools_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(leveltools_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# snap_check: the rounding rules are the part that can be subtly wrong. Snapping
# negatives the wrong way, or drifting when a drag re-applies it every frame, is
# invisible on one drag and obvious after twenty -- by which point the symptom is
# "the walls don't meet" and the cause is three files away.
add_executable(snap_check snap_check/main.cpp)
target_include_directories(snap_check PRIVATE ../editor/include)
target_link_libraries(snap_check PRIVATE glm)
target_compile_features(snap_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(snap_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# shadercompile_check: a graph becomes REAL SPIR-V. shadergraph_check proves the
# generated GLSL has the right shape; this proves it is actually GLSL, using the
# same wrapper and the same compiler the editor uses. Skips itself when no
# compiler is present -- glslangValidator ships beside the editor but is not in
# a source checkout, and a check that goes red on a healthy machine teaches
# people to ignore red.
add_executable(shadercompile_check shadercompile_check/main.cpp
                                   ../editor/src/shader_compile_service.cpp
                                   ../engine/core/shadergraph/material_graph.cpp)
target_include_directories(shadercompile_check PRIVATE
                           ../editor/include ../engine/core/shadergraph)
target_link_libraries(shadercompile_check PRIVATE gws_logging)
target_compile_features(shadercompile_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(shadercompile_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# terrainbrush_check: the sculpting brushes (scene/terrain_brush.h) as plain
# functions on a heightmap: stay inside the radius, arrive without overshoot,
# conserve material when eroding, and survive a heightmap file.
add_executable(terrainbrush_check terrainbrush_check/main.cpp)
target_link_libraries(terrainbrush_check PRIVATE scene)
target_compile_features(terrainbrush_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(terrainbrush_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# terraintree_check: a terrain in pieces that get coarser with the distance
# (scene/terrain_tree.h): every cell in exactly one, none too coarse for its
# distance, never too many, and no gap between two of them.
add_executable(terraintree_check terraintree_check/main.cpp)
target_link_libraries(terraintree_check PRIVATE scene)
target_compile_features(terraintree_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(terraintree_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# foliage_check: the voxel bake of grown trees (scene/foliage_voxels.h): every
# surface lands in a filled voxel, coarser levels keep the projected coverage,
# bakes are deterministic, and the cache file round-trips and refuses damage.
add_executable(foliage_check foliage_check/main.cpp)
target_link_libraries(foliage_check PRIVATE scene)
target_compile_features(foliage_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(foliage_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# canvasview_check: the node canvas's coordinate maths. Everything that makes a
# node editor feel broken lives here -- clicks landing beside the cursor, links
# attaching to the wrong pin, the graph sliding away as you scroll. None of it
# shows in a screenshot and all of it is arithmetic. CanvasView is ImGui-free
# precisely so it can be tested.
add_executable(canvasview_check canvasview_check/main.cpp
                                ../editor/src/node_canvas.cpp)
target_include_directories(canvasview_check PRIVATE ../editor/include ../third_party/imgui)
target_link_libraries(canvasview_check PRIVATE imgui)
target_compile_features(canvasview_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(canvasview_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# shadergraph_check: codegen is where a shader graph fails SILENTLY. A graph
# emitting statements in the wrong order, dropping a branch, or writing an
# integer literal produces a shader that compiles cleanly and shades subtly
# wrong -- and "this material looks a bit off" points nowhere near the cause.
# Asserts declaration order, explicit conversion, cycle refusal, determinism
# and dead-code exclusion.
add_executable(shadergraph_check shadergraph_check/main.cpp
                                 ../engine/core/shadergraph/material_graph.cpp)
target_include_directories(shadergraph_check PRIVATE ../engine/core/shadergraph)
target_compile_features(shadergraph_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(shadergraph_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# curve_check: the half of 4.5 that can be wrong without LOOKING wrong. A
# gradient that reads its last stop early, or a curve that steps where it should
# ease, is invisible in a screenshot and obvious in motion -- where it reads as
# "the effect looks cheap" rather than as a bug with a location. Asserts the
# SHAPE of the interpolation, not just its endpoints.
add_executable(curve_check curve_check/main.cpp)
target_include_directories(curve_check PRIVATE ../engine/core)
target_link_libraries(curve_check PRIVATE glm)
target_compile_features(curve_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(curve_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# gbuffer_reconstruct_check: the world-position-from-depth formula used to
# remove tools/lighting_pass.frag's read of the G-buffer position
# attachment (F5, phase 1). Proven here, on the host, because no `gws test
# --gpu` check reads back a rendered pixel (issue #64) -- a wrong depth
# convention in the shader would otherwise ship silently.
add_executable(gbuffer_reconstruct_check gbuffer_reconstruct_check/main.cpp)
target_include_directories(gbuffer_reconstruct_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan)
target_link_libraries(gbuffer_reconstruct_check PRIVATE glm)
target_compile_features(gbuffer_reconstruct_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(gbuffer_reconstruct_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# cameradepth_check: the camera's depth runs from 1 at the near plane to 0 at the
# far one (camera_depth.h). Asserts that places 10 km away read back from it where
# they are, that the nearer of two walls wins there, that nothing drawn passes for
# sky, and that the frustum and the occlusion test go by the same rule.
add_executable(cameradepth_check cameradepth_check/main.cpp)
target_include_directories(cameradepth_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan)
target_link_libraries(cameradepth_check PRIVATE renderer meshoptimizer)
target_compile_features(cameradepth_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(cameradepth_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# lightgrid_check: which lights a pixel goes through (light_grid.h). Asserts that a place
# lies in its cell, that no light which reaches it is missing there, and that the lists stay
# short with a thousand lights.
add_executable(lightgrid_check lightgrid_check/main.cpp)
target_include_directories(lightgrid_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan)
target_link_libraries(lightgrid_check PRIVATE renderer)
target_compile_features(lightgrid_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(lightgrid_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# sunshadow_check: where the sun's shadow maps lie and when one is drawn again (sun_maps.h).
# Asserts that they cover the shadow distance wherever the camera walks, and that a map
# nothing changed in is kept.
add_executable(sunshadow_check sunshadow_check/main.cpp)
target_include_directories(sunshadow_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan)
target_link_libraries(sunshadow_check PRIVATE renderer)
target_compile_features(sunshadow_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(sunshadow_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# lampshadow_check: the tiles of the lamps' shadow map (lamp_tiles.h). Asserts that a place is
# looked up where it was drawn, that no two lamps share a tile, and that a lamp nothing moves
# around is drawn once.
add_executable(lampshadow_check lampshadow_check/main.cpp)
target_include_directories(lampshadow_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan)
target_link_libraries(lampshadow_check PRIVATE renderer)
target_compile_features(lampshadow_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(lampshadow_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# palette_check: the command palette RANKS the way a person expects. A palette
# that finds the right command but puts it fourth is one people stop using --
# the whole value is that the first hit is the one you meant. These assert
# order, not membership: "the list contains Save Scene" is true of a palette
# that returns everything in registration order.
add_executable(palette_check palette_check/main.cpp)
target_include_directories(palette_check PRIVATE ../editor/include)
target_compile_features(palette_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(palette_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# phase3exit_check: Phase 3's exit criterion, RUN rather than asserted. Every
# clause of it has its own passing check; none of them covers the sentence as a
# whole, and this phase's recurring lesson is that the bugs live between the
# parts. One scene: terrain in, navmesh baked from it, an agent walking it,
# locomotion driven by real motion, streaming forcing a rebase -- then all of it
# has to keep working.
add_executable(phase3exit_check phase3exit_check/main.cpp)
target_include_directories(phase3exit_check PRIVATE ../editor/include)
target_link_libraries(phase3exit_check PRIVATE editor_core gws_ai gws_world)
target_compile_features(phase3exit_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(phase3exit_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# navrebase_check: streaming and AI agents were verified separately; this is the
# interaction, which is where the bug was. A floating-origin rebase moves every
# entity but not the baked navmesh, nor the world-space goals and waypoints the
# agents remember -- and shifts are hundreds of units against a mesh tens across,
# so the agent lands nowhere near it and nothing reports an error.
add_executable(navrebase_check navrebase_check/main.cpp)
target_link_libraries(navrebase_check PRIVATE gws_ai)
target_compile_features(navrebase_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(navrebase_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# navbake_check: the navmesh must describe the scene that actually exists. The
# builder was verified long ago; its INPUT never was -- the only thing feeding it
# was a synthetic grid inside a demo. Asserts what the bake contains AND what it
# deliberately excludes, because both failures are silent.
add_executable(navbake_check navbake_check/main.cpp)
target_include_directories(navbake_check PRIVATE ../editor/include)
target_link_libraries(navbake_check PRIVATE gws_ai scene gws_logging)
target_compile_features(navbake_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(navbake_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# cullbench_check: parallel culling has to be FASTER, and agree with serial.
# Establishes where the crossover is, so the threshold in culling.cpp is a
# measurement rather than a guess.
add_executable(cullbench_check cullbench_check/main.cpp)
target_link_libraries(cullbench_check PRIVATE gws_jobs glm)
target_compile_features(cullbench_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(cullbench_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# editcoalesce_check: one drag must be one undo entry. The awkward cases are
# gestures people make without thinking -- dragging back to the start, clicking
# a checkbox, switching fields mid-drag -- and none can be checked by reading
# code. Keeping the rule ImGui-free is what makes them assertions.
add_executable(editcoalesce_check editcoalesce_check/main.cpp ../editor/src/edit_coalescer.cpp)
target_include_directories(editcoalesce_check PRIVATE ../editor/include)
target_compile_features(editcoalesce_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(editcoalesce_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# componentinspector_check: the Inspector's Gameplay Components, driven with
# mouse events and no window: adding, dragging, removing and equipping, each one
# undo step that undoes exactly that; every registered component drawn; and that
# main.cpp still calls the section, which went missing once for four months.
add_executable(componentinspector_check componentinspector_check/main.cpp)
target_include_directories(componentinspector_check PRIVATE ../editor/include)
target_link_libraries(componentinspector_check PRIVATE editor_core)
target_compile_features(componentinspector_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(componentinspector_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# presentmode_check: "vsync off" must pick a mode that does not cap. MAILBOX
# was preferred and logged as "uncapped" -- it is neither, which made the
# frame rate useless as a measure (75.1 fps vsync on, 75.3 off, on a 75 Hz
# panel). Pure header, no device needed.
add_executable(presentmode_check presentmode_check/main.cpp)
target_include_directories(presentmode_check PRIVATE ../engine/renderer/gpu/vulkan)
target_compile_features(presentmode_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(presentmode_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# profilescope_check: a GWS_PROFILE_ZONE written as a bare statement measures
# everything to the end of its enclosing block, which in the frame loop is the
# whole frame. Four of them reported plausible wrong numbers (stage_shadow
# read 10.5ms; correctly scoped it is 0.36ms). Source-text check -- the defect
# is lexical scope, so there is nothing left to inspect at runtime.
add_executable(profilescope_check profilescope_check/main.cpp)
target_compile_features(profilescope_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(profilescope_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# aoblur_check: the AO denoise must be sized to the technique's noise. The
# RT kernel was applied to every technique, so the analytic default paid 49
# taps where 25 would do -- 14-18ms of blur against 8.8-9.8ms of the GTAO it
# was cleaning. Pure header, no device needed.
add_executable(aoblur_check aoblur_check/main.cpp)
target_include_directories(aoblur_check PRIVATE ../engine/renderer/gpu/vulkan)
target_compile_features(aoblur_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(aoblur_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# shadersource_check: the GLSL a human edits must still compile to the SPIR-V
# that ships, and every shader has one source, in tools/. Compares the
# instruction stream minus debug info, so a toolchain upgrade does not read as
# drift.
add_executable(shadersource_check shadersource_check/main.cpp)
target_include_directories(shadersource_check PRIVATE ../engine/renderer/gpu/vulkan)
target_compile_features(shadersource_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(shadersource_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# undo_check: undo and redo of made and deleted objects: the same objects, with
# everything below them and all they had, in the same place. By hand it looks
# fine until the step after next finds nothing to act on.
add_executable(undo_check undo_check/main.cpp)
target_link_libraries(undo_check PRIVATE editor_core)
target_compile_features(undo_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(undo_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# objecttext_check: a copy of an object has all that the object has, every setting
# of every component. It reads the headers for what there is to set, so a new
# setting that the scene file does not keep fails here, and not in somebody's scene.
add_executable(objecttext_check objecttext_check/main.cpp)
target_link_libraries(objecttext_check PRIVATE editor_core)
target_compile_features(objecttext_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(objecttext_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# taskrunner_check: background work must not freeze the editor, and its
# completion callbacks must land on the editor thread. Both are the kind of
# property that seems fine until a driver crash appears days later in code that
# looks correct, so they are asserted directly.
add_executable(taskrunner_check taskrunner_check/main.cpp)
target_link_libraries(taskrunner_check PRIVATE gws_jobs)
target_compile_features(taskrunner_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(taskrunner_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# assetpath_check: a non-ASCII asset filename must still load. Caught a real
# failure where a 64 MB model could not be opened at all — narrow ifstream paths
# are read in the ANSI codepage on Windows. No ASCII-named test asset can catch
# this, which is exactly why it needs a check of its own.
add_executable(assetpath_check assetpath_check/main.cpp)
target_link_libraries(assetpath_check PRIVATE gws_asset_pipeline gws_logging gws_platform)
target_include_directories(assetpath_check PRIVATE ../editor/include)
target_compile_features(assetpath_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(assetpath_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# assetwatch_check: the shared file watcher behind every hot reload. Mostly
# negative behaviours — not firing on a half-written file is the property that
# makes reload trustworthy. Time is injected, so the suite stays instant.
add_executable(assetwatch_check assetwatch_check/main.cpp)
target_link_libraries(assetwatch_check PRIVATE gws_assets)
target_compile_features(assetwatch_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(assetwatch_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# material_check: the .mat asset format. A material sits between a person editing
# text and a descriptor set the GPU reads, and BOTH ends fail silently — a field
# that round-trips wrong just renders last week's roughness. Asserts the round
# trip field by field, that a missing file FAILS rather than parsing to a
# plausible white default, and that the content hash reacts to everything the GPU
# can see and to nothing it cannot (a rename must not churn descriptor sets).
# pbr_check: the surface model (pbr_brdf.h, the CPU mirror of tools/pbr_brdf.glsl)
# integrated over the hemisphere -- the white furnace, the layers' energy,
# reciprocity, the DFG table, the G-buffer's surface packing. Pure CPU.
add_executable(pbr_check pbr_check/main.cpp)
target_include_directories(pbr_check PRIVATE ../engine/renderer/include)
target_link_libraries(pbr_check PRIVATE glm)
target_compile_features(pbr_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(pbr_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_executable(material_check material_check/main.cpp)
target_link_libraries(material_check PRIVATE gws_assets)
target_compile_features(material_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(material_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# materialcache_check: the cache the editor puts in front of the .mat format.
# Every interesting behaviour here is a failure or reload behaviour — the kind a
# person experiences as "the editor is being weird" rather than as an error. A
# path that will not load must keep reporting nullptr (never a substituted white
# default) yet still be watched so creating the file later fixes the scene; a
# no-op save must report nothing changed; and set() must update memory WITHOUT
# writing, which is what makes dragging a slider affordable. Time is injected, so
# the settle window is exercised exactly rather than flakily.
add_executable(materialcache_check materialcache_check/main.cpp)
target_include_directories(materialcache_check PRIVATE ../editor/include)
target_link_libraries(materialcache_check PRIVATE gws_assets gws_logging gws_platform)
target_compile_features(materialcache_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(materialcache_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# terrainmat_check: the terrain material contract. Terrain moved from five
# reinterpreted sampler slots to a dedicated 14-binding layout, and both joints
# of that change fail SILENTLY. The binding indices C++ writes to are the ones
# GLSL declares, with nothing cross-checking them — bind a normal map where the
# shader reads albedo and the terrain renders, in the wrong colours, with an
# empty log. So this PARSES gbuffer_terrain.frag and asserts every index and
# sampler name against what vulkan_terrain_material.cpp writes, plus the std140
# offsets of the uniform block that gets memcpy'd into it. Also covers the layer
# resolution rule, whose inversion reads as "I assigned a material and nothing
# happened". No GPU: the shader is read as text and the rule is plain data.
add_executable(terrainmat_check terrainmat_check/main.cpp)
target_include_directories(terrainmat_check PRIVATE
    ../editor/include
    ${CMAKE_SOURCE_DIR}/engine/renderer/gpu
    ${CMAKE_SOURCE_DIR}/engine/scene/include
    ${Vulkan_INCLUDE_DIRS})
# Vulkan HEADERS only, deliberately not Vulkan::Vulkan: TerrainMaterialUniforms
# lives beside the class that uploads it, so reading its layout needs the header
# — but this check must never be able to touch a device, which is what keeps it
# runnable on a CI box with no GPU.
target_link_libraries(terrainmat_check PRIVATE gws_assets gws_logging scene gws_platform)
target_compile_features(terrainmat_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(terrainmat_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# playchanges_check: play mode must not eat a tuning pass — and must never write
# to the authored scene unless a change was explicitly ticked. Compiles the
# editor's play_mode_changes.cpp + ecs_bridge.cpp directly; both are GPU-free, so
# this whole feature is verifiable headless. And Stop gives every object back the
# gameplay components it had before Play.
add_executable(playchanges_check playchanges_check/main.cpp)
target_include_directories(playchanges_check PRIVATE ../editor/include)
target_link_libraries(playchanges_check PRIVATE editor_core)
target_compile_features(playchanges_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(playchanges_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# gameplay_check: F1/F2 ECS gameplay-authoring data path (authorable registry +
# reflection-driven read/write that the editor inspector uses).
add_executable(gameplay_check gameplay_check/main.cpp gameplay_check/definition_files.cpp)
target_link_libraries(gameplay_check PRIVATE gws_ecs gws_reflection)
target_include_directories(gameplay_check PRIVATE ../editor/include)   # items_templates.h (pure)
target_compile_features(gameplay_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(gameplay_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# movement_check: every move of ecs/gameplay_movement.h (walk, sprint, crouch,
# jump with coyote time and buffer, air jumps, slide, dash, mantle, glide, wall
# run, climb, swim, stamina) against boxes and a ground plane; the third-person
# camera rig (ecs/gameplay_camera.h) and the per-move animation clips.
add_executable(movement_check movement_check/main.cpp)
target_link_libraries(movement_check PRIVATE gws_ecs gws_reflection)
target_compile_features(movement_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(movement_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# export_check: what an exported game contains and how it is made
# (editor/include/game_export.h): settings, patterns, the plan, game.ini, the
# icon file, and a whole export read back -- the folder, the manifest, scripts
# built, icon and version inside the program, no console window, the .zip.
add_executable(export_check export_check/main.cpp ${CMAKE_SOURCE_DIR}/editor/src/game_export.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/game_update.cpp ../engine/core/assets/project_links.cpp ../engine/core/assets/asset_credits.cpp)
target_include_directories(export_check PRIVATE ${CMAKE_SOURCE_DIR}/editor/include ../engine/core/assets)
target_link_libraries(export_check PRIVATE stb_image gws_platform gws_compression)
target_compile_features(export_check PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(export_check PRIVATE version)
endif()
if(MINGW)
    target_link_options(export_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# gameupdate_check: an update of an exported game (editor/include/game_update.h)
# holds what has changed, makes exactly the new game, and changes nothing when
# it does not fit, is damaged or is interrupted.
add_executable(gameupdate_check gameupdate_check/main.cpp ${CMAKE_SOURCE_DIR}/editor/src/game_update.cpp)
target_include_directories(gameupdate_check PRIVATE ${CMAKE_SOURCE_DIR}/editor/include)
target_link_libraries(gameupdate_check PRIVATE gws_compression)
target_compile_features(gameupdate_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(gameupdate_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# crashsend_check: a player's crash report (editor/include/crash_send.h) names
# nobody, is asked about once, and goes out as its address wants it.
add_executable(crashsend_check crashsend_check/main.cpp ${CMAKE_SOURCE_DIR}/editor/src/crash_send.cpp)
target_include_directories(crashsend_check PRIVATE ${CMAKE_SOURCE_DIR}/editor/include)
target_link_libraries(crashsend_check PRIVATE gws_assets spdlog::spdlog)
target_compile_features(crashsend_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(crashsend_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# physrebase_check: a floating-origin rebase must be a change of coordinates and
# nothing else. Without it the Jolt world stays at the old origin and writes
# pre-rebase positions back over the entities -- the dynamic half of the level
# snaps back while the static half moves. The player is a CharacterVirtual, not
# a body, so it is not in the body list and gets left behind on its own.
add_executable(physrebase_check physrebase_check/main.cpp)
target_link_libraries(physrebase_check PRIVATE gws_physics)
target_compile_features(physrebase_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(physrebase_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# physics_check: Stage 4 Jolt physics verification (drop / determinism / scale /
# character / ECS bridge).
add_executable(physics_check physics_check/main.cpp)
target_link_libraries(physics_check PRIVATE gws_physics gws_ecs)
target_compile_features(physics_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(physics_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# lobby_server: lobby codes and the relay for online games
# (engine/core/network/include/lobby_server.h). Shipped with the engine, to be
# run on a machine the internet reaches; docs/systems/ONLINE_PLAY.md.
add_executable(lobby_server lobby_server/main.cpp)
target_link_libraries(lobby_server PRIVATE gws_lobby)
target_compile_features(lobby_server PRIVATE cxx_std_17)
if(MINGW)
    target_link_options(lobby_server PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# lobby_check: a lobby server in-process; a host's game registers a lobby and
# gets a code, joiners resolve it and connect real ENet transports through the
# relay (messages both ways, one split into many datagrams); wrong code,
# another game, full, closed, no server.
add_executable(lobby_check lobby_check/main.cpp)
target_link_libraries(lobby_check PRIVATE network gws_lobby)
target_compile_features(lobby_check PRIVATE cxx_std_17)
if(MINGW)
    target_link_options(lobby_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# net_check: Stage 7 transport verification (ENet loopback connect + ping/pong).
add_executable(net_check net_check/main.cpp)
target_link_libraries(net_check PRIVATE network)
target_compile_features(net_check PRIVATE cxx_std_17)
if(MINGW)
    target_link_options(net_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# repl_check: Stage 7 replication verification (server ECS world -> client world).
add_executable(repl_check repl_check/main.cpp)
target_link_libraries(repl_check PRIVATE network gws_ecs gws_serialization)
target_compile_features(repl_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(repl_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# dedicated_server: Stage 7 H3 — headless authoritative server (ECS world +
# transport + replication + Jolt physics at a fixed tick, no renderer/audio).
# Deployable binary.
add_executable(dedicated_server dedicated_server/main.cpp)
target_link_libraries(dedicated_server PRIVATE network gws_ecs gws_serialization gws_physics gws_trace gws_memhook)
target_compile_features(dedicated_server PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(dedicated_server PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# server_check: verifies the dedicated server end-to-end over real loopback UDP
# (connect -> avatar spawn -> input -> authoritative apply -> replicate -> despawn),
# plus Jolt physics stepped inside the server tick (falling body settles +
# replicates + deterministic).
add_executable(server_check server_check/main.cpp)
target_link_libraries(server_check PRIVATE network gws_ecs gws_serialization gws_physics)
target_compile_features(server_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(server_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# mp_check: Stage 7 editor NetSession integration (host<->client scene transform
# replication through the editor's NetSession, over real OOP scenes).
add_executable(mp_check mp_check/main.cpp ${CMAKE_SOURCE_DIR}/editor/src/net_session.cpp)
target_include_directories(mp_check PRIVATE ${CMAKE_SOURCE_DIR}/editor/include)
target_link_libraries(mp_check PRIVATE scene network gws_ecs gws_serialization)
target_compile_features(mp_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(mp_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# script_check: Stage 12 scripting verification (ScriptSystem + Python backend
# driven headlessly over a real OOP scene: lifecycle, spawn, hot reload, errors).
add_executable(script_check script_check/main.cpp ${CMAKE_SOURCE_DIR}/editor/src/old_logic_graph.cpp)
target_include_directories(script_check PRIVATE
    ${CMAKE_SOURCE_DIR}/editor/include
    ${CMAKE_SOURCE_DIR}/third_party/pocketpy)
target_link_libraries(script_check PRIVATE editor_scripting)
target_compile_features(script_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(script_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# prediction_check: Stage 7 client-prediction + server-reconciliation under
# simulated latency (header-only prediction.h; links network for the include + glm).
add_executable(prediction_check prediction_check/main.cpp)
target_link_libraries(prediction_check PRIVATE network)
target_compile_features(prediction_check PRIVATE cxx_std_17)
if(MINGW)
    target_link_options(prediction_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# audio_check: Stage 6 verification (headless, no device) — mixer gain/sum/
# pitch/loop/stop/voice-pool + lock-free queue + spatialisation + the ECS bridge
# (links gws_ecs for the AudioScene test; C++20 for EnTT).
add_executable(audio_check audio_check/main.cpp audio_check/long_sounds.cpp)
target_link_libraries(audio_check PRIVATE gws_audio gws_ecs)
target_compile_features(audio_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(audio_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# audiobus_check: Phase 4.9 verification — the mix-bus graph (gain folding
# through parents, mute, solo including soloed GROUPS, parent-cycle safety) and
# that Mixer::mix actually routes through it, metering post-fader.
add_executable(audiobus_check audiobus_check/main.cpp)
target_link_libraries(audiobus_check PRIVATE gws_audio)
target_compile_features(audiobus_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(audiobus_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# extension_check: Phase 4.8 verification — the editor-extension loader driven
# by a FAKE ScriptHost, so the command lifecycle (register / reload without
# duplicating / invoke-by-token / errors surfaced) is tested without a VM.
# Compiles editor_extensions.cpp directly: it is ImGui-free and depends only on
# the command registry and the ScriptHost interface.
# The REAL pocketpy host is linked in too: the fake host proves the loader, and
# only the real one proves that a person's .py file actually reaches the editor.
add_executable(extension_check extension_check/main.cpp)
target_include_directories(extension_check PRIVATE
    ${CMAKE_SOURCE_DIR}/editor/include
    ${CMAKE_SOURCE_DIR}/third_party/pocketpy)
target_link_libraries(extension_check PRIVATE editor_scripting spdlog::spdlog)
target_compile_features(extension_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(extension_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# docio_check: the three Phase 4 authoring documents (material graph, anim graph,
# sequence) had NO serialisation at all -- a material graph or a cutscene was
# lost when the editor closed. Every field is round-tripped at a NON-DEFAULT
# value, because a round trip of defaults passes against a writer that emits
# nothing (exactly how emitters and NPC agents went unwritten until 3.7). The
# strongest assertions are behavioural: identical generated GLSL, identical
# evaluation across the timeline, identical validation output.
add_executable(docio_check
    docio_check/main.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/doc_io.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/anim_graph.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/sequence.cpp
    ${CMAKE_SOURCE_DIR}/engine/core/shadergraph/material_graph.cpp)
target_include_directories(docio_check PRIVATE
    ${CMAKE_SOURCE_DIR}/editor/include
    ${CMAKE_SOURCE_DIR}/engine/core
    ${CMAKE_SOURCE_DIR}/engine/renderer/include)   # anim_graph_runtime.h
target_link_libraries(docio_check PRIVATE glm)
target_compile_features(docio_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(docio_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# gpuzones_check: the name/slot/liveness bookkeeping behind per-pass GPU timing
# (performance audit F2). Compiled WITHOUT GWS_ZONES_HAVE_VULKAN so the pure
# half is testable with no device -- the failure modes worth asserting (a slot
# that moves between frames, a full table aliasing two zones, a pass that
# stopped running still reporting its last value) are all in that half, and
# every one of them produces a believable overlay rather than an error.
add_executable(gpuzones_check
    gpuzones_check/main.cpp
    ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan/gpu_zones.cpp
    ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan/gpu_profiler.cpp)
target_include_directories(gpuzones_check PRIVATE
    ${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan)
target_compile_definitions(gpuzones_check PRIVATE GWS_ZONES_NO_VULKAN)
target_compile_features(gpuzones_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(gpuzones_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# rendersettings_check: the quality-preset and render-scale model (F3/F4/F6/F7).
# The assertions are about how such a control quietly fails to help -- a "Low"
# that lowers sample counts instead of disabling passes, a preset that
# overwrites the hand-edits it represents, a broken file that downgrades
# visuals or yields a render scale of 0.
add_executable(rendersettings_check
    rendersettings_check/main.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/held_share.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/render_settings.cpp
    ${CMAKE_SOURCE_DIR}/engine/platform/src/user_dirs.cpp)
target_include_directories(rendersettings_check PRIVATE
    ${CMAKE_SOURCE_DIR}/editor/include
    ${CMAKE_SOURCE_DIR}/engine/platform/include)
target_compile_features(rendersettings_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(rendersettings_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# userdirs_check: where per-user files live. Before it, every one of them
# resolved only %APPDATA%/%LOCALAPPDATA%, so on Linux settings, the pipeline
# cache and crash reports landed in the working directory (the repo root).
# Pure: resolves both OSes' rules on either host, so Windows CI checks Linux too.
add_executable(userdirs_check
    userdirs_check/main.cpp
    ${CMAKE_SOURCE_DIR}/engine/platform/src/user_dirs.cpp)
target_include_directories(userdirs_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/platform/include)
target_compile_features(userdirs_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(userdirs_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# profiler_check: Stage 14 verification — N4 network-profiler (Transport
# NetStats, NetProfiler bandwidth, prediction rollback depth) + N3 memory
# snapshot (per-tag tracker + opt-in AllocatorRegistry). Memory headers are
# header-only, so just add their include dir.
add_executable(profiler_check profiler_check/main.cpp)
target_link_libraries(profiler_check PRIVATE network)
target_include_directories(profiler_check PRIVATE
    ${CMAKE_SOURCE_DIR}/engine/core/memory
    ${CMAKE_SOURCE_DIR}/engine/core/profiler)   # N5 frame_capture.h (header-only)
target_compile_features(profiler_check PRIVATE cxx_std_17)
if(MINGW)
    target_link_options(profiler_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# texture_check: Stage 2 texture support & handling verification against a real
# Vulkan device (headless): SamplerCache dedup, TextureManager defaults/dedup/
# cooked-.ctex/hot-reload, GPU mip generation, BC7/BC5 compressed upload,
# Material shared-defaults + rewrite, streamable .vt tile access. Links the
# renderer (Texture/Manager/Material live there) + bc7enc for the in-process
# cook; NOT -static (the renderer stack isn't static-link-clean — run with the
# toolchain DLLs on PATH, same as the editor).
add_executable(texture_check texture_check/main.cpp)
target_link_libraries(texture_check PRIVATE renderer gws_asset_pipeline bc7enc)
target_include_directories(texture_check PRIVATE
    ${CMAKE_SOURCE_DIR}/engine/core/asset_pipeline)
target_compile_features(texture_check PRIVATE cxx_std_20)

# gbufferresize_check: VulkanGBuffer::resize used to leave its handles in the
# moved-from G-buffer, whose destructor then destroyed what the resized one
# owned. Resizes twice on a real device, records a pass into the result, and
# asserts the validation layers reported nothing. And the lines of View > Show,
# in front of a surface and behind it.
add_executable(gbufferresize_check gbufferresize_check/main.cpp)
target_link_libraries(gbufferresize_check PRIVATE renderer)
target_compile_features(gbufferresize_check PRIVATE cxx_std_20)

# terraingpu_check: the ground of the terrains on a real device, its shape
# (editor/terrain_meshes.h) and its paint (editor/terrain_materials.h): flies over
# two of them, sculpts and paints, two frames at a time, and reads back what the
# card has: each point as high as the ground is, the ground covered once, every
# dot of the paint, and nothing destroyed too early.
add_executable(terraingpu_check terraingpu_check/main.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/terrain_meshes.cpp ${CMAKE_SOURCE_DIR}/editor/src/material_pictures.cpp ${CMAKE_SOURCE_DIR}/editor/src/terrain_materials.cpp)
target_include_directories(terraingpu_check PRIVATE ${CMAKE_SOURCE_DIR}/editor/include)
target_link_libraries(terraingpu_check PRIVATE renderer scene gws_jobs gws_assets gws_platform)
target_compile_features(terraingpu_check PRIVATE cxx_std_20)

# scenedraws_check: the list of draws that stays from frame to frame
# (editor/scene_draws.h) against one that a plain loop makes from nothing, on a real
# device: after every single change, and in 1000 frames of random ones to a scene of
# 1500 objects, their models and their materials, whose files are written meanwhile.
# `scenedraws_check time` says how long it takes with 36,000 objects.
add_executable(scenedraws_check scenedraws_check/main.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/scene_draws.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/material_pictures.cpp ${CMAKE_SOURCE_DIR}/editor/src/model_stream.cpp ${CMAKE_SOURCE_DIR}/editor/src/read_model.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/terrain_meshes.cpp ${CMAKE_SOURCE_DIR}/editor/src/terrain_materials.cpp)
target_include_directories(scenedraws_check PRIVATE ${CMAKE_SOURCE_DIR}/editor/include)
target_link_libraries(scenedraws_check PRIVATE editor_core renderer scene gws_ecs gws_jobs gws_assets gws_serialization meshoptimizer gws_model_import tinygltf gws_platform)
target_compile_features(scenedraws_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(scenedraws_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# model_check: headless custom-model load + culling verification — loads models
# through the editor's own AssetMeshCache (scene_render_bridge.h) and runs the
# CPU frustum cull over the results. Diagnoses "model falls back to a cube"
# (load failure) and false-cull regressions without launching the editor.
add_executable(model_check model_check/main.cpp ${CMAKE_SOURCE_DIR}/editor/src/collider_mesh.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/material_pictures.cpp ${CMAKE_SOURCE_DIR}/editor/src/model_stream.cpp ${CMAKE_SOURCE_DIR}/editor/src/read_model.cpp)
target_include_directories(model_check PRIVATE ${CMAKE_SOURCE_DIR}/editor/include)
target_link_libraries(model_check PRIVATE renderer scene gws_ecs gws_jobs gws_serialization meshoptimizer gws_model_import tinygltf gws_platform)
target_compile_features(model_check PRIVATE cxx_std_20)

# modelimport_check: one plate with a picture, written in every model format
# (OBJ, glTF, FBX, USD, USDZ), must come out of the importers the same: size, up,
# front, normals, which corner of the picture is where, and the picture itself --
# also under turned, mirrored and unevenly scaled nodes. A glTF is read by the
# cooker, the renderer and the Mesh collider: all three are compared (no device).
add_executable(modelimport_check
    modelimport_check/main.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/collider_mesh.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../engine/core/asset_pipeline/gltf_import.cpp)
target_include_directories(modelimport_check PRIVATE ${CMAKE_SOURCE_DIR}/editor/include)
target_link_libraries(modelimport_check PRIVATE renderer gws_model_import tinygltf gws_platform)
target_compile_features(modelimport_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(modelimport_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# playphysics_check: the editor's play manager builds its physics world out of large
# scenes: every collider gets its place, and a model is read and shaped once however
# many sizes it stands there in.
add_executable(playphysics_check playphysics_check/main.cpp)
target_link_libraries(playphysics_check PRIVATE editor_play)
target_compile_features(playphysics_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(playphysics_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# debugshapes_check: the lines of View > Show say what the game goes by: a collider's lie on
# the body the physics makes of it, an agent's sight ends where can_see() says. Kept from frame
# to frame, and left out where they are far.
add_executable(debugshapes_check
    debugshapes_check/main.cpp
    ${CMAKE_SOURCE_DIR}/editor/src/debug_shapes.cpp)
target_include_directories(debugshapes_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu)
target_link_libraries(debugshapes_check PRIVATE editor_core gws_physics gws_ai)
target_compile_features(debugshapes_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(debugshapes_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# anim_check: Stage 5 animation verification (headless, no device) — two-bone
# + foot IK, and the data-driven AnimationStateMachine (transitions / blend /
# root motion). The animation classes live in the renderer lib (pure CPU math).
add_executable(anim_check anim_check/main.cpp)
target_link_libraries(anim_check PRIVATE renderer)
target_compile_features(anim_check PRIVATE cxx_std_20)

# skinning_check: Stage 5 GPU compute-skinning verification (live device) —
# builds a SkinnedMesh, runs the skinning dispatch with known bone matrices,
# maps the output vertex buffer back, and checks the weighted transforms.
add_executable(skinning_check skinning_check/main.cpp)
target_link_libraries(skinning_check PRIVATE renderer)
target_compile_features(skinning_check PRIVATE cxx_std_20)

# NOTE: hub_check / update_check moved to the standalone GameWorldshaperHub repo
# (its tests/ + hub_selftest) along with the Hub itself.

# skinned_import_check: rigged-glTF import verification (headless, no device) —
# generates a minimal rig, imports it via load_skinned_gltf, and checks the
# skeleton hierarchy, joint remap, inverse-bind, and animation sampling.
add_executable(skinned_import_check skinned_import_check/main.cpp)
target_link_libraries(skinned_import_check PRIVATE renderer)
target_compile_features(skinned_import_check PRIVATE cxx_std_20)

# ai_check: Stage 9 AI verification (headless, no device) — navmesh A*+funnel
# pathfinding (detour around a wall, unreachable islands) + behavior trees
# (selector/sequence running-memory, inverter, cooldown).
add_executable(ai_check ai_check/main.cpp)
target_link_libraries(ai_check PRIVATE gws_ai)
target_compile_features(ai_check PRIVATE cxx_std_20)

# ui_check: game-UI framework verification (headless, no device) — anchored
# layout, resolution-independent scaling, pointer/click semantics, focus
# navigation, HUD draw-list emission.
# controls_check: the action map (input/action_map.h): key names, defaults,
# rebinding, the settings text.
add_executable(controls_check controls_check/main.cpp)
target_include_directories(controls_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/core)
target_link_libraries(controls_check PRIVATE glm)
target_compile_features(controls_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(controls_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# uidoc_check: UI documents (.ui files: a game's menus and HUD as project
# data) -- parsing, placement, live values, buttons.
add_executable(uidoc_check uidoc_check/main.cpp)
target_link_libraries(uidoc_check PRIVATE gws_ui)
target_compile_features(uidoc_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(uidoc_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_executable(ui_check ui_check/main.cpp)
target_link_libraries(ui_check PRIVATE gws_ui)
target_compile_features(ui_check PRIVATE cxx_std_20)

# world_check: world-streaming verification (headless, no device) — grid math,
# cell load/unload with radius hysteresis, floating-origin rebase preserving
# absolute world positions.
add_executable(world_check world_check/main.cpp)
target_link_libraries(world_check PRIVATE gws_world)
target_compile_features(world_check PRIVATE cxx_std_20)

# vfx_check: particle-system verification (headless, no device) — spawn-by-rate,
# gravity/drag integration, life fade/reap, floating-origin rebase, and
# camera-facing billboard generation (quads face any camera).
add_executable(vfx_check vfx_check/main.cpp)
target_link_libraries(vfx_check PRIVATE gws_vfx)
target_compile_features(vfx_check PRIVATE cxx_std_20)

# combat_check: frame-data combat verification (headless, no device) — hitbox
# active windows, per-attack dedup, facing rotation, dodge i-frames, parry
# punish, multi-hit cadence, poise break, floating-origin consistency.
add_executable(combat_check combat_check/main.cpp)
target_link_libraries(combat_check PRIVATE gws_combat)
target_compile_features(combat_check PRIVATE cxx_std_20)

# crash_check: crash-handler verification — spawns child processes that segfault
# / abort / throw and confirms each leaves a crash report on disk, stalls one that
# is busy with the heap, plus in-process ring-buffer + write_report checks.
add_executable(crash_check crash_check/main.cpp)
target_link_libraries(crash_check PRIVATE gws_diagnostics)
target_compile_features(crash_check PRIVATE cxx_std_20)

# gws: the engine command line (Phase 1, issue #7). One entry point to
# everything the engine does without a GUI — the check suite, cooking,
# validation, builds — with --json on every command so CI, scripts and external
# agents are first-class callers. Links nothing: it drives the sibling tools.
add_executable(gws gws/main.cpp gws/receive.cpp ../engine/core/assets/project_links.cpp ../engine/core/assets/asset_credits.cpp)
target_include_directories(gws PRIVATE ../engine/core/assets)
target_link_libraries(gws PRIVATE gws_platform)   # diagnostics dir, shared with the editor
if(WIN32)
    target_link_libraries(gws PRIVATE ws2_32)
endif()
target_compile_features(gws PRIVATE cxx_std_20)
target_compile_definitions(gws PRIVATE GWS_ENGINE_VERSION="${PROJECT_VERSION}")
if(MINGW)
    target_link_options(gws PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# projectlinks_check: names of files that lead nowhere, files nobody names
# (assets/project_links.h). Driven by `gws validate`, the export, the editor.
add_executable(projectlinks_check projectlinks_check/main.cpp ../engine/core/assets/project_links.cpp)
target_include_directories(projectlinks_check PRIVATE ../engine/core/assets)
target_compile_features(projectlinks_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(projectlinks_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# sharedstore_check: finished work several computers have together
# (assets/shared_store.h): what one has made, the next one finds.
add_executable(sharedstore_check sharedstore_check/main.cpp)
target_link_libraries(sharedstore_check PRIVATE gws_assets)
target_compile_features(sharedstore_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(sharedstore_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# credits_check: who made a project's models, pictures and sounds
# (assets/asset_credits.h). Driven by `gws credits`, the export, the editor.
add_executable(credits_check credits_check/main.cpp ../engine/core/assets/asset_credits.cpp)
target_include_directories(credits_check PRIVATE ../engine/core/assets)
target_compile_features(credits_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(credits_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# worldgen: a whole world from a preset, as a scene, without the editor
# (scene/world_preset.h, the same build as the editor's World menu). Driven by
# `gws world`.
add_executable(worldgen worldgen/main.cpp)
target_include_directories(worldgen PRIVATE ../editor/include ../engine/scene/include)
target_link_libraries(worldgen PRIVATE editor_core)
target_compile_features(worldgen PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(worldgen PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# docgen: the component reference, generated from the authorable registry
# (issue #10). Documentation that cannot drift — it reads the same registration
# the inspector, the save sidecar and replication read. Driven by `gws docs`.
add_executable(docgen docgen/main.cpp)
target_link_libraries(docgen PRIVATE gws_ecs gws_reflection)
target_include_directories(docgen PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_features(docgen PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(docgen PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# headless: run a project's gameplay simulation with no window or renderer
# (issue #64). Driven by `gws run --headless`. Ticks through the SAME shared
# gameplay frame the editor uses, so headless and play mode cannot diverge.
# With --scenario it plays: scene, physics, player and scripts are the editor's
# own code (editor_play). The renderer is linked with it but never started.
add_executable(headless headless/main.cpp headless/play_scenario.cpp)
target_link_libraries(headless PRIVATE editor_play gws_scenario gws_ecs gws_reflection gws_serialization)
target_include_directories(headless PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_features(headless PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(headless PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# projectctl: read/modify a project's gameplay state from outside the editor
# (issue #8). The agent-facing half of the CLI — operates on files so every
# change is a diff. Driven by `gws project`.
add_executable(projectctl projectctl/main.cpp)
target_link_libraries(projectctl PRIVATE gws_ecs gws_reflection gws_serialization)
target_include_directories(projectctl PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_features(projectctl PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(projectctl PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# ---------------------------------------------------------------------------
# Ship the command line with the engine.
#
# Without this the CLI exists only in a dev tree: anyone installing through the
# Hub gets editor.exe and nothing else, so `gws` is unavailable to user
# automation, to the samples repo's CI, and to the Hub's upgrade preflight —
# which is specified to run the engine's own tooling against a candidate
# version. The sibling tools are included because gws drives them: `cook` needs
# assetcook, `run` needs headless, `project` needs projectctl, `docs` needs
# docgen, `world` needs worldgen.
#
# CPACK_STRIP_FILES strips these in the package, so the download cost is small.
install(TARGETS gws headless projectctl docgen assetcook worldgen lobby_server scenario_run
        RUNTIME DESTINATION "${GWS_ENGINE_DEST}" COMPONENT engine)

# innerloop_check: measure the inner loop so it can be defended (issue #13).
# Named *_check so `gws test` discovers it automatically. Report-only unless
# --enforce: timing on a shared runner is noisy, and a gate that cries wolf
# gets ignored — which is the failure this phase exists to prevent.
add_executable(innerloop_check innerloop_check/main.cpp)
target_compile_features(innerloop_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(innerloop_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# vfxgraph_check: VFX module-stack verification (headless, no device) — module
# stage membership, name round-trip, typed parameter access, stack execution
# order, .vfx round-trip including module order, and the validate() cases that
# otherwise fail silently.
add_executable(vfxgraph_check vfxgraph_check/main.cpp)
target_link_libraries(vfxgraph_check PRIVATE gws_vfx)
target_compile_features(vfxgraph_check PRIVATE cxx_std_20)

# bindless_check: slot bookkeeping for the bindless texture table (headless, no
# device). The Vulkan half of bindless fails loudly — a bad descriptor write
# trips validation. The bookkeeping fails silently: a slot handed out twice
# makes two materials share a texture, and a slot never reused runs the table
# dry, after which everything samples slot 0. Both render something plausible.
add_executable(bindless_check bindless_check/main.cpp)
target_include_directories(bindless_check PRIVATE ${CMAKE_SOURCE_DIR}/engine/renderer/gpu)
target_compile_features(bindless_check PRIVATE cxx_std_20)

# assetops_check: rename / duplicate / cut / copy / paste behind the asset
# browser's context menu. Every one of these can lose a file, and the failure
# modes are quiet: "CON.txt" is a reserved device name that fails to create
# without erroring, a trailing space is silently trimmed so the rename appears
# to do nothing, pasting a folder into its own subtree recurses until the disk
# fills, and a cut left on the clipboard turns one move into a stamp. Asserts
# the refusals as hard as the successes, and that a refusal leaves the disk
# untouched. Runs in a temp directory it creates and removes.
add_executable(assetops_check assetops_check/main.cpp)
target_link_libraries(assetops_check PRIVATE editor_core)   # a scene goes with all its files, and loads
target_compile_features(assetops_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(assetops_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# projectupgrade_check: scenes and prefabs of an older editor, brought up to date
# (project_upgrade.h). With a project's folder it does that to the project.
add_executable(projectupgrade_check projectupgrade_check/main.cpp)
target_include_directories(projectupgrade_check PRIVATE ../editor/include ../engine/scene/include)
target_link_libraries(projectupgrade_check PRIVATE editor_core)
target_compile_features(projectupgrade_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(projectupgrade_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# prefab_check: a prefab gives back the SUBTREE that was saved. The request was
# "save it with all properties and children", and both halves fail quietly: a
# writer that captures the entity but not its components produces a file that
# loads, names itself right, and is an empty box; a writer that keeps the ROOT's
# PARENT_ID -- the id of whatever it was parented to in the scene it came from
# -- produces a prefab that looks correct until the day that id exists in the
# target scene, and then parents itself to a stranger. Also asserts fresh ids,
# because reusing the saved ones means two copies of one prefab collide; that an
# enemy placed from a prefab fights as the one it was made of; and that the two
# older kinds of .prefab file still open.
add_executable(prefab_check prefab_check/main.cpp)
target_include_directories(prefab_check PRIVATE ../editor/include ../engine/scene/include)
target_link_libraries(prefab_check PRIVATE editor_core)
target_compile_features(prefab_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(prefab_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# texgen_check: the starter textures a new project has none of. Two failure
# modes, neither of which errors: a BMP with the wrong row stride SHEARS
# diagonally rather than failing to load (and 512 is divisible by 4, so a
# forgotten pad passes at the default size and breaks at every odd one), and a
# generator that emits a flat colour produces a perfectly valid image that
# teaches nothing -- a mirror and a matte surface reflect a flat colour
# identically, which is the exact thing a checker exists to show. So the
# pattern is asserted, not just the header.
add_executable(texgen_check texgen_check/main.cpp)
target_include_directories(texgen_check PRIVATE ../editor/include)
target_compile_features(texgen_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(texgen_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# assetdrop_check: what dropping an asset on something MEANS. The rules live
# apart from any panel because a drop can land in several places (a hierarchy
# row, the viewport) and if each decided for itself they would disagree -- a
# texture that sets the albedo in one place and silently does nothing in
# another is not a bug anyone reports clearly. Every failure mode asserted here
# is a quiet one: a material on a light has nothing to apply to, a texture on a
# shared material repaints every object using it, and an .hdr treated as an
# ordinary texture sets an albedo to an equirectangular sky, which renders --
# as nonsense. Asserts that no combination of kind and target is ever silent.
# And what a drop into the viewport is for: the object or the terrain under the mouse.
add_executable(assetdrop_check assetdrop_check/main.cpp)
target_link_libraries(assetdrop_check PRIVATE editor_core)
target_compile_features(assetdrop_check PRIVATE cxx_std_20)
if(MINGW)
    target_link_options(assetdrop_check PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# vscript_check: the visual scripting core (headless, no device) -- flow
# control, pure-node evaluation, variables, functions, custom events, waits,
# arrays, the text format, run-time errors and pausing at a breakpoint.
add_executable(vscript_check vscript_check/main.cpp)
target_link_libraries(vscript_check PRIVATE gws_vscript)
target_compile_features(vscript_check PRIVATE cxx_std_20)
