# Joints

A **Joint** holds two objects together while the physics moves them: a door that swings, a
drawer, a lamp on a chain, a bridge that breaks.

**Inspector > Gameplay Components > Joint** on an object whose **Collider** is dynamic. Drag the
other object from the Hierarchy to **joined to**; leave it empty for the world, where it stands.

| Joint | What it lets the object do |
|---|---|
| fixed | nothing. The two are as one until it breaks |
| hinge | turn about an axis: doors, wheels, flaps |
| slider | go along an axis: drawers, pistons, gates |
| spring | keep two points so far apart, stiff or soft. 0 swings a second is a rod |
| ball | hang on a point and turn any way: chains, lamps |

- **point**: where on the object, in its own measure. 0.5, 0, 0 is the middle of a cube's side,
  whatever its size. **View > Show > Colliders** draws the point, the axis and how far it goes.
- **limits**: how far, from the way it stands at the start.
- **motor**: how strong, and how fast. A strong motor at speed 0 holds it still.
- **breaks at**: the pull in newton it bears. 100 kg at rest pull with 981 N, and far more when
  they fall on it. Then the event `joint.break` goes to graphs and scripts: its target is the
  object, its instigator the other one, its value the pull.
- Two that are joined do not collide with each other, unless **the two collide** is on.

## Examples

- **A door that is pushed open**: a hinge at point -0.5, 0, 0 about its Y, limits -100 to 100,
  a little friction so it does not swing for ever.
- **A bridge that breaks**: planks in a row, each with a hinge to the one before at point
  -0.5, 0, 0 about the axis across the bridge; the first and the last one joined to the world.
  Give each a value for *breaks at*.
- **A wheel that a switch starts**: a hinge with a motor; the graph sets `motor_speed` of the
  Joint with **Set Property**.

## Good to know

- The player and enemies push what hangs on a joint, as they push any dynamic object.
- In a copy and in a prefab the object of that name beside it is meant, not the one it was copied from.
- In an online game the host moves them.
- A saved game keeps how far a door stands open, and what is broken.
- For a door that opens by a button, without physics, use a **Mover** ([Doors, lifts and levers](DOORS_AND_LIFTS.md)).
