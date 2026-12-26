# Doors, lifts and levers

The gameplay component **Mover** is all that a door, a lift, a lever or a moving platform needs. No
script, no graph. (Inspector > *+ Add Gameplay Component*; a search for "door" or "lift" finds it.)

An object with a Mover has two places. Where it stands in the scene is **closed**. **moves** and
**turns** say how it gets from there to **open**, along and about its own axes.

*Make it a...* fills in the settings of a swinging door, a sliding door, an automatic door, a lift, a
lever or a platform. From there you change what is different.

| Setting | What it does |
|---|---|
| moves (m), turns (deg) | the way from closed to open |
| hinge | what it turns about, in the measure of its model: -0.5 on X is the left edge of a cube, 0 is right for a door model whose origin lies at its hinges |
| takes (s) | how long the way is; it starts and ends softly |
| set off by | the use key, someone near, someone on it, only an event, or nothing: always moving |
| reach (m) | how near somebody has to be |
| goes back after (s) | how long it stays open; 0: until it is set off again. A lift counts from when it is empty |
| also set off by event | the name of any gameplay event |
| says when open, says when closed | the event it sends when it is there |
| open at the start | it stands open when Play begins |

## A lever that opens a gate

1. The lever: *Make it a... > Lever*. When it is pulled it says `lever`.
2. The gate: *Make it a... > Sliding door*, **set off by** *only an event*, **also set off by event**
   `lever`.

The gate goes the other way with every `lever` it hears, so pushing the lever back shuts it. Two
levers with the same event work the same gate. For two gates, give their levers different names.

A Trigger Volume sends events as well (`trigger.enter`), and so does a script with `emit_event`.
What a Mover says reaches scripts, graphs and quests like any other event.

## Riding on it

Everything solid on a Mover goes along: the player, crates, other objects that hang under it. Feet
stay where they are on it. What stands in its way is pushed.

- It needs a **Collider** to be solid, like any other object.
- The object under **set off by: someone on it** is the one with the collider.
- Closing doors do not stop for somebody. Give a door that could shut on a player *someone near*.
- Paths for NPCs are made when Play begins, from what is closed then.

An object that a script moves with `set_position` or `set_rotation_euler` takes its body along in
the same way.

## In scripts

`Mover.open` is a property: `set_property(door, "Mover.open", True)` in Python, or the Set Property
node, opens it. An `Interactable` of its own gives a Mover another prompt or event, and
`Interactable.enabled` locks it.

A saved game keeps how far each one is. In an online game they move on the host.

## For whoever works on it

The rule is `engine/core/ecs/gameplay_movers.h`, without a scene. `editor/src/play_movers.cpp` asks
who is near and moves the objects; `ScenePlaybackManager::CarryObject` takes their bodies along;
`PhysicsWorld::update_character` lets a character ride. `gameplay_check`, `physics_check` [19] and
`tests/play/scenarios/level.scenario` hold it.
