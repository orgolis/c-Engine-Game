# Behaviors: what an agent does when

Every agent does the same as long as you say nothing else: it patrols, chases what it
notices, looks about where it lost it, and goes home. A **behavior** is a text file that
says something else. Make one with **New > Gameplay > Behavior** in the Asset Browser
(`assets/gameplay/behaviors`) and choose it as `behavior` of an object's **NPC Agent**, or
in an enemy type (`behaves boss`), for all of its kind. A new file begins with what every
agent does, so you only change what is to be different. A file you save while the game runs
counts at once.

## A boss with three phases

```
behavior boss
  name Boss
  step rage                       # once, when its health is low
    if health below 30
    does ability rage_slam, event boss.angry
  step call_help
    begins_if health below 60
    does event boss.calls
    rests 20
  step fight
    if senses, from_home below leash
    does chase
  step hunt
    if alarmed
    does chase, search 4 6, go_home, calm
  step idle
    does stand
end
```

Every tick the steps are asked from the top: the first one that can run has its turn. So what
comes first matters most, and it breaks off what stands below.

| Line of a step | |
|---|---|
| `if` | has to hold all the time. Commas between rules: all of them |
| `begins_if` | has to hold when the step begins, not after that |
| `does` | what it does, one thing after the other |
| `rests 20` | then it cannot run again for so many seconds |
| `under fight` | it is a part of the step `fight`, which has no `does` of its own |
| `runs first` · `in_order` · `at_once` | how a step runs those under it: the first that can, one after the other, or all together |

## Rules

`not` in front says the opposite.

| | |
|---|---|
| `senses` | it notices its target in any way, or another agent has called it |
| `sees`, `hears`, `hurt` | it sees it; it hears it or a shot; it was just hit |
| `alarmed` | it has noticed its target and is not `calm` again yet |
| `target` | there is a target, noticed or not |
| `home` | it is where it started |
| `health below 30` | percent of its health; also `above` |
| `distance below 12`, `from_home above leash` | metres to the target, and to where it started. Instead of a number also `sight`, `reach` or `leash`: the agent's own value |
| `chance 30` | thrown once a second |
| `flag`, `tag`, `quest`, `item`, `level`, `faction`, `money` | as in a [dialogue](DIALOGUE.md) |

## What it can do

| | |
|---|---|
| `chase` | goes for the target and fights it, each in its way; then to where it was last noticed |
| `attack` | fights it from where it stands, as long as it sees it |
| `search 4 6` | looks about where the target was last noticed, 4 to 6 seconds |
| `patrol` · `stand 3` · `go_home` | `stand` without a number: until something above it has its turn |
| `flee 20` | away from the target until it is 20 m away |
| `walk_to Gate` · `follow Player 3` | to an object, by its name; the number is how near |
| `forget 4` | the target, and does not notice it for 4 seconds unless it is hit |
| `calm` | no longer `alarmed` |
| `ability rage_slam` | attacks with this [ability](ABILITIES.md) from now on |
| `event boss.angry` | the event for graphs and scripts: music, a door, more enemies |
| `flag`, `tag`, `untag` | as in a dialogue |

What needs no time is done at once, and the steps below have their turn in the same tick.
Such a step does it again only after its `if` did not hold in between, or after `rests`.

One that fights hand to hand (`wields`, `moves`) goes on fighting with its moves; `ability`
changes nothing for it.

## While it runs

Select the object in Play: the Inspector shows the step it is at below `behavior`. Mistakes in
a file, a rule or a thing to do that there is not, are in the Console when it is read.

From a graph: **Set Behavior** and **Behavior Step** (Gameplay, AI). In a script:
`agent_behave(ctx, e, "boss")` and `agent_step(ctx, e, out, size)`; in Python
`gws.agent_behave(e, "boss")` and `gws.agent_step(e)`.

`engine/core/ecs/gameplay_behavior.h` has the file and the tree, `editor/include/npc_agents.h`
what an agent notices and how it moves. `tools/gameplay_check` and `tools/npcagent_check`
test them.
