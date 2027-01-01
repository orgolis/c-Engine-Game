# Dialogue

Conversations are text files: what somebody says, what the player can answer, and what comes
of it. Lines and answers can depend on flags, items and quests. The screen belongs to it; no
script is needed.

## The quickest way

1. **Content Browser > New > Gameplay > Dialogue**, fill in the form.
2. Give the person in the scene the component **Talker** and choose the dialogue.
3. Play, go there, press **E**.

## The file

`assets/gameplay/dialogues/farmer.dialogue`:

```
dialogue farmer
  name Old farmer
  line back
    if quest wolves done
    says You did it! Take what you like.
  line hello
    says The wolves are back. Will you help?
    sound assets/audio/farmer_hello.wav
  choice hello
    says I will.
    does quest wolves, flag farmer.met
    to thanks
  choice hello
    says Show me what you sell.
    does trade
  choice hello
    says Not today.
  line thanks
    says Come back when it is done.
end
```

- The talk begins with the **first line whose `if` holds**. What is said only later comes first
  in the file, the ordinary greeting after it.
- After a line come the **choices with its name**. Without any it goes on with `to`; without
  that it ends.
- `to` can name several lines with a space between them: the first one that can be said.

| Line | In | What it is |
|---|---|---|
| `name` | dialogue | Who it is, over the text. |
| `line <id>` | dialogue | Something that is said. |
| `choice <line>` | dialogue | An answer to that line. |
| `says` | both | The text. `{text.farmer_hello}` takes it from the project's languages (`texts/en.txt`). |
| `speaker` | line | Somebody else says this one. |
| `sound` | line | A `.wav`, `.mp3` or `.flac` that plays with it. The next line stops it. |
| `if` | both | Only when this holds. |
| `grey` | choice | While `if` does not hold it is shown grey instead of not at all. |
| `does` | both | What happens: for a line when it is said, for a choice when it is taken. |
| `to` | both | Where it goes on. |

### `if`

Several with a comma between them: all have to hold. `not` in front means the opposite.

| | Holds when |
|---|---|
| `flag farmer.met` | the world flag is set; `flag wolves 3`: is at least 3 |
| `item key 2` | the player has two of them |
| `quest wolves` | they have taken it, done or not; `open`: under way, `done`: done, `new`: it can be taken now |
| `tag guild.smith` | they have the tag |
| `level 5`, `money 100` | they have at least that |
| `faction village 20` | their reputation there is at least that |

### `does`

| | |
|---|---|
| `quest wolves` | begins a quest |
| `flag farmer.met` | sets a world flag to 1; `flag wolves 3` to 3, `flag wolves +1` one more |
| `give potion 2`, `take key` | items. An answer that takes something is only open to who has it. |
| `money 50`, `money -50`, `xp 100` | |
| `tag guild.smith`, `untag guild.smith` | |
| `faction village 5` | changes their reputation |
| `event gate.open` | sends a gameplay event: a door, a script or a quest's goal can wait for it. Words after it are its param. |
| `trade` | opens the shop, the station or the chest of who they talk to |

When a file names a line, a quest or an item that does not exist, or a word that is none, the
Console says so as soon as the file is read.

## On the screen

`ui/talk.ui` comes up by itself and closes at the end, with its button, or when the player walks
away. A file of that name in the project takes its place. It can use `{talk.name}`,
`{talk.text}` and the list `talk.answers`; a list with `does=talk` takes the answer that is
clicked:

```
list id=answers bind=talk.answers does=talk columns="name=" ...
```

`does` on a list works for everything a button can do: a click on a line does it at once.

## Nodes and scripts

| Node | Python | |
|---|---|---|
| **Start Dialogue** | `engine.start_talk(e, other, "farmer")` | Without a dialogue: what the other one's Talker has to say. |
| **End Dialogue** | `engine.end_talk(e)` | |
| **Get Dialogue Line** | `engine.talk_line(e)` | `farmer.hello` while they talk, else empty. |

Events: `talk.start` and `talk.end` with the dialogue, `talk.line` with `farmer.hello`,
`talk.answer` with `farmer.hello.0` (the place of the choice in the file, from 0).

## In an online game

The host runs every talk: what an answer needs is checked there, and what it does happens there.
A guest sees their own talk; several players can talk to the same person.

## Not yet

- Cameras and animations for a talk come with cutscenes ([GAM-5]); until then a script can
  wait for `talk.line`.
- Text over the view while the game goes on (subtitles) belongs to the texts ([UI-2]).
