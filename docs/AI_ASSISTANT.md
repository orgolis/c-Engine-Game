# An AI assistant in the open editor

An AI assistant that can run commands on your computer, such as Claude Code, can work in the
editor that you have open. It sees what you see, and what it changes is on your screen with the
next frame. Nothing is saved, loaded or restarted for a change.

It works through one program, `gws`, which lies beside the editor. Tell the assistant once:

> The editor is open. Work in it with `gws editor`, and read `gws editor help` first.

## You decide

The first time, the editor asks you: **Allow** (until you close it), **Always allow** or **No**.
**View > AI assistant** changes that later. With *Never* the editor does not listen at all.

- Every change is one step in the Edit menu, "AI: Move Crate", and Ctrl+Z takes it back. The
  assistant can undo only its own steps, not yours.
- Your selection, your clipboard and your view stay as they are, unless you ask it to select or
  show something.
- It waits while you drag or type something, or while the editor asks you a question.
- It never saves as a side effect. It cannot open another scene while yours is not saved.
- Only programs that you run on this computer can ask. Nothing is open to the network. An
  exported game has none of this.

## What it sees

```sh
gws editor state                     # project, scene, selection, windows, camera, last step
gws editor watch                     # what happens, as it happens
gws editor log 40 warnings           # the Output panel
gws editor find has=Light near=10,0,5,30
gws editor show "#12"                # the settings of an object
gws editor picture --out view.png    # the 3D view; `picture window`: the whole editor
```

## What it changes

`gws editor do` reads blocks that look like those in a scene file. All of them happen, as one
step, or none:

```sh
gws editor do <<'EOF'
[SET where name=Lamp has=Light]
LIGHT_INTENSITY=5

[ADD]
NAME=Crate
MODEL=assets/models/crate.glb
AT=4,0,2
ON_GROUND=0.5
Health.current=50

[COPY #12]
AT=8,0,2
TURN=0,90,0

[DELETE #40 #41]

[SCENE]
SKY_INTENSITY=0.6
EOF
```

Something short can stand behind it: `gws editor do "[SET #12]" AT=4,0,2 "NAME=Old Lamp"`.

A line is any setting that `show` lists, so a component that the engine gains later works here,
too. `AT`, `TURN`, `SIZE`, `ON_GROUND`, `PARENT`, `MODEL`, `SHAPE`, `ADD` and `REMOVE` are there
because they are easier to say. What is added with a `SHAPE` is solid, like the shapes of **+ Add Entity**;
`REMOVE=Collider` leaves that out. The answer lists what has changed, from what to what.

An object is `#12`, its ID in the scene file (`x871`), or its name when only one has it. The
numbers with `#` count from the start of the editor; those in the file stay.

`gws editor help` has the rest: `undo`, `select`, `look`, `play`, `stop`, `save`, `open`, and the
commands of the command palette.

## What it cannot do

The ground of a terrain, what is painted on it, rivers, plants and logic graphs are not
settings, and `do` does not change them. The contents of an inventory and other lists show only
as "it has Inventory". While the game runs, a change goes with **Stop**, like one of your own.

## For whoever works on it

`editor/src/assistant_link.cpp` listens, asks and answers; `assistant_scene.cpp` reads and
changes the scene through the same functions as the Inspector (`undo_commands.h`);
`assistant_text.h` takes a request apart; `engine/platform/src/local_link.cpp` moves the bytes, a
named pipe on Windows and a Unix socket elsewhere. `tools/assistant_check` tests what needs no
window. A `--frames` run listens only with `GWS_TEST_ASSISTANT=1`.
