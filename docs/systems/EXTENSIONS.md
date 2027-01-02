# Extending the editor

A script in the project's `editor_scripts/` folder adds to the editor itself: a window, an entry in
the menu bar, a section in the Inspector, a command, or a way to read a kind of file. It is loaded
with the project, and again whenever you save it, so a window you are writing changes while it is
open. Exported games do not contain it.

**View > Extensions** lists what each one adds and what went wrong with it. **New Extension...**
writes a small one that works.

## A window in ten lines

`editor_scripts/lamps.py`:

```python
import engine

def on_start(e):
    engine.register_panel("Lamps", "draw")      # the title, and the function that draws it

brightness = 5.0

def draw():
    global brightness
    brightness = engine.panel_number("Brightness", brightness, 0.0, 100.0)
    if engine.panel_button("Set all lamps"):
        for i in range(engine.entity_count()):
            engine.set_property(engine.entity_at(i), "Light.Intensity", brightness)
```

Open it in the **Extensions** menu, or with Ctrl+P and its title. The function runs each time the
editor draws itself, from top to bottom. A part with a value takes it and gives it back as it is
now, so the script keeps it in a variable of its own or reads it from the scene every time.

## What it can add

Called in `on_start(e)`. The last word is always the name of a function of the script, without
arguments.

| Function | What it adds |
|---|---|
| `register_panel(title, function)` | a window |
| `register_menu("Level/Count lamps", function)` | an entry in the **Extensions** menu; `/` makes menus in it |
| `register_section("Light", title, function)` | a section in the Inspector of every object with that component; `""` for every object. `selected_entity()` is the object |
| `register_importer(".csv .tsv", function)` | reads such files when they are dropped on the editor, or with a right click in the Asset Browser. `import_source()` is the file |
| `register_command(title, category, function)` | a command for Ctrl+P |

## The parts of a window

| Part | Gives back |
|---|---|
| `panel_text(text, style)` | nothing. Styles: `""`, `"title"`, `"quiet"`, `"warning"` |
| `panel_button(label)` | whether it was clicked |
| `panel_checkbox(label, on)` | on or off |
| `panel_number(label, value, lowest, highest)` | the number. Without limits: any |
| `panel_whole(label, value, lowest, highest)` | the same for whole numbers |
| `panel_input(label, text)` | the text |
| `panel_color(label, r, g, b)` | the three numbers |
| `panel_choice(label, index, lines)` | which line is chosen, from 0. `lines` is a list |
| `panel_list(label, index, lines, shown)` | the same as a list that scrolls, `shown` lines high. -1: none |
| `panel_fold(label)` | whether it is open: `if engine.panel_fold("More"):` |
| `panel_same_line()` | the next part stands beside the last one |
| `panel_line()` | a line across |
| `panel_hint(text)` | what the last part says when the mouse is on it |

Two parts with the same label need something that tells them apart after `##`, which is not shown:
`"Delete##3"`.

They only work in a function that draws a window or a section. Anywhere else nothing happens, and
the Extensions window says so.

## What it can do

Everything a [script](../reference/SCRIPT_API.md) can: read and move objects, read and set every
setting of a component by name (`get_property`, `set_property`), make and delete objects, place
prefabs. And only here: `selected_entity`, `select_entity`, `rename_entity`, `set_status`,
`run_command(title)` for everything in Ctrl+P, `read_file(path)` and `write_file(path, text)`.

- **It can be undone.** What a click or a command changes, makes and deletes is one step for
  Ctrl+Z, a whole drag is one. What a script does in Play goes with Stop, as always. Only the place,
  the turn, the size, the name, the colour and what `set_property` sets is undone; `add_item`,
  `add_tag` and the others for a running game are not.
- **Files:** it reads and writes inside the project's folder, and reads the one file that is being
  imported. Nothing else, for a project may come from anybody. An extension in C++ or C# is an
  ordinary program and has no such limit: the safe start (the box in the launcher) opens a project
  without any.
- **An error** in a window stands in that window, with its line. It is tried again when the file is
  saved.

## An importer

A table of trees, one `x,z` in a line, becomes trees:

```python
import engine

def on_start(e):
    engine.register_importer(".trees", "read")

def read():
    text = engine.read_file(engine.import_source())
    n = 0
    for line in text.split("\n"):
        at = line.split(",")
        if len(at) == 2:
            engine.spawn_prefab("assets/prefabs/Tree.prefab", float(at[0]), 0.0, float(at[1]), 0.0)
            n += 1
    engine.set_status(str(n) + " trees")
```

All of them are one undo step.

## In C++ and C\#

A `.cpp` in the same folder has the same functions, as `api->register_panel(api->ctx, "Lamps",
"draw")`, and its `draw` is `SCHIZO_SCRIPT void draw(const SchizoScriptApi* api)`. There a part
takes the address of its value and says whether it was changed. C# has the commands only.
