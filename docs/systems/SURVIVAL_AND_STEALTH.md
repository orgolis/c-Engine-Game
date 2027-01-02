# Survival and stealth

Hunger, darkness and fear, and guards who notice somebody bit by bit. All of it is made of components:
**Add Component > Gameplay**. None needs a script; they report what happens as gameplay events, which
logic graphs, quests, menus and cutscenes can wait for.

## Hunger, thirst, cold

**Needs** is a list. Each line names an attribute of the object (Attributes component), how much of it goes per second, and
from which value on it is critical:

| Attribute | Per second | Critical |
|---|---|---|
| `Hunger` | 0.1 | 15 |
| `Thirst` | 0.2 | 15 |

When one falls to its critical value, the event `need.critical` comes once, with the
name of the attribute. It comes again only after the value was higher in between. What follows
is up to you, for example: a logic graph that gives the status "starving"
([STATUSES_AND_PERKS.md](STATUSES_AND_PERKS.md)), which takes health.

Food is an item with a line `on_use Hunger 40`: using it gives 40 back. In a menu, a bar with
`bind=player.Hunger` shows it ([GAME_UI.md](GAME_UI.md)).

## Darkness and fear

**Sanity** (its value, the highest, how much goes in the dark and comes back in the light, per second):

- within the radius of a **Light Source** it comes back; so does a **Flashlight** that is on;
- in the dark it goes;
- near a **Fear Source** it goes at that one's rate, light or not. Several add up.

At a fifth of the highest value, the event `sanity.low` comes.

These are their own components and not the lamps of the scene: put a **Light Source** on each lamp, fire or
window that is to count, with the radius in which one feels safe. That way a faint decorative lamp need not be a shelter.

The **Flashlight** has a battery: how much it holds and what it uses per second. Empty, it goes out and stays off.
`engine.toggle_flashlight(e)` switches it (**Toggle Flashlight** in a logic graph).

## Guards who notice you

An enemy with an **NPC Agent** has eyes and ears of its own and does all that by itself
([CREATURES_AI.md](CREATURES_AI.md), [BEHAVIORS.md](BEHAVIORS.md)). The components here are for everything
else that is to watch: a camera on a wall, a turret, a guard you move with a script or a cutscene.

On the one who watches:

- **Vision Cone**: how wide (degrees) and how far (metres) it sees, along its forward direction.
- **Awareness**: a meter from 0 to 100 %. It rises while somebody is in the cone, faster the nearer they are, and falls otherwise.
  Both speeds can be set. From 30 % on it is *suspicious*, at 100 % *alert*.
- **Hearing** (optional): a shot within this radius, and within 25 m, raises the meter at once.

On the one who can be seen: **Stealth**. Its **detectability** is 1 for somebody who walks upright, 0.5 for one who is
noticed half as fast, 0 for one who is invisible. Without this component nobody is seen.

The events, with the guard as the one who did it and the one who was seen as the target:

| Event | |
|---|---|
| `stealth.suspicious` | the meter passed 30 % |
| `stealth.alert` | it is full |
| `stealth.lost` | it fell below 30 % again |
| `stealth.noise` | it heard a shot |

The cone goes through walls: it asks for the angle and the distance only. Where walls count, use an NPC Agent,
or ask with a ray in your graph before the alarm goes off.

To make crouching count, set the value from a script:

```python
def on_update(e, dt):
    engine.set_property(e, "Stealth.detectability", 0.4 if engine.key_down(engine.KEY_LCTRL) else 1.0)
```

These can be read and set the same way: `Vision Cone.fov_deg`, `Vision Cone.range`, `Awareness.level` (0 to 1), `Hearing.radius`,
`Sanity.value`, `Flashlight.on`, `Flashlight.battery`, `Light Source.radius`, `Fear Source.radius` and `Fear Source.drain`.

**View > Show** draws the cones in the viewport, in the colour of how alert each one is.
