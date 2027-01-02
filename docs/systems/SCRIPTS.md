# Writing a script

A script gives an object behaviour of its own. There are four kinds, and a game can mix
them:

| File | | Good for |
|---|---|---|
| `.lgraph` | nodes and wires, no writing: [LOGIC_GRAPH.md](LOGIC_GRAPH.md) | doors, missions, whatever reacts to events |
| `.py` | Python | most things; nothing to install, changes work at once |
| `.cpp` | C++ | much arithmetic every frame |
| `.cs` | C# | if that is the language you know |

All four call the same functions of the engine. If you do not know which to take, take
Python for what runs all the time and a logic graph for what happens once.

## The first one

A plate that heals the player who stands on it.

1. In the Asset Browser, right-click in `assets/scripts` and choose **New > Python (.py)**.
   Call it `heal_plate.py`.
2. Write this into it (a double-click opens it in your editor for text):

   ```python
   import engine

   reach = 2.0
   per_second = 20.0

   _player = 0

   def on_start(e):
       global _player
       _player = engine.find("Player")

   def on_update(e, dt):
       near = _player != 0 and engine.distance(e, _player) < reach
       if near:
           engine.adjust_attribute(_player, "Health", per_second * dt)
       engine.set_emissive(e, 0.2, 1.0, 0.4, 3.0 if near else 0.5)
   ```

3. Select the object that is to be the plate, **Add Component > Script**, and choose the file.
4. Press Play.

`on_start(e)` runs once when the game starts (or the object comes into it), `on_update(e, dt)` every frame. `e` is the
number of the object the script is on; `dt` are the seconds since the last frame. Multiply by
`dt` whatever goes on over time, so that it is as fast on every computer.

Each object has its own copy of the script's variables. Two plates do not get in each other's way.

## Values in the Inspector

Every variable at the top of a Python script that is a number, a text or `True`/`False` stands in
the Inspector below **Parameters**, `reach` and `per_second` here. Each object can have another
value. A name that begins with `_` is not shown.

In C++ and C#, and to give a field a better name, write a comment:

```cpp
// @param speed float 90.0 Spin speed (deg/s)
```

The kinds are `float`, `int`, `bool` and `string`. Read it with
`get_param_float(e, "speed", 90.0)`; in Python the variable of that name has the value already.

## While you play

Save the file while the game runs, and the script is loaded again: no Stop, no restart. Its variables start
again, and `on_start` runs again.

When something is wrong, the script stops, the rest of the game goes on, and the message with its
line stands in the **Console** and below the script in the Inspector. `engine.log("...")` writes a line of
your own there.

## Other objects

An object is a number; `0` is none.

```python
door = engine.find("Door")                      # by its name
x, y, z = engine.get_position(door)
new = engine.spawn_prefab("prefabs/coin.prefab", x, y + 1.0, z, 0.0)
engine.destroy(door)
```

- **Any value of a component** is read and set by its name:
  `engine.get_property(e, "Light.Intensity")`, `engine.set_property(e, "Light.Intensity", 5.0)`. The names are those of the Inspector.
- **Life, stamina and the like** are attributes: `get_attribute`, `adjust_attribute`,
  `apply_damage(e, 10.0, "fire")` (which minds armour and resistances).
- **Something that happened** goes to others by name: `engine.emit_event("gate.opened")`. Logic graphs, menus, quests and cutscenes
  wait for it. A Python script asks each frame what happened since the last one:

  ```python
  for name, by, target, value, param in engine.events("ui.click"):
      if param == "start":
          engine.ui_hide("ui/menu.ui")
  ```

  `engine.events()` without a name gives all of them. For something that lasts, set a flag
  (`engine.set_flag("gate_open", 1)`) that others read with `engine.get_flag("gate_open")`.
- **Messages and menus:** `engine.show_message("Saved", 2.0)`, `engine.ui_show("ui/shop.ui")`,
  `engine.ui_set_text("ui/hud.ui", "coins", "12")`, `engine.set_game_paused(True)`.
- **What is in the way:** `engine.raycast(x, y, z, dx, dy, dz, 50.0)`.

Do not look for an object by name every frame: do it once in `on_start` and keep the number.

## Keys

`engine.key_down(engine.KEY_E)` is true as long as the key is held. To do something once per press,
remember what was before:

```python
_was = False

def on_update(e, dt):
    global _was
    down = engine.key_down(engine.KEY_E)
    if down and not _was:
        engine.log("pressed")
    _was = down
```

For keys that players can change, ask for an action of `input.cfg` instead: `engine.action_down("interact")`
([GAME_UI.md](GAME_UI.md#controls-and-settings)).

## Saved games

A saved game keeps the objects and their components. What only your script knows, it says itself:

```python
def on_save(e):
    return str(coins)

def on_load(e, text):          # after on_start
    global coins
    coins = int(text)
```

Never keep the numbers of objects in it: they are others after loading.
C# scripts do not have these two yet.

## In C++

```cpp
#include "schizo_script.h"

static float angle = 0.0f;

SCHIZO_SCRIPT void on_start(const SchizoScriptApi* api, unsigned e) { angle = 0.0f; }

SCHIZO_SCRIPT void on_update(const SchizoScriptApi* api, unsigned e, float dt) {
    angle += 90.0f * dt;
    const float turn[3] = {0.0f, angle, 0.0f};
    api->set_rotation_euler(api->ctx, e, turn);
}
```

The editor builds it with `g++` (on the `PATH`, or named in `GWS_SCRIPT_CXX`) and loads it again when you save.
The header is the engine's own; the project needs no copy. **A C++ script that crashes takes the editor with it**:
save your scene first. On Linux it is the same, with the `g++` of your distribution.

## In C#

```csharp
using Schizo;

public static class Script {
    public static void OnStart(Api api, uint e) { api.Log("hello"); }
    public static void OnUpdate(Api api, uint e, float dt) { }
}
```

It needs the .NET SDK (`dotnet` on the `PATH`). C# knows the older functions only: objects, physics,
attributes, items, weapons, flags and events. For quests, factions, vehicles, menus and the rest take Python or C++.

## With others in the same game

Scripts run on the host. What they do to objects reaches the others by itself.
More: [ONLINE_PLAY.md](ONLINE_PLAY.md).

## All functions

- [SCRIPT_API.md](../reference/SCRIPT_API.md): every function, as C++ sees it. In Python the names are the
  same, without `ctx`, and results come back instead of through a pointer: `p = engine.get_position(e)`.
  A few have shorter names there: `find`, `destroy`, `get_rotation`, `set_rotation`, `get_param_str`, `spawn_cube`, `spawn_sphere`.
- Most pages about a part of the engine have a section on its functions: [GAME_UI.md](GAME_UI.md#scripts),
  [BUILDING.md](BUILDING.md), [DIALOGUE.md](DIALOGUE.md), [FACTIONS.md](FACTIONS.md), ...
- Scripts that add something to the **editor** are another kind: [EXTENSIONS.md](EXTENSIONS.md).
- Examples come with the engine in `assets/scripts/`: `spinner.py`, `launcher.py`, `shooter.py`, `orbiter.cpp`, `pulse.cs`.
