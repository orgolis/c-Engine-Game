# Worlds and water

## A whole world from a preset

The editor's World menu (and `gws world`, below) builds a landscape from one
choice -- Rolling hills, Mountains, Islands, Plain: ground generated and worn
by erosion, rivers let out at the highest points and carved into the ground,
biomes laid on it, ground textures and foliage placed. Everything it makes is
ordinary objects and components, editable afterwards with the usual tools.

### Rivers

Water from a spring runs the steepest way down -- over the land with its
hollows filled, so it always reaches the edge of the land (or the sea) in one
go instead of wandering between hollows. Where the ground under it lies more
than 3 m (the preset's `breach`) below that filled land, the river widens into
a **lake** at the level of the lake's rim; shallower hollows it cuts straight
through. Its bed is carved into the ground, always falling.

Each stretch of river between lakes is **one water surface**: a Water component
with a **path** -- points downstream, each with its level and half width -- that
the surface follows as a continuous ribbon, its level falling with the bed,
its ripples flowing downstream (faster where it falls steeply, with foam where
it runs fast). A lake is a flat surface at its level, over **its own basin**:
its shape (the ground it filled, grown a little to run on under the shore) is
kept with it, so it does not flood a river valley or another lake that crosses
its bounding box. A water surface only shows where the ground is below it, so
a river shows in its bed and a lake takes the shape of its shore. Nothing
grows under the water: the foliage masks are cleared where the ground lies
below a river or a lake.

Two rivers running into the same lake make one lake surface. A river that
reaches another river (or its lake) **joins it there and ends**: there is one
water surface on any bed, never two one on the other. A river that flows into
a lake ends at the shore -- none of its points lie under the lake -- and the
lake's bed is the filled hollow, not a trench carved under it.

Where surfaces meet (a river's mouth at a lake) only the nearest one is drawn
at each pixel: the water is drawn twice, depth first, so two surfaces at
almost the same level never show through each other or flicker.

**Mouths, ends and falls** (0.9.22). A river whose end lies at a lake's (or
the sea's) level, inside or beside its water, eases to that level over its last
metres and runs on a few metres into it, widening and calming -- its flow,
rapids and swell fade into the lake's slow drift, so there is no seam or step
at the mouth. An end that joins nothing (a spring, or where a stretch stops)
narrows to a rounded tip instead of stopping in a straight cut. Where the path
drops more than it runs (more than 0.7 m per metre, at least 0.5 m), the water
keeps its level to a lip just before the foot and falls there as a near-upright,
fast, streaked sheet; below it the water churns white for about one and a half
times the height of the fall.

**Where water meets water** (0.9.26). A joined end no longer competes with the
water it runs into for "nearest surface": the lake's swell rising and falling
through the river's calm end used to leave a ragged patchwork of the two. Now
the end -- from where its level starts easing -- is drawn after all the water
is shaded, over it, and fades out from where its centre line enters the other
water to the end of the run-on, its sides softening as soon as they are in that
water. A river whose end lies in another river (a tributary) joins it the same
way: it eases to that river's level only over the stretch inside it, turns
with its current, stays between its banks, and fades into it instead of laying
a rounded tip over it. A river that *starts* on another river's water has no
tapered tip there; a river drawn in two goes, the second starting where the
first ends, reads as one (`VulkanWaterPass::build_river`). Shaped lakes are
outlined by marching squares over their cells, so an edge that is not hidden
by a bank cuts corners diagonally instead of in cell steps (`add_lake`).

The ragged line where water met a steep bank was the ground, not the water:
every terrain cell was split along the same diagonal, so a steep bank running
the other way became a row of alternating facets -- a sawtooth wall, and a
stepped waterline where the flat surface cut it. Each cell is now split along
the diagonal whose corners differ least in height (`terrain_piece_mesh.h`,
however coarse the piece). Not yet handled: a joined end
has no depth test against other water, so it can show over nearer water in
front of it.

**Shores, outlets and the sea** (0.9.27).
- **No dark rim.** The thin dark line round every lake and river was the
  caustics. The photon mesh thins out at the water's edge, so the ground just
  under the waterline got less than the plain sun. The caustic now grows in over
  the first 30 cm of water, and a shore is lit like dry ground down to the
  waterline.
- **No cracks.** A shaped lake's long merged strips now carry every vertex the
  row beside them has, plus one every quarter of the swell's length, so the
  swell no longer opens hairline cracks across the lake.
- **The sea only joins where it is.** The terrain's sea is now water only where
  the land lies below it. Before, any river within 2.5 m of sea level counted as
  "in the sea" over the whole terrain, and was calmed, levelled and faded for its
  last tens of metres.
- **Carved beds have banks.** A carved river bed now slopes up at about
  35 degrees to the land on either side, instead of stopping in a wall.
- **Outlets cut from the shore.** A river drawn out of a lake, or into a lake or
  the sea, takes its bed from the dry ground. Through standing water the bed
  carries on flat, and lowers only floor that is higher. It used to start from
  the lake's floor and cut the whole channel that deep.

**Rivers in play** (0.9.27). Play finds a river where it shows, not where its
path was drawn: the same shaping the renderer uses (`water_shape.h`) runs at
play start, so a swimmer at a river's mouth is at the lake's level, and the
narrowed tip of a spring is no wider in play than on screen. Rivers flow: a
swimmer is carried along on top of their own stroke, and floating objects
drift downstream, fast down rapids and slowly where a river has joined a lake
or the sea.

**Where a river runs into still water** (0.9.28). The lake or the sea takes
the river on: near the mouth it has the river's current, colour and ripples
and no swell, fading back to its own look over a few river widths. The river
itself stops where it has dropped to that water's level, so there is one
surface, not a river drawn over a lake. Since 0.9.29 a river running into
another river does the same: it stops where it meets the other's level, and
the bigger river carries its colour and current on downstream as a plume
fading over a few widths (it was drawn over the other, fading out). The data
is a small top-down "water map" built from the rivers (`water_map.h`); play
reads its current too.

**Lake currents, priority and the water field** (0.9.28). All the water over
the terrains is gathered into one top-down grid: which body is where, its
level, its current, how deep it is and how far to the shore. Lakes get a
current from where rivers run in to where they run out (slow: a third of the
river's speed at most), and their ripples drift along it; in Play swimmers
and floating objects feel it. Where two still waters overlap (a lake inside
the sea's rect, two lakes), the one with the higher **Priority** (Inspector,
water component; equal: the higher surface) is the water there, and the
other does not draw there -- one clean surface instead of a ragged mix.
`GWS_WATER_DEBUG=1..4` shows the grid: current, shore distance, depth, which
body.

**Large maps** (0.9.76). The grid has 512 points a side over all terrains together: one
every 2 m over 1 km, but one every 32 m over 16 km. Shores, foam, wet ground and the
places where rivers run in were blurred there, and a pond could fall between two points and
have no water. So a second grid of 512 x 512 m with a point every metre lies round the
camera and follows it. It is built in the background; until the next one is done, the last one
stays. Farther away, and along its edge more and more, the coarse grid counts. A lake's
current always comes from the coarse one, because it depends on the whole lake. Play finds the
shore from the lakes' shapes and the ground itself, however large the map. A map of up to 512 m
has no fine grid; its one grid is as fine.

**Shores, ripples and wet ground** (0.9.29). The look reads the water field
in metres, so it is the same from any view:
- *Foam* lies in a band where the water is shallow and near the shore, and on
  lakes and the sea lines of foam wash in toward it, stronger with more swell.
  The very edge fades out over its first centimetres of depth.
- *Swell* shrinks where the water is shallower than half its wave length and
  goes flat at the waterline.
- *Ripples* calm down near a shore. Each lake has its own wind direction,
  some patches of the surface are calmer than others and drift downwind, and
  the waves are spread over two directions so they no longer line up into
  corduroy. Ripples too fine for a pixel fade out instead of shimmering into
  bands. The ripples' size (*Wave scale*) no longer stretches the pattern:
  where a river's look met a lake that stretching drew rings, now gone. Seen
  low, the sky reflection averages the ripples instead of tracing bright arcs
  across the horizon.
- *Wet shore*: the ground just above a waterline is darker and catches a
  little sun, in a band that laps slowly up and down (flat ground only, not
  walls or trunks).

`GWS_WATER_DEBUG` also has 5 (the ripples' tilt), 6 (depth along the view),
7 (only what is seen through the water), 8 (only the reflection), 9 (the
swell alone), 10 (the ripples alone) and 13 (under the water: where the
sun reaches, white, and where it is shaded, red).

Test switches: `GWS_WATER_LOG=1` logs what each river joined and how long the
water field took (when something has changed), and in play the
level and current found along each river; `GWS_CAUSTICS=0..3` sets the
caustics quality for one run, `GWS_CAUSTICS_DEBUG=1|2` shows what the caustics
pass lights alone, and `GWS_CAUSTICS_SKIP=<step>` leaves out one of its steps
(`casters`, `receivers`, ...). `GWS_WATER_FFT=0` turns the ocean waves off, and
`GWS_WATER_GRID_LAKES=0|1` draws no lake or every lake on the big-water grid.
`GWS_WATER_NO_CULL=1` draws water that is behind something as well, and
`GWS_WATER_NO_FINE=1` leaves out the fine grid round the camera.
`GWS_TEST_WATER_STAMP=1` collects all water in every frame and says so in the
log when something has changed that would have been missed.

**Moving a river** (0.9.22). Select a river: its path shows in the viewport
with round handles every 12 m or so. Drag a handle to move the river there --
the path around it follows with a soft falloff. On release the moved points'
level follows the ground (never rising downstream), and with *Cut the bed
where it moves* on, a bed is cut along where it now runs (`carve_path` in
`terrain_hydrology.h`; it only lowers the ground). One undo step puts back the
path and the ground. *Width at handle* widens or narrows the river around the
chosen handle. *Depth at handle* (0.9.76) digs the bed deeper there or fills it,
less and less along the river, and leaves the banks. A river that is moved keeps
the depth of each of its points.

**Joining and editing rivers** (0.9.30):
- An end placed within 3 m of a lake, the sea or another river joins it. In
  Draw river that is the first point and, on Finish, the last one (a point
  in between stays where it was clicked); a dragged end handle joins the
  same way. A ring and "joins Lake 2" show where it goes in. The end goes a
  little way into that water, and the river meets it at its level: an end
  under it is raised to it, a start over it comes down to it
  (`snap_to_water`, `match_river_ends`, `settle_river_levels` in
  `water_shape.h`). Hold Ctrl to place an end exactly as clicked. Which way
  the water runs counts an end in water at that water's level, so an outlet
  drawn from a deep lake down to a valley no longer turns round. Cutting
  the bed leaves other rivers' channels alone, so a tributary does not dig a
  pit in the river it joins.
- **Shift+click** the ground with a river selected: it goes on to there from
  its nearer end (into water near the click, as above).
- In the Inspector, each of these is one undo step:
  - **Flip direction** (on a slope the turned river stands level at its
    lowest point; water never runs uphill);
  - **Split at handle** (two rivers under the same parent, cut at the chosen
    handle);
  - **Merge with ...** (offered when this river ends where another starts,
    or the other way round).
- Any lake made since 0.9.30 remembers where it was filled from (`WATER_SEED`
  in the scene). Its **Level** in the Inspector re-fills the hollow to the
  new level. Older lakes take their deepest water as that spot the first
  time.
- **Look like...** offers Stream, Muddy river, Swamp, Alpine lake and
  Tropical sea (colours, waves, clarity; a lake keeps its own wave speed).
  **Match what it joins** gives a river the colours and clarity of the
  water its end is in, the sea included, and keeps its own flow.

**Seeing the water, and Settle water** (0.9.30). The Water tool's third row:
- **Flow**: arrows along the current, about 30 px apart wherever the view
  looks; longer and warmer where it runs faster, a dot where the water is
  still. They read the water map the renderer builds (`WaterField`), so they
  show what the surface and Play use.
- **Depth**: the water coloured by its depth, light where shallow, dark where
  deep, with a line every metre and a bolder one every 5 m (water view 11).
- **Joins**: a ring at each river end, with where it comes from and runs
  into ("River 3: from Lake 2", "River 3: into the sea"; grey "starts here"
  / "ends here" where it joins nothing).
- **Settle water** lets the water run for a while over the ground as it is
  (a shallow-water "pipe model", `water_settle.h`), in the background with a
  progress count and **Stop**. Where it ends, the current it settled on is
  kept: round a rock standing out of a river, through where rivers meet.
  River ends that join nothing are held at their level (a spring, a sink);
  the sea and lakes no river runs into keep their level and their own
  current. Speeds are scaled so the rivers run as fast on average as drawn.
  It is baked into the terrains (`<scene>.terrain_0.flow` next to the scene,
  512 x 512 each) and used where there is water -- by the surface and by
  Play. One undo step; **Clear settled** goes back to the drawn current.
  After a change to the water or the ground it runs again by itself, two
  seconds after the last one, as long as **Keep settled** is on (0.9.76; it
  was a click of its own before). That makes no undo step: undoing the change
  runs it once more. Until then, where a river now runs against what was
  settled -- flipped, say -- its drawn current is used. So it is in a brook
  that is not two cells of the grid wide (4 m on a map of 1 km). MyGame's River 3 settles in about 10 ms.

**Bed shape** (next to Width and Bed in the Water tool, and in a river's
Inspector): the shape the bed is cut across the river, wherever it is cut --
drawing it, dragging its handles, extending it. *Round* (the default, deepest
in the middle), *V* (a narrow mountain stream), *Flat* (a wide or braided
river: a flat floor and steep sides), *Meander* (a lowland river: a deep pool
at the outside of each bend and a shallow bar on the inside; straight runs as
Round). Saved per river as `WATER_BED=0..3`. Changing it in the Inspector
does not re-cut what is already there; it is used for the next cut.

### Water

| | |
|---|---|
| Physical | in Play, dynamic things float and the player swims in it -- in a river, anywhere within its width at the level there |
| Size | a lake or pond: the rectangle (a river has its path instead); with a shape, only its water cells of it |
| Deep / Shallow colour | what thick water and thin water look like |
| Wave height, speed, scale | swell; for a river, speed is how fast it flows |
| Clarity | metres of water before it takes the deep colour: thin water is clear and shows its bed |
| Reflectivity | how much of the sky it reflects (more at a glancing angle) |

**How it looks** (0.9.22). The lit scene is copied just before the water is
drawn, and the water is made from it: what lies under the surface is seen
through it, bent by the waves (refraction), and dimmed per colour by the
thickness of water the light crosses -- red goes first, so deep water turns
blue-green and thin water shows its bed (*Clarity* is the metres before the
deep colour takes over). The banks, trees and hills around it are reflected
(screen-space reflection, the sky where the reflected ray leaves the screen),
more at a glancing angle (*Reflectivity*); backlit crests let the sun through.
Ripples are directional waves drifting along the flow (a slow drift on still
water), calmer in the distance; foam where water meets the bank. The pass costs
about 0.3 ms at 1080p. A scene saves a river's path as `WATER_PATH=x,z,level,half width;...` and
a lake's shape as `WATER_MASK=nx,nz,runs...` -- `nx` x `nz` cells over its
rectangle, row by row, as run lengths starting with dry (dry, water, dry, ...).

**Big water** (0.9.31). Open water -- a terrain's sea, a lake drawn as a
rectangle -- is drawn as a grid that is fine near the camera and coarser far
off, sliding smoothly from one step to the next (no cracks, no popping), and
only where it is wet. The terrain's **Sea to the horizon** option (Water
section) carries its sea on past the terrain's edge to the horizon (40 km;
the water has its own far plane). The sea and lakes 150 m or more across
get ocean waves: a wind-sea spectrum (JONSWAP) worked out on the GPU every
frame (an FFT, three patches of 250, 37 and 5.3 m), with sharper crests;
*Wave height* scales them and *Wave scale* stretches them (14 m: as they
come); *Wave speed* runs them faster or slower (the biggest such water's
sets it for all). Smaller water keeps its three swells. Lakes that big
are drawn on the same grid, clipped to their shore. In Play things float
and swim on the waves as drawn, and the sea to the horizon goes on past
the terrain.

**Under the water** (0.9.31). With the camera in a lake, river or the sea,
everything is seen through that water: dimmed and tinted by it (red goes
first) and lit with its own colour from above, by its *Clarity*. Looking up,
the sky and what stands above show only through a circle straight overhead
(Snell's window); past it the surface mirrors the water below. Where the
camera is half in, the waterline runs across the view with the waves.
Sunlight comes down in slanting shafts, moving with the surface; what stands
between them and the sun (a bank, a rock, a pier) shades them -- plain in
deep water and the sea, faint in a shallow pond, where the shafts are short.
The clouds, the air's light shafts and its fog stop at the waterline: where
the camera is half in, they show above the line and not below it (glass,
smoke and other see-through things just under the surface still take the
air's fog).

**Dry Volume** (Create > Dry Volume, or Add Component on any object): a box
or an ellipsoid that water stays out of -- a boat's hull, a cave under a
lake, a diving bell. The surface is not drawn inside it, it throws no
caustic there, and in Play there is no water inside it (no swimming or
floating). Parent it to a boat and it moves with it. *Size* is the box's
extent, or the ellipsoid's diameters, before the object's scale. The 8
nearest the camera are drawn. Saved as `DRY_VOLUME=shape,x,y,z`.

**In Play** water answers what touches it: a round, a beam or something thrown
that goes into it throws up a **splash** (`<gun>_splash`, else the built-in
`splash`; `splash_big` for a blast) and sends **rings** spreading across the
surface -- as does anyone wading or swimming through it (the player, NPC
agents), and a jump into it. Swimming and splashes see a lake's shape: no
water in a dry hollow inside its rectangle.

**Caustics** (0.9.3): in sunlight the waves focus the light onto the bed in
moving lines, absorbed on the way down by the water's colour, and reflect it up
onto what is above and beside it -- a bridge's underside, a wall at the bank.
The shafts down through it carry the same lines. The caustics pass draws the
same waves the surface shows (`water_surface.glsl`, shared by `water.frag` and
`water_caustic.frag`), so the lines move with the ripples. See the lighting
document's *Light through things*; Post-Processing > Caustics sets the quality.

### Ground textures

A terrain has eight ground layers (four before 0.9.23); each tiles its texture `Tiling` times across it. Since
0.9.4 the repeat is broken up (Inspector > Terrain, **tiling variation**, 0..1,
default 1; scene key `TERRAIN_VARIATION`): each texture is looked up at one of
eight random shifts over the ground, two blended where a slow noise passes from
one to the next (Quilez's technique), the distance mixed with a look four times
coarser, and the brightness and warmth vary slowly over the ground. Seen from a
hill a meadow is no longer a grid of the same square. 0 is the plain tiling. It
costs a second texture fetch over about 40% of the ground, none on the rest.

### Getting around a big world (0.9.26)

The editor camera moves in metres and scales with distance, so the same
gesture works on a table and across a whole map:

| Input | Does |
|---|---|
| Scroll | moves a fifth of the way toward the ground under the cursor per notch (Shift: faster); out again the same way, so it never passes through the ground, nor out past four fifths of the view distance, so that the ground stays in the picture |
| Right drag | grabs the ground under the cursor and drags it (the point stays under the mouse) |
| Middle drag | looks around |
| Alt + middle drag | orbits round the point under the cursor |
| WASD / arrows, E or Space up, Q down | fly, in metres per second: the *Fly speed* (12 m/s by default, a number in the **Camera** menu) near the ground, up to 20 times that high up; Shift x4 |
| Right mouse + scroll | changes the fly speed (shown in the viewport) |
| F | flies to the selection (a terrain is framed whole) |
| 1, 2, 3 | handles that move, rotate or scale the selection, as with **Move**, **Rotate** and **Scale** in the menu bar; the same key again hides them. While a terrain tool is on, the keys are its own |

Keys work while the viewport has focus; Ctrl held leaves them alone (Ctrl+S,
Ctrl+D). Before, every move was a fixed few centimetres a frame. Test hook:
`GWS_TEST_NAV=<key>,<from>,<until>` holds a key (`W`, `F`, ... or `WHEEL+` /
`WHEEL-`) over those frames and logs where the camera ends up.

### How far it shows (0.9.52)

| What | How far | Where to set it |
|---|---|---|
| The editor's picture | 25 km to begin with, 100 m to 100 km. It belongs to you, not to the scene | **Camera > View distance** (`EDITOR_VIEW_DISTANCE` in the render settings) |
| The game's picture | the camera's **Far**: 10 km on a new camera. A scene from before keeps its own; one that names none keeps 1 km | Inspector > Camera |
| The ground's detail | as far as anything can be seen of it, then coarser and coarser, to the end of the map (0.9.54) | Post-Processing > Quality, **Detail distance** |
| Plants, rocks and trees | each layer's **Draw distance**: 70 to 300 m on a new layer, up to 2 km | Inspector > Terrain > Foliage |
| The sun's shadows | 60, 120 or 250 m at Low, Medium and High, up to 1 km | Post-Processing > Quality, **Shadow distance** |
| Fog | the scene's **Range**, 20 m to 20 km. What lies farther gets as much fog as at that distance | Inspector > Scene Environment > Atmosphere |
| Objects, where the scene puts away what is far | 240 m to begin with, back at two thirds of it | Inspector > Scene Environment > Large World ([World Streaming](SCENE-MANAGEMENT-SYSTEM.md#world-streaming)) |

A large number costs no precision ([The camera's depth](LIGHTING-SYSTEM.md#the-cameras-depth-0952)).
It costs what there is to draw out there. On a map of 16 km with 10,000 objects a frame takes
4.8 ms at 1 km and 5.1 ms at 25 km (RTX 3060, 1920x1032), and 100 km cost the same as 25.

### Shaping the ground in the viewport

With a terrain selected, a toolbar sits at the top left of the viewport (0.9.22):
**Select / Sculpt / Paint / Water / Foliage**, and **Biome** when the terrain has
biomes (0.9.53); then the brushes (or the layers when painting), and **Size**,
**Strength** and **Soft**. Keys while the mouse is over the viewport: `[` `]` size
and `-` `=` strength of the tool in use, `1`–`0` brush (`1`–`8` layer when
painting), Shift smooths, Ctrl does the opposite (raise/lower, dig/fill), Esc goes
back to Select. The brush shows as an outer ring on the ground and an inner ring
where the softness starts; lowering shows orange.

The mouse has one tool at a time (0.9.53; two brushes could be on at once before).
With one in hand a click is for the ground: it selects nothing and moves nothing.
While something else than a terrain is selected, clicks select as always, and the
tool is back with the terrain.

Every stroke is one undo step, and so is each button that changes the whole terrain:
Flatten, Generate hills, Erode, Import, Apply layer rules, Clear Painting, Clear all
and Fill all (0.9.53; painting textures, Flatten and Clear Painting had none before).
A step keeps only the part of the map that has changed. Ctrl+Z while the button is
still held takes back what the stroke has done so far.

**Resolution** and **Size** in the Inspector keep the ground (0.9.54; before, both made it
flat). Another resolution puts more or fewer cells on the same hills: with more there is
room for finer detail, with fewer what lies between them is lost. Another size stretches
the ground, its paint and its plants; the heights stay, and so do the places of stamps,
roads and water. Ctrl+Z brings the old ground back exactly.

A terrain has up to 4,096 cells a side (since v0.9.55; 2,048 before): 4 m each on 16 km. A
scene or a prefab with more than 2,048 is not opened by an editor before v0.9.55, which
would cut the ground off and then save it that way.

Saving writes the ground only when it has changed: large files that would come out as they
are on the disk are left alone. Undo keeps the parts of a stroke, and beyond 1 GB for all
steps together the oldest ones go.

The files beside the scene may have another size than the terrain: somebody has changed
`TERRAIN_RES` in the scene, or made the heights with a program. The heights, the holes and
the paint are then fitted to the terrain, and the log says so. The heights are 32-bit
numbers row by row, `(cells + 1)` a side. A file whose length is no square is used as far
as it goes, and the rest is flat.

Holding the mouse keeps the brush working (0.9.25; before, the toolbar counted
as "under the mouse" while the viewport was held, and every brush stopped after
one frame).

**Foliage** (0.9.25). The row shows the layer the brush grows. A terrain without
foliage gets a **+ Add foliage to this terrain** button, which adds a bare layer
the brush paints in. The foliage brush has its own size (20 m to start; trees are
metres apart, so a sculpting-sized brush grew none), and the hint says about how
many grow under it.

**Biome** (0.9.53). The row shows the biome the brush paints. Dragging says that it is
here whatever its rules say, Shift+drag takes that back.

**Water** (0.9.25) has three modes:
- **Draw river**: click points on the ground. A double-click, Enter or
  **Finish** lets the water in along them, running from the higher end; the
  bed is cut when **Cut the bed** is on. Backspace drops the last point, Esc
  the whole line. The result is the usual river with draggable path points.
  An end near water joins it (see *Joining and editing rivers* above).
- **Lake**: click inside a hollow. It fills up to where the hollow would spill
  (**Up to the rim**), or to a set **Depth** above the spot. Afterwards the
  **Depth** number raises or lowers that lake, as one undo step.
- **Follow downhill**: the old way, where the water finds its own path from
  the spot clicked.

**Slope** and **Lines** (0.9.23, next to the numbers while sculpting or
painting) draw over the ground: Slope colours it by steepness (green flat,
yellow, fully red from 35 degrees), Lines draws lines of equal height every 2 m,
bolder every 10 m. They are editor-only (`TerrainMaterialUniforms::overlay`,
off in a game) and cost nothing when off.

**Eight layers** (0.9.23). Painting offers Layer 1–8. Layers 5–8 are kept in a
second map, saved next to the scene (`<scene>.terrain_0.splat2`) and
written only when one of them is painted, so older scenes are unchanged and an
older engine opening a newer scene simply shows layers 1–4. The shader skips
any layer with no weight at a pixel, so a terrain using four layers costs what
it did. Ray-traced reflections and GI see terrain through one plain proxy
material, not its layers, so they are unaffected.

### Stamps and splines

**Stamps and splines** (0.9.24, in the terrain's Inspector) shape the ground
without baking into it: hills, mountains, craters, plateaus and flat pads, and
roads and ridges drawn through points. Each can be moved, resized, turned or
deleted at any time, and the ground it leaves behind is what was there, plus
anything sculpted since. A stamp or spline can also paint a texture layer (a
road its gravel). With a terrain selected and no tool in hand, their outlines show
in the viewport: drag a centre square or a road point, Ctrl+click to add a point to
the chosen road, Alt+click to remove one. **Bake into the ground** keeps the ground
as it is and forgets them. They are saved in the scene with the ground beneath them
(`<scene>.terrain_0.stack`), so a reload changes nothing.

Each change is one undo step, a drag from its beginning to its end (0.9.53). When the
terrain gets another size or resolution, they stand on the new ground.

## `gws world`

The same build without the editor, written as a scene:

```
gws world --save world/world.scene --preset "Rolling hills" --size 1024 --rivers 4 --seed 7
```

The heightmap, splat map and foliage masks are written beside the scene. A
bigger `--size` keeps the preset's cell size (2 m for Rolling hills) unless
`--resolution` is given; `--height` the tallest hills, `--materials <dir>` writes
ground materials there (default: none). Each run with the same options builds
the same world.

The code: `engine/scene/include/world_preset.h` (the build),
`terrain_hydrology.h` (`trace_water`, `carve_river`, `river_paths`),
`water_component.h`; the water pass `engine/renderer/gpu/vulkan/vulkan_water_pass.*`
(`tools/water*.vert`, `water.frag`); `tools/worldgen` (driven by `gws world`).
Checked by `tools/terrainbrush_check` and `tools/sceneio_check`.

## How it is stored and drawn

For anyone changing the code.

**The ground** (0.9.54) is drawn in pieces of 64 x 64 quads. Near the camera a quad is
one cell of the terrain, further away 2, then 4, up to 64, so the number of pieces
depends on what there is to see and hardly on the size of the terrain.

- `terrain_tree.h` chooses. A piece may be used from where the ground is half a pixel off it
  at most (a picture 1,440 high, 45 degrees from top to bottom); a quad of more than 8 cells is
  16 pixels wide at most, because the light goes from corner to corner. *Detail distance* moves
  all of this in or out. All terrains together have 1,024 pieces at most
  (`TerrainMeshes::kMost`); where that is too few, everything gets coarser a little sooner.
- `terrain_pieces.h` keeps what has been made. It goes over to new pieces only where all of
  them are there, so the ground never has a gap. What a brush has touched is made again in the
  same frame; the rest comes 8 to 64 pieces a frame, more than 8 only if they fit into 6 ms, the nearest first.
  A terrain that has just come begins with 32 pieces at most, fine only around the camera, and doubles
  its reach whenever all that is wanted is there (`TerrainArrival`).
- `terrain_piece_mesh.h` makes the triangles. Between pieces of two sizes a skirt closes the
  gap. It hangs only as far down as the gap needs (centimetres on even ground), because it is
  a wall to a tunnel below. A quad is a hole where at least half of its cells are.
- `terrain_meshes.h` (editor) puts them on the graphics card, about 0.8 MB each with ray
  tracing. The copies go along with the frame's own commands, so nothing waits for them.

`GWS_LOAD_AT_ONCE=1` makes all pieces of a new terrain in its first picture, to compare.
`GWS_TERRAIN_FULL=1`, also in the window with the debug switches, draws every piece at its
finest, to compare. Checked by `tools/terraintree_check` and, on a real graphics card,
`tools/terraingpu_check`.

**The water field** (`water_map.h`, `WaterField`) is one top-down grid of 512 x
512 texels over all the terrains together. Each texel holds which body is there,
its level, its current, whether it is a river, its depth and the signed distance
to the shore. The surface shader, the caustics, the shafts under water, the
editor's overlays and Play all read this one grid, so they agree. The
ground's heights are read at once, by all cores (a brush may change them in the next
frame); the rest, 100 ms and more, is worked out beside the picture, which has the field
from before until then. While something is being edited it is not built more often than
every tenth frame. One grid for everything means a texel
grows with the world: past a few kilometres it needs a tile per terrain.

**The big-water grid** (`water_lod.h`) is a quadtree of nodes of 32 x 32 quads,
0.5 m a quad at the finest of 10 levels, doubling with distance. A level starts
sliding onto the next at 70 % of its range, which is why there is no crack and
no pop. Dry and off-screen nodes are skipped. Lakes under 150 m keep a mesh of
their own, cut to the shore.

**Ocean waves** (`water_fft.h`, `VulkanWaterWaves`) are a JONSWAP spectrum with a
cos² spread for a wind of 10 m/s over 100 km of open water, worked out as three
patches of 256 x 256 (250, 37 and 5.3 m). The sizes are not multiples of each
other, so no repeat shows. The finer patches fade out with distance. Play reads
the same waves back from the GPU (`surface_offset`), and they are copied only
while Play runs.

**Settle water** (`water_settle.h`) simulates 120 seconds with a pipe model on
the terrain's grid. Where a river has been turned round since, the settled
current is dropped and the drawn one is used.

**Under water** (`tools/water_under.frag`) runs after the clouds and the fog. The
light left after a distance is the exponential of the absorption (1.6, 0.85, 0.55
for red, green and blue) divided by the water's *Clarity*.
The view is under water only inside the water: not in the ground below its bed
(`VulkanWaterPass::eye_in`), and from in there no surface is drawn either. In Play a
place more than 1.5 m below the bed has no water (a tunnel under a lake).
Sun and sky reach a place dimmed by the water above it (`tools/caustics.glsl`).
Caustics end at six times the *Clarity* and at 38 m at the most
(`VulkanWaterPass::caustic_depth`); with the eye that much further down they are not
computed at all, and the surface is not drawn once nothing of it could be seen.

**Stamps and splines** (`terrain_stamps.h`) keep one copy of the ground, `base`,
which is the ground without them, and remember which shapes were last worked in. A
rebuild works those into `base` once more. What the heights differ from that was
sculpted since and is added to `base`; then the shapes that there are now go on.
This happens only in squares of 64 x 64 points where it can come out differently:
where a brush has been, and where a shape stands or stood that is not the same any
more (of a road only the segments at the points that moved). Each square looks only
at the segments of a road that are nearest to some place in it, and the squares are
spread over all cores. So moving a stamp takes as long as the stamp is large, not
the terrain. The first change after a scene was opened is the exception: what was
sculpted before it was saved is found by looking at all of the ground.

Whatever writes heights or paint has to say where (`MarkDirtyRect`,
`MarkSplatRect`). What it leaves out is lost when a shape there changes. Another
number of cells or size is `refit_terrain()`: the shapes come off, the ground is
fitted, and they go on again. The scene holds them as `TERRAIN_STAMP=`,
`TERRAIN_SPLINE=` and `TERRAIN_STACK=`, the file with `base`.

One thing is not kept: when a stamp or a road is moved, what was sculpted on top of
it moves into `base`, and undoing the move does not bring back exactly that ground
where the shape flattens it.

**The eight ground layers** are one byte of weight each per texel, in two RGBA8
maps, and a texel's weights sum to one. `gbuffer_terrain.frag` skips a layer
under 0.001. `TerrainMaterialUniforms` is 320 bytes and `static_assert`ed; binding
14 is the second map, and 15 to 26 the textures of layers 5 to 8.
