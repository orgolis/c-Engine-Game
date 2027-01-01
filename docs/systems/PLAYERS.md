# Players among themselves

Names, chat, parties, guilds, trade and leaderboards. They are there in every online game
without a script; leaderboards work alone too.

## Keys

| Key | Action in the controls | |
|---|---|---|
| Enter | `chat` | a line to type into; Enter sends it, Esc does not |
| O | `players` | who is here, and what can be done with them |
| L | `boards` | the leaderboards, if the project has any |

A player sets their name at the bottom of the player screen. It is kept with their controls,
for this game. Two of the same name get a number.

## Chat

| Typed | Who reads it |
|---|---|
| `hello` or `/a hello` | everybody |
| `/n hello` | who is within 25 metres |
| `/p hello` | the party |
| `/g hello` | the guild |
| `/w Mia hello` | Mia |

Any other word after a slash is for the game: it sends the event `chat.command` with what was
typed (`/roll 6` gives `roll 6`), and nobody sees the line. Every other line sends the event
`chat`. Nobody can write more than a handful of lines at once, and what a player types is
never read as marks or placeholders.

## Parties

Up to eight. Who invites first leads: only the leader invites and sends away. A party

- is on one side: its members cannot hurt each other, and support reaches them,
- works on its quests together: what one of them does counts for all who have the quest.
  What one gathers or makes is their own.
- sees each other's health at the edge of the view.

A party ends when only one is left, and with the session.

## Guilds

A guild is written into the player's character (component **Guild Member**) and saved with it,
so it lasts longer than a session. Who founds it leads it; officers can invite and send members
away, and the leader makes officers. When the leader leaves, the highest of those present
leads. A guild is its name: there is no list of guilds anywhere.

## Trade

Between two who stand within six metres of each other. Both put things and money on the table;
when one changes something, both have to agree again. When both agree, everything changes hands
at once. If something is no longer there, or somebody has no room, nothing does.

## Leaderboards

**New > Gameplay > Leaderboard**:

```
board fastest_lap
  name Fastest lap
  best lowest
  shows time
  keep 10
  lap yard
end
```

| Line | What it says |
|---|---|
| `best` | `highest` or `lowest` comes first |
| `shows` | `number` or `time` |
| `keep` | how many places |
| `every_try` | a player can be in it more than once |
| `lap`, `race` | each lap on this track, each finish on it, counts by itself |

Anything else gets there with **Submit Score**. The scores are kept on the computer of whoever
runs the game, beside its controls (`scores.txt`), and guests see the host's.

## Own screens

`ui/players.ui`, `ui/chat.ui` (the lines), `ui/chat_input.ui`, `ui/trade.ui`, `ui/party_hud.ui`
and `ui/boards.ui` in the project take the place of the engine's. What they can show:

- Lists: `social.players`, `social.boards`, `trade.bag`, `trade.mine`, `trade.theirs`.
- Texts: `{chat.lines}`, `{social.me}`, `{social.guild}`, `{social.party}`, `{social.asked}`,
  `{trade.with}`, `{trade.state}`, `{trade.mine_money}`, `{trade.their_money}`.
- Buttons: `does="party_invite players"`, `party_kick`, `party_leave`, `guild_invite`,
  `guild_kick`, `guild_rank`, `guild_leave`, `trade`, `whisper`, `accept`, `decline`,
  `trade_put`, `trade_one`, `trade_back`, `trade_agree`, `trade_close`. `enabled=players.can_party`
  asks whether that is possible with the picked player.

### A line to type into

```
input id=code anchor=center x=0 y=40 w=360 h=48 hint="The code" max=8 focus=1
```

Works in every document that is `modal`. Enter sends **On UI Button** with its id, and **Get UI
Text** says what was entered. `keep=1` leaves the text there, `closes=1` hides the document,
`numbers=1` takes only digits, `does=say` hands the text to the game.

## For scripts

| Node | Function | |
|---|---|---|
| Submit Score | `submit_score` | gives the place, 0 when it is not among the best |
| Get Score | `get_score` | who is at a place |
| Chat Message | `chat_message` | a line from the game, to one player or to all |
| Player Name | `player_name` | |
| Invite Player | `social` | to a party, a guild or a trade |
| Social Action | `social` | what a button of the player screen does |
| Get UI Text | `ui_text` | |

Events: `chat`, `chat.command`, `trade.done`.

In an online game the host decides all of this. A guest is only sent what it may see: its own
party, its own trade, the chat lines meant for it.

The rules: `engine/core/ecs/gameplay_social.h`. The screens: `editor/src/play_social.cpp`.
