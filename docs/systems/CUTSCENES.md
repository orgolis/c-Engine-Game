# Cutscenes

A cutscene is a `.seq` file: objects that move, cameras, events, sounds and captions over
time. It is made in the Timeline (**View > Timeline**) and played in a game by a node or a
script function.

## Making one

1. **Asset Browser > New > Sequence (.seq)**, and open it.
2. Select an object, move the playhead, put the object where it should be then, and press
   **Key place and turn**. Two keys are a movement; the curve below the track's name shapes it.
3. Cameras are objects of the scene: an empty one is enough, a **Camera** component gives it a
   field of view. Select it and press **Camera** at the time its picture begins. It can have
   keys of its own, so it travels.
4. **through its cameras** shows the picture the game will show while you move the playhead.
5. **Stop** puts the objects back where they stood in the scene.

What can be put at the playhead:

| Cue | What it does |
|---|---|
| Camera | the selected object's picture from here on; in so many seconds, 0 cuts. **Player's camera** gives it back |
| Event | sends a gameplay event to graphs and scripts; the selected object is its target |
| Sound | a sound file, from the selected object, or everywhere when none is selected |
| Caption | words at the bottom of the picture for so many seconds. `{text.name}` takes them from the game's language |
| Dark, Light | the picture turns black, and comes back |

## Playing it

- In a graph: **Play Cutscene** with the file, `assets/intro.seq`. In Python `engine.play_cutscene("assets/intro.seq")`,
  in C++ `play_cutscene`. **Skip Cutscene** ends it, **Cutscene Plays** asks.
- The events `cutscene.begin` and `cutscene.end` say when. The value of `cutscene.end` is 1 when it was skipped.
- **holds the player**: the player stands still and cannot be hurt meanwhile, and the game's own display steps back.
  The rest of the game goes on. Switch it off for a door that opens while one walks about.
- **can be skipped**: holding the key for *interact* (E) for a moment ends it. Every object
  then stands where the cutscene would have left it, and every event is sent, so nothing is missed.
- In an online game the host runs it and everybody sees it; the host can skip it.

## Good to know

- Objects are known by their permanent ID. One that is not in the scene is left out.
- A large world is loaded round the player. A camera far away from them sees what is loaded.
- Enemies and other agents move by their own will; let an event tell them what to do.
