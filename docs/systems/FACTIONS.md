# Factions, reputation and anger

Who fights whom, without a script: bandits attack the guards of the town, the merchants leave
the player alone, and who kills too many of them gets nothing sold any more.

1. **New > Gameplay > Faction** in the Asset Browser.
2. Give the characters a **Faction** component, or their enemy type the line `side bandits`.
3. Let them hunt `$hostile` (in the **NPC Agent**, or `hunts $hostile` in the enemy type): the
   nearest one that is their enemy.

```
faction bandits
  name Bandits
  about Take what they can get on the old road.
  others hostile
  hostile town
  friendly smugglers
  killed -5
  killed_for town 3
  hates_below -50
  likes_above 50
end
```

| Line | What it says |
|---|---|
| `others` | what somebody of no faction is to them, the player for example: `hostile`, `neutral`, `friendly` |
| `hostile`, `friendly` | other factions, one line each. It is enough when one of the two says so |
| `killed` | the reputation with them for killing one of them |
| `killed_for <faction> <points>` | and with others |
| `hates_below`, `likes_above` | from this reputation on somebody is their enemy or their friend, whatever `others` says |

The files lie in `assets/gameplay/factions/`.

## Friend or enemy

In this order:

1. The same `team.` tag: friends.
2. Factions: what their files say; with somebody of no faction, their reputation.
3. Two different `team.` tags: enemies.
4. Anything else: they have nothing to do with each other.

Abilities, blades, companions and agents all go by this. **Friends are not hit. Neutral ones
can be**, and are angry then.

A character whose faction has nothing against the player does not attack them, even when it
hunts `Player`. In a project without factions nothing changes.

## Reputation

It is an attribute of the player, `rep.bandits`, so it is saved, and `{player.rep.bandits}`
shows it. Killing changes it as the file says, a quest can give it (`reputation town 10`), and
so can a node.

Who is an enemy gets nothing from a merchant, a quest giver or a forge with a **Faction**
(event `refused`).

The player sees all factions with the key **U**. `ui/factions.ui` of a project takes the place
of the engine's screen; its list is `bind=player.factions` with `name`, `detail` (Enemy, Neutral,
Friend), `stats` (the points), `info` and `icon`.

## Anger

Who has a faction remembers who hurt it: a point for a point of damage. The one it is most angry
with goes before all others it hunts. The **Aggro** component says how fast that fades (`calms
by`, 5 a second) and how far away it forgets (20 m). Without the component it has these values.

## Nodes and script functions

| Node | Python, C++ | |
|---|---|---|
| Friend or Enemy | `standing` | 0 enemies, 1 neutral, 2 friends |
| Set Faction | `set_faction` | who changes sides |
| Set Faction Standing | `set_factions` | two factions make war or peace, until the game ends |
| Get Reputation, Change Reputation | `reputation`, `change_reputation` | |

A C++ script asks `get_setting("engine.factions")` first.

## Where it is

`engine/core/ecs/gameplay_factions.h` (`standing()` is the one answer to "friend or enemy"),
`editor/include/npc_agents.h` (whom an agent hunts). Checked by `gameplay_check`.
