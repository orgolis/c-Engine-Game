# Models and colliders

## Which files work

| File | Shape | Colour | Movement |
|---|---|---|---|
| `.glb`, `.gltf` | yes | every picture a glTF can have: colour, normals, metal, roughness, glow | yes, see [Characters](CHARACTERS.md) |
| `.fbx` | yes | the colour, metal and roughness, and the colour's picture | no |
| `.usd`, `.usda`, `.usdc`, `.usdz` | yes | the same | no |
| `.obj` with its `.mtl` | yes | the same | no |

So glTF is the best choice when the program that made the model can write it, and the only
one for anything with bones. FBX and USD are read since v0.9.51.

A glTF may keep its numbers small (`KHR_mesh_quantization`, `gltfpack` without `-c`): a large
model is then about half as big. One whose triangles are packed (Draco, `gltfpack -c`,
**Compression** in Blender's export) is refused, with a message that says so.

**To bring a model in**, drop its files on the editor window. They are copied to
`assets/models`. Drop everything that belongs together at once: the `.obj` with its `.mtl`
and pictures, the `.gltf` with its `.bin`. A `.glb`, a `.usdz` and an FBX with embedded
media have it all in one file. Then drag the model from the asset browser onto an object,
for example a new cube: it gets that shape. The object can be in the hierarchy or, since
v0.9.53, in the viewport.

**When the file changes**, the model in the editor changes with it. Export it again from
Blender and look. The same goes for a picture that Substance or another program writes again.

**Materials of your own on parts of a model** (0.9.70): the Inspector's *Material* lists the
materials the model brings, by the names they have in Blender. Drag a `.mat` onto one, and it is
drawn in its place, on this object. It belongs to the name, not to the part: export the model again
with more parts or in another order, and everything you assigned is still there. A name the model
no longer has stays in the list, marked *no longer in the model*, in case it comes back. *Use this
material instead of the model's own* above the list replaces all of them at once.

Blender: give every material a name you keep, and export as glTF (`.glb`) over the old file.
Substance Painter: export its pictures over the old ones in `assets/textures`; the `.mat` that uses
them shows the new ones.

**When an object stays a cube**, its model cannot be read. The log says why: the file
is not there, or a `.gltf` came without its `.bin`, or it is damaged. When only the picture
is missing, the log names the picture.

**While nothing is there yet**, the model is still on its way, or the graphics card has no room
for it. See the next part.

## Large maps: near first

When a scene is opened, in the editor or in Play, it is there at once and its models come after:
those around the camera first, then those further away. You can already look around, select, move
and frame (**F**) objects whose model is not there yet. At about the same distance,
large ones come before small ones, and what is in front of the camera before what is behind it.
Fly somewhere else while a map loads, and the models there are next. In Play, what is near a
player counts like what is near the camera.

A map may have more models than the graphics card has memory for. Then the nearest are there and
the furthest are not shown. Nothing further away is there while something nearer is missing.
Models that no object uses any more leave the card after about 15 seconds, also after another
scene was opened. A map whose models all fit keeps every one of them.

**Memory for models** in the render settings says how much they may take. *Automatic* is what the
driver gives the program, less what everything else needs, less a reserve of a sixth. The line
below it says how many models are there, how much memory they take and, when they do not all fit,
how far they reach. Untick *automatic* to set a limit of your own; it is saved with the other
render settings.

- The pictures of a material file (`.mat`) are read in the background too. Until they are there, the
  object is drawn with the plain colours of its material.
- One model is there as a whole or not at all, with its pictures. A town in one file cannot come
  bit by bit: keep houses and streets in files of their own.
- A model that is larger than all the memory for models is not shown, and the log names it.
- Only what is drawn is let go. Colliders, scripts and sounds of an object far away stay.
- Plants and characters are not part of this. The models that plants use are, and count as near.
- The log says when the 300 m around the camera are complete (`[models] the surroundings (300 m)
  are there`), and when everything is that there is room for (`[models] everything that is wanted is
  there`), each with the seconds since the first picture of the scene and the memory used. How long
  reading the scene file itself took before that is the zone `scene.load`.
- While the Viewport is hidden nothing is drawn, and no model comes.

**The second time is much faster.** The first time a `.glb` is read, its coarser levels, clusters
and tangents are worked out. The finished model is then kept in your user folder (`cache/models`
beside the collision shapes, at most 4 GB; what was not used for longest goes first). It is made
again when its file changes. You may delete the folder at any time. *Make every model anew* in
**View > Debug switches** (`GWS_NO_KEPT_MODELS=1`) does without it.

*All models at once* in **View > Debug switches** (`GWS_MODELS_AT_ONCE=1`) reads every model in no
order and keeps it, as before. A model that is on its way is a cube then.

## Size and direction

- 1 unit is 1 metre, and Y is up. FBX and USD files say what their own unit and up axis are,
  and the model is turned and scaled to fit: 180 cm in the file are 1.8 m in the scene. A USD
  file that names no unit is in centimetres; that is the rule of the format.
- An OBJ says neither. Its numbers are taken as metres with Y up, so choose that in the
  export.
- A model faces +Z.

## Pictures

A picture is looked for where the file names it, and then beside the model. The path is
often one of the computer the model was made on, so putting the picture next to the model
is enough. Names may have spaces and letters of any language.

The picture replaces the colour of the material. For more than one picture on an FBX, USD
or OBJ (normals, roughness, glow), give the object a [`.mat` file](MATERIAL-AND-PBR-SYSTEM.md).

## A model of several parts

A glTF can have parts below parts: a scope on a gun, a lens in the scope. Each stands where
the file puts it, turned, scaled and mirrored by everything above it, and a Mesh collider has
it in the same place. What the file's scene leaves out is not shown. In a model with bones,
a part that merely hangs on a bone moves with that bone.

Nothing has to be ticked in the export for a normal map: when the file has no tangents, they
are calculated. A file without normals gets flat faces.

Until v0.9.51 a part below another one stood in the wrong place, and somewhere else again for
its collider. A model joined into one part to avoid that still works.

## Colours in the corners

Since v0.9.55 the colours that a glTF keeps in its corners (`COLOR_0`) are multiplied with the
base colour, as the format says. Shade can be put into a model that way, or a colour of its own
for every house of a town that has one picture for all of them. It works on still models, on
characters and on see-through ones, and reflections and bounced light have them too.

- The numbers are linear, with or without a fourth for how solid the corner is. Blender's
  *Color Attribute* is exported like this when the material uses it.
- Darker corners also darken what the sun reaches. For shade that only takes the light of the
  sky, use the material's occlusion picture, and not both for the same shade.
- Levels of detail keep corners where the colour changes, so shade does not fade with the
  distance.
- A model without colours needs no more memory than before. One with them needs 8 bytes more
  for each corner.
- In a material graph, *Vertex Color* gives these colours. The graph decides what they do.
- FBX and USD files: they are not used. Many of those keep something else there, such as how
  much a leaf moves.

## Fewer triangles further away

A model that is drawn as it is (not a character) gets up to three coarser levels when it is
read, with a half, a quarter and a tenth of its triangles. They take over at 16, 40 and 90
times its radius. A level that is hardly simpler than the one before is left out: a box stays a box.

Since v0.9.55 one level fades into the next over the last 5 % of the way, so nothing jumps. In
that strip both are drawn, each in other pixels. Objects with a material graph change at once,
and so do the shadows. `GWS_NO_LOD_FADE=1` switches the fading off.

## Seen only up to a distance

Since v0.9.55 an object can have a largest distance to be seen from: **Seen up to (m)** in the
Inspector, 0 for any. Farther away it is not drawn, throws no shadow and is in no reflection,
in the editor as in the game. It is measured to the nearest point of the object's box.

This is for small things on a large map: a letter box is a dot at 200 m, but still costs the
card and the CPU as much as a house. It is there from one frame to the next, without a fade, so
the distance has to be one at which it is small. Colliders, scripts and sounds do not care. It
does not work on the ground, on plants (they have a distance of their own), on characters, or on
what hangs below the object: each has its own.

## Surfaces with two sides

A leaf, a flag or a sheet of paper is seen from both sides. A file can say so, and then the
backs of its triangles are drawn too, lit as the side that is seen: in the picture, in see-through
surfaces, and for the rays of reflections and bounced light. Shadows were always cast by both.

- glTF: *double sided* of a material (`doubleSided`). Blender writes it for every material whose
  *Backface Culling* is off, which is how a new one starts.
- USD: `doubleSided` of a mesh. The material the mesh uses gets it, so other meshes with the same
  material have it too.
- FBX: only where the material has a property for it (the glTF material of 3ds Max). Most files
  say nothing. Tick *Two sides* in a [`.mat`](MATERIAL-AND-PBR-SYSTEM.md) then.

**Closed bodies.** Nobody sees the backs of a closed body: its own front is before them. When a
model with such materials is read, its closed parts are found, and they are drawn from one side,
as before, for what they cost before. Closed means: every edge is shared by triangles that run
along it opposite ways, and the triangles face outward. Points at the same place count as one, and
a body may have several materials. A room made of a plain closed box therefore still shows nothing
from inside: give its walls a thickness, turn its faces inward, or leave out one of them.

What is not closed costs up to twice the triangles, and *Skip back sides early* does not leave
any of it out. So for a large open model that nobody walks behind, such as the front of a house or
a piece of ground, tick *Backface Culling* in Blender before the export. These always count as open:

- a part with holes cut out, or see-through, or one joined to such a part
- a body that is inside out, because its backs are what there is to see
- a body with a hollow inside that is closed too (its inner wall faces inward)
- a part whose own material has one side, when a `.mat` with *Two sides* is put on it

**Cooked models** (`.pak`) do not say which material has two sides. They are drawn from both sides
anyway, and a back is lit like its front.

## What is not read from glTF yet

- Compressed files (Draco, meshopt). They stay a cube, and the log says so. Pictures as KTX2
  or WebP: the model is there without them.
- Blend shapes, cameras and lights.
- A layout of its own for one of a material's pictures: all of them lie as the colour's does.

## What is not read from FBX and USD

- bones, animations, cameras and lights
- in USD, what a file refers to in other files (references, payloads, layers) and the copies
  of a point instancer. Export the scene as one flat file, or as USDZ.

## Colliders

A collider is what other things bump into. Its shape is a box, a sphere, a capsule, a
cylinder, a plane, or the model itself (**Mesh**). A model that moves collides as if a
cloth were pulled tight around it, without its holes and dents.

| Setting | What it does |
|---|---|
| **Trigger** | Not solid. People, crates and bullets go through it, and gravity leaves it alone, so the settings below are gone. To notice who is inside, add a **Trigger Volume** component. |
| **Dynamic** | Falls, rolls and gets pushed. Off: it never moves. |
| **Mass** | In kilograms, for a dynamic one. |
| **Friction** | 0 is ice, 1 is rubber. Both that touch count. After the same push of 5 m/s a crate slides 14 m in three seconds on 0, and stops after 1.7 m on 1. Starts at 0.5. |
| **Bounce** | 0 stays down, 1 comes back up as high as it was. Of two that touch, the larger counts. Starts at 0.2. |

**View > Show > Colliders** draws them in the viewport, and **Triggers** those that are not
solid (see [Debug switches](../testing/DEBUG_SWITCHES.md)).

People do not slide: friction and bounce are for things. Before v0.9.51 a trigger was solid.

A size below zero mirrors an object, and it is solid where you see it. Until v0.9.52 a mirrored
object with a Mesh collider was solid turned the wrong way.

**Many of them.** A map may have as many solid things as it needs, solid plants included.
A model that is placed a thousand times is read once, whatever sizes it is placed in, and not
again when you press Play the next time. When something has a Mesh collider and its model is
missing, a message says so as Play starts, and the log names the object. Until v0.9.52 there
was room for 65,535 solid things: on a map with more trees than that, the houses had no
collision and nothing said so.

**Large ones.** What a model collides as is worked out before you press Play, while you edit:
on up to half of the processor's cores (eight at most), which give way to the editor. It
stops when the map changes, when you press Play and when you cancel "Preparing Play"; what
is ready by then is used. It begins with what is near the player. The result of a model with 4,000 triangles or more is also kept on
disk, so the next start of the editor, or of an exported game, reads it instead of working it
out again: 0.04 s instead of 2 s for a million triangles. They are written after everything
else, so nobody waits for that; what is not written when the editor closes is worked out again
the next time. The files are in
`%LOCALAPPDATA%\GameWorldshaper\cache\shapes` (`~/.cache/gameworldshaper/shapes` on Linux),
never in the project or in a game's folder. They take 1 GB at most; then those that were not
used for the longest time go. You may delete the folder whenever you like.

## Play on a large map

Play does not wait for a whole city. It begins when everything within 64 m of the player and
the camera is solid, measured to the nearest point of each thing and not to its middle. The rest
is made in the background, near first, and joins while you play: models, terrains, and solid
plants by squares of the ground. Whoever goes somewhere else takes "near" along, and in an online
game the ground round every player counts. What is solid once stays solid until Stop.

A map whose colliders are ready, or are little work, has all of them when Play begins, as before
(in a forest of more than about 160,000 solid trees only the near ones).
How much work it is is estimated from the sizes of the files, so a map begins the same way each time.

**Nobody falls through ground that is not there yet.** What moves stands still where something is
missing on the ground under it, and goes on by itself when it is there:

- Crates and other dynamic objects hang where they are, solid. A push they get meanwhile is kept
  (not by one whose own model is still being read: it has no body yet).
- The player waits as well: after a teleport, a loaded game, or when falling or running faster than
  the ground comes. They can look around. The ground round them is made next. The game does not stop
  for it, because a whole frame may take seconds when a large model is in the way.
- Creatures and vehicles stand still, and nobody goes limp there.

**Rays** (of scripts, shots, abilities) go through what is missing and may hit something behind it.
Before a script puts something far away on the ground with a ray, it asks `place_ready` (a point and
a radius in metres; **Place Ready** in a logic graph) and tries again in the next frame when the
answer is no. The height does not count. (A C++ script looks at `get_setting("engine.place_ready")`
first: an older engine does not have it.)

Three kinds of model have to be read before Play begins, wherever they are, because their files do
not say how large they are: OBJ, FBX and USD, and a glTF with bones. For a large map use glTF.

*View > Debug switches > Physics > Play waits for every collider* (`GWS_PLAY_ALL_AT_ONCE=1`) is the
old way, to compare. Switched on while colliders are coming, it waits for all of them. Runs that have
to repeat exactly (`GWS_FIXED_DT`, `GWS_TEST_REPLAY`) always have everything first.

## For programmers

`import_model` (`engine/core/asset_pipeline/model_import.h`) reads OBJ, FBX and USD for the
editor, the physics and the cooker alike. A glTF goes through `Model::PlacedMeshes` (which
mesh is shown where) and `Model::ShapeOf` (its points, whatever the file keeps them in) in
`third_party/tinygltf/tinygltf.hpp`, which is our own code. The renderer, the physics and
the cooker all use those two. `generate_tangents` (`engine/renderer/include/mesh_tangents.h`)
is what a normal map gets when the file has no tangents. The triangles of a Mesh collider come
from `collider_triangles` (`editor/src/collider_mesh.cpp`). `ScenePlaybackManager` keeps the
finished shape of each model and gives it to the physics as often as it is placed
(`PhysicsWorld::add_model_body`).

What the picture has of a still model is kept by `AssetMeshCache`
(`editor/include/scene_render_bridge.h`). `AssetMeshCache::frame` (`editor/src/model_stream.cpp`)
runs once a frame before the objects are drawn. Which models are wanted, in which order and what
goes is decided in `engine/core/world/near_first.h`, which knows no graphics card. A model takes
these steps:

1. A worker reads what the file says of itself (`GltfLoader::peek`: how far it reaches, how many
   points), 64 files at a time. Other formats say nothing without being read, so until then their
   object's own size and the size of the file have to do.
2. When its turn comes, a worker reads all of it (`read_model`) into a `ReadyModel`
   (`vulkan/vulkan_ready_model.h`): points, coarser levels, clusters, tangents and pictures, as
   they go to the card. A finished `.glb` is kept as bytes (`vulkan/ready_model_file.h`,
   `engine/core/assets/kept_files.h`) and only read back the next time. Raise
   `kReadyModelVersion` when a model is made in another way than before.
3. When there is room, a worker makes its buffers and fills staging memory (`put_on_card`).
4. The main thread makes its materials (`finish_scene`) and records the copies into the commands
   of that frame: 32 MB or 2 ms of them at most. It never waits for the card.

What is let go lives four more frames, until no frame can need it. `Model&` stays where it is until
`clear()`, but its `scene` can go: whoever keeps something of it from one frame to the next has to
look at `Model::stamp`, as `SceneDraws` does, or ask again every frame. A `Mesh::DestroyListener`
is called on the main thread when a mesh is freed. `Model::coming()` means: draw nothing.

`PhysicsWorld::make_model_shape` looks for a shape in memory, then on disk
(`engine/core/physics/shape_cache.h`, `engine/core/assets/kept_files.h`), and makes it when it is in neither. It is found by a
hash of the triangles together with Jolt's version and the settings it is built with, so a
file can be unused but never out of date. By which hash a model file is known is kept beside it,
under a hash of the file's own bytes: the file is still read at every start, but not taken apart,
which was most of the work. (Not for a `.gltf`, whose points are in another file.) Whoever changes
what `collider_triangles` makes of a file counts `kColliderRecipe` up. A file
that is cut off, damaged or not one of these is refused before Jolt sees any of it, and the
shape is made again. Whoever changes how a mesh is made (`cook_mesh`) in a way those settings
do not show counts `kRecipe` in `mesh_version` up. Nothing is kept on disk until
`collider_cache().use(folder)` is called: the editor does it at its start, the checks and the
dedicated server do not. The work before Play is `ScenePlaybackManager::PreparePhysics`, on
the threads of `gws::tasks::background_for` (`engine/core/jobs/background_for.h`).

What comes while the game runs is in `ScenePlaybackManager` too (`BuildPhysicsWorld` decides what is
near, `JoinColliders` adds for 2 ms in each frame, and needs about one more to hand them over), with its parts in `editor/include/play_colliders.h`.
Background threads only make shapes, out of copies: bodies are made and added on the main thread
between two steps, all of a frame as one batch (`PhysicsWorld::begin_adding`). How large a model is
comes from the first lines of its file (`collider_box`). `PlaceReady` answers whether a place is ready,
`CollidersToCome` how many are missing, and `FinishColliders` waits for all. A body is held with
`PhysicsWorld::hold`. Stop does not wait for the pieces in hand; closing the editor does. Solid plants
are asked for in `editor/include/solid_plants.h` and nowhere else.

`world_check` lets a camera walk, fly and jump through a map that does not fit, without a card, and
`scenedraws_check` does it with one and reads back what the meshes that are drawn have in the
card's memory.

`modelimport_check` writes one plate in every format and in every way a glTF can keep it, and
compares the picture, the collider and the cooked file with it; `model_check` loads it as the
editor does, on the graphics card. `skinned_import_check` does the same for a model with bones.
`modelimport_check` also asks which bodies are closed and which sides are drawn, and `model_check`
draws a sheet and a ball with one and with two sides, and looks at the normals.
`playphysics_check` starts Play with 66,000 trees and with one model in 2,000 sizes, and asks
with rays what is solid; it also stops the work before Play halfway, and begins Play while it
runs. It begins a map of sixty tiles with the two near ones, drops a crate and sends the player where
the ground is still missing, stops in the middle, and compares the world in the end with the one that
is made all at once. `physics_check` asks a shape from the disk and a new one with the same rays, and spoils
the file in nine ways.
