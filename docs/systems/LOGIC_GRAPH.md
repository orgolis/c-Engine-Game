# Logic Graph: visual scripting

A logic graph is a script drawn as nodes and wires. It runs on an entity like a
Python, C++ or C# script does. This page covers how to use the editor and how
the core works. What is still missing is at the end.

**Scenes from v0.9.54 or older.** A scene could have a logic graph of its own then
(`north.scene.logic`), with a panel for it. When such a scene is opened, the editor makes a
script of that graph, `north_logic.lgraph` beside the scene, and puts it on a new object called
**Scene Logic**. It does what the graph did. Save the scene to keep it so; the old file goes
with that. Three small things differ: an event arrives a frame later, a Delay that is still
waiting is not started a second time, and a variable that got values of several types has one
type now.

Code: `engine/core/vscript/`. Checks: `tools/vscript_check` (128 checks) for the
core, `tools/script_check` for graphs running on entities.

## In the editor today

**A logic script is a file.** A file ending in `.lgraph` on an entity's Script
component is a logic graph. It runs through the same `ScriptSystem` as Python,
C++ and C# scripts: Begin Play once, Tick every frame, End Play when Play
stops, hot reload when the file changes, and a compile error shown as the
component's status with the node it is about.

**Getting to the graph editor.** Any of these opens the script in a tab of the
Logic Script panel (View > Logic Script Editor):

- double-click a `.lgraph` in the Asset Browser, or right-click > Open;
- "Edit Graph" in the Inspector's Script section;
- "New Logic Graph" in the Inspector, on a Script component with no file: it
  creates `assets/scripts/<object name>.lgraph`, assigns it and opens it;
- New > Script > Logic Graph in the Asset Browser;
- "Open..." in the panel, which lists every `.lgraph` under `assets/`.

Each script has its own tab, its own undo history and its own compile result.
Closing a tab with changes asks first.

**Working on the canvas.**

| To | Do |
|----|----|
| Add a node | Right-click empty canvas, or drag a wire off a pin and drop it |
| Select | Click; Shift- or Ctrl-click adds or removes; drag on empty canvas for a box |
| Move | Drag a selected node: the whole selection moves |
| Copy, cut, paste, duplicate | Ctrl+C, Ctrl+X, Ctrl+V (at the mouse), Ctrl+D. Works between graphs, tabs and editors: the clipboard holds text |
| Delete | Del |
| Cut a wire | Alt-click the wire, or Alt-click a pin for all of its wires |
| Route a wire | Double-click it: a knot appears that can be dragged. Works on flow and data wires |
| Comment a group | Select nodes and press C: a titled box wraps them. Drag its title to move it with the nodes inside, its corner to resize. Text and colour are in the side panel |
| Note on one node | The text field under "Selected node"; shown above the node |
| Find the graph again | Home frames everything, F frames the selection |
| Pan, zoom | Middle-drag, wheel |

Right-clicking a node gives the same commands as a menu.

**Debugging, while the game plays.** With a script open in the graph editor
and an object running it:

- The nodes that just ran glow, and the flow wires the run took light up.
- Each variable shows what it holds now. Hovering a pin shows the value on it.
- **F9** on a node with flow pins sets a breakpoint (a red dot). They can be
  set before Play, belong to the file, and so apply to every object running
  it.
- When one is hit the game pauses, the mouse is released and the editor brings
  the node up, marked in orange. **Continue**, **Step** (F10: run this node,
  stop at the next), **Step Into** (F11: follow a function or event call),
  **Step Out** (Shift+F11).
- "Running on" picks which object is shown when several run the script.

Continuing finishes the frame the breakpoint interrupted: the stopped script's
other events, then the scripts whose turn had not come. Nobody loses a Tick to
a breakpoint. Stopping Play while a script is stopped is safe.

**Nodes for the engine.** What a script can call, a graph can do:
`editor/src/script_host_logic.cpp` has a node for every `ScriptApi` entry, and
the node calls that same function. The few entries without a node (the log,
which Print writes to; the event feed, which arrives as events; what only
editor scripts have) are listed there with the reason, in
`script_functions_without_node()`. `script_check` fails when a function has
neither.

A node that asks something is a value node (no flow pins); one that does
something has flow pins (so does Raycast). With an object that is gone, or an
Entity pin with nothing wired, a node does nothing, and gives what stands for
nothing: mostly 0, an empty text or no entity. Outputs such as **Done** and
**Found** say whether it worked.

| Group | Nodes |
|-------|-------|
| Entity | Find Entity, Get Name, Entity Count, Entity At, Is Valid, Get / Set Position, Rotation and Scale, Move By, Get Forward, Distance Between, Spawn Primitive, Spawn Model, Destroy Entity |
| Rendering | Set Color, Set Emissive |
| Input | Is Key Down, Is Action Down, Is Mouse Button Down, Mouse Delta |
| Physics | Set Velocity, Add Impulse, Raycast, Place Ready |
| Audio | Play Audio, Stop Audio |
| Animation | Play Animation, Play Montage, Stop Montage, Set Animation Parameter, Animation State, Bone Position, Point on Bone, Set Bone Rotation |
| Effects | Show Effect, Show Effect to Player |
| Gameplay | Attributes (Get, Set, Adjust, Get Attribute Maximum), tags, Apply Damage, Apply Heal, abilities (Activate, Equip, Equip By Id, In Slot, Has Label, Recharge), levels and skills, statuses (Apply, Clear, Change, Stacks, Details, Shield), perks, states, Explode, Shake Camera, Interact, Drive Vehicle, Toggle Flashlight |
| Gameplay, Combat | Set Damage Receiver, Damage Owner, Nearby Combatants, Camera Target, Apply Ability Hit, Damage Poise, Melee Attack, Report Shot Paths, Event Segment, Event Prior Status |
| Gameplay, Items | Add Item, Item Count, Equip Item, Unequip Item, Equipped Item, Item In Slot, Use Item, Use Inventory Slot, Gear Action |
| Gameplay, Weapons | Give, Select, Stow, Equip, Fire and Reload Weapon, Set Weapon Slots, Weapon In Slot, Current Weapon, Held Weapon Value, Modify Weapon Rating |
| World | Get / Set / Toggle Flag, Emit Event, Open Scene, Save Game, Load Game, Biome At, Set Environment, Set Wind, Push Grass Aside |
| UI, Game, Settings | see [GAME_UI.md](GAME_UI.md) |
| Utilities | Delta Seconds, Game Time (and the core's Self and Print) |
| Script Parameters | Get Float, Int, Bool and String Parameter |

**Set Environment** holds for one frame: run it from Tick. **Event Segment**
and **Event Prior Status** ask about one of this frame's events: wire the
**Index** of On Gameplay Event or On Event About Me into them, and not after a
Delay, when the number means another event.

**Get Property** and **Set Property** (Entity) reach any setting of an object's
components, by name: `Light.Intensity`, `Mesh.Color`, `Fog.Density`,
`Health.current`. Pick it from the list in the node's details; that gives Value its
type too: a number, a bool, a vector, a colour or a text. Found and Done say whether
the object has such a component. Stop brings back what the scene says. A lamp that
goes dim when a crate hits it: On Contact, then Set Property `Light.Intensity`, with
Get Property times 0.5 as its Value.

**Events the engine raises.**

| Node | Runs when |
|------|-----------|
| Begin Play, Tick, End Play | The object's life in Play mode |
| Key Pressed, Key Released | That key goes down or up (one node per key) |
| On Gameplay Event | An event with that name (`*`: any) is published by anyone: damage, pickups, quests, anything sent with Emit Event. Gives its Instigator, Target, Value and Param, and its Index among this frame's events |
| Every N Seconds | Again and again, with that many seconds between: 0.5, 10 |
| On Flag | When a comparison with a world flag becomes true: `door_open`, `keys >= 3`, `alarm == 0`. Gives its Value |
| On Event About Me | The same, but only when this object is the event's target or instigator |
| On Trigger Enter, On Trigger Exit | For a script on a trigger volume: an actor enters or leaves it |
| On Contact, On Contact End | Something meets this object's collider, or parts from it: a crate, the ground, the player. Speed (m/s), Point and Normal say how hard and where. One event for a pair, however long they touch |

**Timeline.** Runs a value from 0 to 1 over a duration: the way to open a door,
move a platform or fade a light. Flow inputs Play, Play from Start, Stop,
Reverse, Reverse from End; Update runs every frame while it moves, with Alpha
(0 to 1, shaped by the node's curve: linear, ease in, ease out, ease in out)
and Time; Finished runs when it arrives. Feed Alpha to a Lerp. Like Delay, it
cannot be used in a function.

**Variables in the Inspector.** A variable with "show in Inspector" ticked is a
field of the Script component, so two objects with the same script can differ.
Bool, int, float, string, vec2, vec3, vec4, color and entity are supported. An
entity field is kept as the object's **name** (type it, or drag the object from
the Hierarchy), so it survives save and load; it is looked up when the script
starts.

**Scripts talking to each other.** These nodes take a Target entity:

| Node | What it does |
|------|--------------|
| Send Event to Entity | Runs the custom event with that name on the target's script, now, then continues. The node lists what it sends; the values are matched to the event's parameters by position and converted to their types |
| Call Function of Entity | Calls a function of the target's script and waits for it. The node lists what it hands over and what it expects back; both are converted. Results the function gives beyond what the node lists are dropped |
| Get Variable of Entity | Reads a variable of the target's script, as the type picked on the node |
| Set Variable of Entity | Writes one, converted to the variable's own type |

**Your own types** (side panel, "Types").

- An **enum** is a list of named choices: `State` = Idle, Chase, Attack. A
  variable or pin of it shows the choices as a list, it prints as the choice's
  name, **Switch on State** has one flow output per choice, and an exposed enum
  variable is a choice list in the Inspector. A number wired into an enum pin
  becomes that choice.
- A **struct** keeps named members together: `Stats` = hp, name. **Make
  Stats** builds one, **Break Stats** takes it apart, **Set Member** changes
  one member. A struct nobody filled in has the defaults its definition gives
  the members. Like an array, a struct read from a variable *is* the variable's
  struct (Set Member changes the variable) and storing it in a variable copies
  it.

Types belong to the script that declares them. Sent to another script (an
event argument, a function call) an enum goes by its number and a struct by
the order of its members. Only the last type in the list can be removed, and
only when nothing is of that type, because types are told apart by position.

**Parent scripts and libraries** (side panel, "Parent and libraries").

- A script can name a **parent** script file. It then has everything the
  parent has: variables (they are Inspector fields of the child too), types,
  dispatchers, functions, events. Where the child defines a function or an
  event of the same name, the child's runs, and the parent's is still there
  as **Call parent's X** in the palette. A call inside the parent to a
  function the child replaced runs the child's. An "archer" and a "brute" can
  both be children of an "enemy" script and differ only where they need to.
- A script can list **libraries**: script files whose functions it can call
  like its own. Only functions come along.

Paths are written like a Script component's (project-relative), or relative to
the script that names them. A breakpoint set in the parent's file stops every
child running that graph. A changed parent is used from the next Play (a
running child reloads only when its own file changes).

**Dispatchers** turn that round: a script announces something without knowing
who cares. The door's script declares a dispatcher `opened` (side panel,
"Dispatchers") and runs **Call opened** when it opens. A lamp's script runs
**Bind to Dispatcher** once, naming the door, the dispatcher and one of its own
custom events; from then on that event runs whenever the door calls. Listeners
run in the order they bound; **Unbind** stops one; a listener whose object is
gone is skipped. Bind and Unbind with Target unwired mean this object.

A target with no logic script, or without that event or variable, is not an
error: nothing happens, and a read gives the type's default. Every script in
the scene is loaded before any Begin Play runs, so Begin Play may send to
another object. That object's own Begin Play may not have run yet.

## The pieces

| File | What it is |
|------|------------|
| `value.h` | `Type` and `Value`. A value is 32 bytes: type, 16 inline bytes, one pointer to a reference-counted box for strings, arrays and transforms |
| `graph.h` | The asset: a `Script` has variables and graphs; a graph has nodes and links. Links name pins by name |
| `registry.h` | Every node kind (`NodeDef`). `Registry::fn()` and `pure()` turn a C++ lambda into a node, pins derived from its signature. `shape_of()` gives the pins of one node in one graph |
| `compiler.cpp` | `compile()`: Script to `Program` (bytecode for a register machine), with errors that name the graph and node |
| `vm.h` | `VM`: runs programs for any number of `Instance`s. An explicit frame stack, so it can pause and resume |
| `stdlib.cpp` | The nodes that need no engine: flow, variables, functions, events, maths, vectors, strings, arrays |
| `link.h` | Parent scripts and libraries: several script files become the one script the compiler is given, each graph remembering its file |
| `io.h` | Text format `VSCRIPT 2`: one record per line, tab-separated. Also copy and paste: a selection is the same text |

## Rules an author can rely on

These match Unreal's Blueprints on purpose, so that what people already know
transfers.

- **Flow.** A flow output has one wire. A chain runs until a node with nothing
  wired after it. Sequence and the loops then take control back.
- **Pure nodes** (no flow pins) are evaluated when a consumer needs them: once
  per consumer, each time that consumer runs. Two Print nodes reading one
  Random node get two different numbers.
- **Nodes with flow pins** keep their outputs. Reading one later gives the
  value from the last time that node ran.
- **Event graphs share one set of registers per instance**, which live as long
  as the instance. That is why a Delay can resume with every pin intact, and
  why a Delay is not allowed in a function (a function's frame is gone when it
  returns).
- **Delay** ignores being run again while it waits. Retriggerable Delay starts
  over. A Sequence does not wait for a Delay inside one of its chains.
- **Timeline** keeps its position when stopped: Play and Reverse go on from
  where it is. Its Duration and Loop pins are read when a flow input runs, not
  every frame.
- **Arrays** are shared when read and copied when written: `Get list` then
  `Add` changes the variable; `Set other = list` makes an independent copy.
- **Conversions on a wire:** Int to Float, Bool to Int or Float, anything to
  String. Float to Int is allowed with a warning (it truncates).
- **Run-time mistakes do not stop the game.** A bad array index or a division
  by zero gives the default value and reports the node. A loop that never ends
  is stopped after `instruction_budget` steps; a runaway recursion after
  `max_call_depth` frames (two scripts sending events to each other without
  end are stopped the same way).
- **An event's parameters always have their declared types.** Whoever fires it
  (the engine, another script) has its arguments converted; one that cannot be
  converted, or was not given, is the type's default.

## How a graph becomes code

Function 0 of a program is the event unit: every event graph, compiled
together. Functions 1..n are the script's functions.

Each (node, flow input) is a block. A block evaluates its data inputs, does
its work, and jumps to the next block or emits `END`. `END` pops a
continuation if a Sequence or loop pushed one, otherwise it leaves the frame.

Registers are persistent (outputs of flow nodes, loop counters, event
parameters, locals) or temporary (scratch for one block, reused by the next).
Nothing reads a temporary after control left the block and came back, which is
why loop code reloads its constants after each continuation label.

Operators on Int and Float compile to single opcodes. Everything else is a
call through the registry. The measured cost of one loop pass doing get
variable, convert, add, set variable is about 60 ns on the development
machine.

## Adding nodes

```cpp
reg.pure("vec3.length", "Math|Vector", "Length",
         [](glm::vec3 v) { return double(glm::length(v)); });

reg.fn("entity.set_position", "Entity", "Set Position",
       [](Context& ctx, EntityId e, glm::vec3 p) { /* ... */ },
       {"Target", "Position"});
```

A leading `Context&` parameter is not a pin. Several outputs are a
`std::tuple`. Supported C++ types are in `detail::Marshal` in `registry.h`.

## How the debugger works

- **Where a stop can happen.** A flow node's code is interleaved with the pure
  nodes that feed it, so "the node changed" is true several times while one
  node runs. The compiler therefore marks the instruction where each flow
  node's run *starts* (`Program::stmt`), and breakpoints and steps look only at
  those. A pure node cannot have a breakpoint: it has no such moment.
- **The VM** (`vm.h`): `set_breakpoint`, `state()`, `paused_at()`,
  `resume(Step)`, `abort()` (drop a paused run when its script is going away),
  `frame_register()` and tracing (`trace`, `last_run()`), which costs nothing
  while off.
- **Debug information** (`Program::outputs`): where each flow node keeps its
  data outputs. An event graph's registers live as long as the instance, so
  its pins can be read at any time; a function's only while it is the paused
  frame.
- **The host** (`script_host_logic.cpp`) implements `LogicDebugger`
  (`editor/include/logic_debug.h`), which is all the graph editor sees.
  Compiled programs are shared per file, so a breakpoint on the file reaches
  every object running it.
- **The game.** `main.cpp` pauses playback when the VM stops and resumes it
  when the VM continues. A paused game does not update its scripts, in any
  language.

## Not built yet

- Macros, and interfaces. Call Function of Entity and Send Event to Entity
  already reach any script by name, which covers what an interface is used for.
- Maps and sets, and editing a struct variable's default member by member.
  `Type::sub`, `Kind::Enum` and `Kind::Struct` are reserved for them.
- Collision events, which need contact events from the physics first.
- Nodes that read and write component properties.
- Watch expressions and a call stack view in the debugger.
- Collapsing nodes to a function, and find in graph.

Their place in the order of work is in [ENGINE_PLAN.md](../ENGINE_PLAN.md).
