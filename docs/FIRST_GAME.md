# Your first game, in an hour

From an empty project to a small game that you can send to a friend: **Five Crystals**. You walk
through a walled yard at night, collect five glowing crystals, and a warden hunts you.

You need the engine and the Hub. You do not have to know how to program: the scripts are here
to copy. Save with **Ctrl+S** whenever you like; **Ctrl+Z** takes back anything you do in the editor.

## 1. A new project

1. In the Hub press **New Project**, name it `Five Crystals`, **Create**, then **Open**.
2. The editor shows a grey floor and a figure. Look around: hold the **right mouse button** in the
   view and fly with **W A S D**.
3. Press **F5**. You are in the game: W A S D, the mouse, Space. **Esc** gives the mouse back to
   the editor, **F5** ends it. Everything is as it was before you started.

The left side lists everything in the scene (**Scene Hierarchy**), the right side says everything about
what you have picked (**Inspector**), below are your files (**Asset Browser**).

## 2. A player who can be hurt

The figure of a new project can only walk.

1. Click **Player** in the Scene Hierarchy and press **Delete**.
2. **+ Add Entity > Player > Third person**. In the Inspector set its Position to `0`, `1`, `8`.

This one has health, stamina and a camera behind it, and comes back when it dies.

## 3. A yard

1. Click **Ground**. In the Inspector set its Scale to `40`, `1`, `40`: now it is 40 metres wide.
2. **+ Add Entity > Cube**. Name it `Wall`. Position `0`, `1.5`, `-20`, Scale `40`, `3`, `1`.
3. **Ctrl+D** makes a copy. Give it Position `0`, `1.5`, `20`.
4. Two more copies, for the sides: Position `-20`, `1.5`, `0` and `20`, `1.5`, `0`, both with
   Rotation `0`, `90`, `0`.
5. A few cubes in the yard to hide behind. Move them with the arrows in the view.
   **W**, **E** and **R** change between moving, turning and scaling.
6. Night: click **Sun** and set its Intensity to `0.03`. Then click an empty spot in the Scene
   Hierarchy, so that nothing is picked: the Inspector now shows the sky. Sky Intensity `0.02`.

F5: you can walk around in it, and the walls hold you.

## 4. A crystal

1. **+ Add Entity > Cube**, name it `Crystal`. Position `5`, `1`, `0`, Scale `0.4`, `0.9`, `0.4`,
   Rotation `0`, `0`, `20`.
2. In the Asset Browser **New > Script > Python (.py)**, name it `crystal.py`. A double-click opens it in your
   editor for text. Replace what is in it with this, and save:

```python
import engine

turns = 90.0      # degrees a second
reach = 1.5       # how close the player has to come, in metres

_player = 0

def on_start(e):
    global _player
    _player = engine.find("Player")
    engine.set_emissive(e, 0.2, 0.7, 1.0, 4.0)

def on_update(e, dt):
    x, y, z = engine.get_rotation(e)
    engine.set_rotation(e, x, y + turns * dt, z)
    if _player and engine.distance(e, _player) < reach:
        engine.set_flag("crystals", engine.get_flag("crystals") + 1)
        engine.destroy(e)
```

3. `Crystal` is still picked: in the Inspector **+ Add Component > Script**, and choose `crystal.py`.

`turns` and `reach` are now fields in the Inspector. Press F5 and walk to the crystal: it shines,
turns, and is gone when you touch it.

Now four more of them. Right-click `Crystal` in the Scene Hierarchy, **Save as Prefab**. A prefab
is a thing you can place as often as you like; change the prefab and all of them change. Drag
`Crystal.prefab` from the Asset Browser into the view four times, into the corners.

## 5. Counting, a menu, and winning

A **flag** is a number the whole game knows. `crystals` is one; a text can show it.

Make three files with **New > Authoring > Menu or HUD** in the Asset Browser. You can build them
with the mouse in the **UI Designer** (double-click one), or open them as text and paste this.

`ui/hud.ui`, always there while you play. (Health and stamina in the corner come with the player.)

```
ui layer=1
label id=count anchor=top x=0 y=40 w=600 h=50 text="Crystals  {flag.crystals} / 5" size=34 align=center shadow=1
```

`ui/menu.ui`, where the game begins. `modal` frees the mouse, `pause` lets the game stand still:

```
ui modal pause cover layer=20
panel  id=back  anchor=fill color=0.02,0.03,0.06,0.9
label  id=title anchor=center x=0 y=-180 w=1200 h=120 text="Five Crystals" size=92 align=center
button id=start anchor=center x=0 y=0   w=360 h=70 text="Start" size=30
button id=quit  anchor=center x=0 y=90  w=360 h=70 text="Quit"  size=30
```

`ui/won.ui`:

```
ui modal pause cover layer=20
panel  id=back  anchor=fill color=0.02,0.06,0.05,0.9
label  id=title anchor=center x=0 y=-180 w=1200 h=120 text="You found them all" size=80 align=center
button id=again anchor=center x=0 y=0   w=360 h=70 text="Once more" size=30
button id=quit  anchor=center x=0 y=90  w=360 h=70 text="Quit"  size=30
```

Who shows them? An object that stands for the rules: **+ Add Entity > Empty Entity**, name it
`Game`, and give it a Python script `game`:

```python
import engine

needed = 5

_playing = False

def on_start(e):
    engine.set_flag("crystals", 0)
    engine.ui_show("ui/menu.ui")

def on_update(e, dt):
    global _playing
    for name, by, target, value, button in engine.events("ui.click"):
        if button == "start":
            engine.ui_hide("ui/menu.ui")
            engine.ui_show("ui/hud.ui")
            _playing = True
        elif button == "again":
            engine.open_scene("main")
        elif button == "quit":
            engine.quit_game()
    if _playing and engine.get_flag("crystals") >= needed:
        _playing = False
        engine.ui_show("ui/won.ui")
```

F5: the menu, Start, five crystals, and you have won.

## 6. The warden

1. What it does when it reaches you is an ability. In the Asset Browser **New > Gameplay > Ability**,
   name it `claw`, and write in the file:

```
ability claw
  name Claw
  cooldown 1.2
  cast 0.3
  target aimed
  range 3
  damage 20 physical
end
```

2. **New > Gameplay > Enemy**, named `warden`:

```
enemy warden
  name Warden
  sight 14 120        # sees 14 metres far
  hearing 20
  speed 4
  patrol 12           # wanders about within 12 metres
  leash 60
  attack claw
  range 2
  health 200
  tag team.enemy
end
```

3. **+ Add Entity > Capsule**, name it `Warden`, Position `0`, `1`, `-10`, and give it a dark red colour.
4. In the Inspector **+ Add Component > NPC Agent**, then open the section **NPC Agent** and choose **warden** as its type.
5. Save, then F5. It finds its way around your walls and cubes by itself.

It is too fast, too weak, too blind? Change a number in `warden.enemy` while the game runs: it
counts at once.

## 7. Sending it to a friend

1. **Project > Export Game...**. Title, version, and `scenes/main.scene` as the start.
2. **Export**. When it is done, **Play** starts the game as your friend will.
3. Send the `.zip` from that folder. Your friend unpacks it and starts `Five Crystals.exe`; the
   engine and the Hub are not needed.

Everything about it is in [Exporting a game](EXPORTING_A_GAME.md).

## Where to go from here

- Sounds: [Sounds and music](systems/AUDIO.md). A `.wav` on an object, or `engine.audio_play(e)` in a script.
- A figure instead of the capsule: [Models](systems/MODELS_AND_COLLIDERS.md), [Characters](systems/CHARACTERS.md).
- A landscape instead of the yard: [Worlds and water](systems/WORLDS_AND_WATER.md).
- What scripts can do: [Writing a script](systems/SCRIPTS.md). The same without writing:
  [Logic graph](systems/LOGIC_GRAPH.md).
- Something is not to be seen? [Selecting, finding and seeing objects](systems/SELECTING.md).
