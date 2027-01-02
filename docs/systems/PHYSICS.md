# Physics: what falls, pushes and is hit

What an object bumps into and how it moves comes from its **Collider**
([its settings](MODELS_AND_COLLIDERS.md#colliders)). With **Dynamic** switched on it falls,
rolls and gets pushed; without, it stands. Nothing else has to be switched on.

## Which collider

- A box, sphere or capsule for everything that moves. **Mesh** for houses, rocks and ground.
- One crate that is to fall: Box, Dynamic, its mass in kilograms.
- Something one walks through and that is to notice it: a **Trigger Volume** and a collider with
  **Trigger**, or the Trigger Volume alone.
- The player and the enemies have their own shape and need none of this to walk
  ([MOVEMENT.md](MOVEMENT.md)).

An object that hangs on another (a child in the Hierarchy) has its own collider. To join
two that move, use a joint: hinge, rope, spring, slider ([JOINTS.md](JOINTS.md)).

Doors, lifts and platforms are not Dynamic: a **Mover** moves them, and they take along who
stands on them ([DOORS_AND_LIFTS.md](DOORS_AND_LIFTS.md)).

## Pushing from a script

| Python | |
|---|---|
| `add_impulse(e, x, y, z)` | one push. A crate of 10 kg with an impulse of 50 moves off at 5 m/s. |
| `set_velocity(e, x, y, z)` | from now on this fast, in metres per second |
| `explode(x, y, z, radius, damage, force, effect)` | pushes everything round a place away, and hurts it |
| `spawn_cube`, `spawn_sphere` with `dynamic` | a new thing that falls |

All of these are nodes in a logic graph too. They act while the game runs, on objects with a Dynamic collider.
Setting the **position** of such an object puts it there, even into a wall: for moving, push.

```python
# A mine cart gets a kick once per second.
import engine

_wait = 0.0

def on_update(e, dt):
    global _wait
    _wait -= dt
    if _wait <= 0.0:
        _wait = 1.0
        x, y, z = engine.get_forward(e)
        engine.add_impulse(e, x * 30.0, 0.0, z * 30.0)
```

## When two things touch

`engine.watch_contacts(e)` (**Watch Contacts** in a logic graph) says: this object is to report what it
touches. From then on there are the gameplay events `contact.begin` and `contact.end`, with the other
object and how hard it was in metres per second. In a logic graph the events
**On Contact** and **On Contact End** switch it on by themselves. So a vase breaks when it is hit at 4 m/s and not when it is put
down.

## What is in the way

```python
hit = engine.raycast(x, y, z, 0.0, -1.0, 0.0, 20.0)      # from there, straight down, 20 m
```

It finds the nearest solid thing: the ground, houses, crates. Triggers are not solid. In **View > Show > Colliders** you
see what the ray sees.

## If something goes wrong

- **It falls through the ground.** The ground has no collider. The message after Play says which objects have none
  although they should.
- **It does not move.** Its collider is not Dynamic, or the game does not run.
- **It shakes or jumps away at the start.** It stands inside something else. Lift it a little.
- **A fast, small thing goes through a thin wall.** Make the wall thicker, or use a ray: the weapons do so as well.
- **Many things make it slow.** What lies still costs almost nothing; what moves does. View > Profiler shows `physics`.
