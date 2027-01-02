# Sounds and music

An object makes a sound with an **Audio Source**: a file, its volume, pitch and
radius, whether it loops, whether it is heard from its place (**Spatial**) and
which bus of the mixer it plays on. **Play on Start** starts it with the game; a
script starts and stops it. An **Audio Listener** says where the ears are;
without one it is the camera.

The files are **WAV** and **MP3**. FLAC and OGG cannot be read.

## Long files

A sound of up to ten seconds is decoded into memory when it is first played.
Anything longer stays in its file: only its first half second is in memory, and a
thread of its own decodes the rest while it plays, one second ahead. Four minutes
of stereo take about 0.6 MB this way and not 85.

You do not have to choose, and it sounds the same, sample for sample: looping,
pitch, position, several voices of the same file at once.

- **Too slow a disk** is heard as a moment of silence. The music then goes on
  where it would have been, so it stays in time with the game. The log names the
  file and counts the silence: `was not decoded in time`.
- **The file can be replaced** while it plays. The voice goes on with the new one
  after a second, at the same place; the next voice starts with it. A file that is
  gone for more than ten seconds ends the voice. A short sound is read once and
  stays as it was until the next start.
- **Every voice** of a long file has a decoder and about 450 KB of its own. For a
  sound that plays many times at once, use a short file.

## The mixer

**View > Audio Mixer** shows the **buses**: channels that sounds are sorted into. There are Music, SFX, UI,
Voice and Ambience, all below Master; **Add Bus** makes more. Each Audio Source says which one it plays on.

- The fader makes all sounds of the bus louder or quieter, **M** switches it off, **S** lets you hear only this one while
  you work (and **Clear solo** ends that).
- The list below the name says where a bus goes. A bus *Footsteps* that goes to *SFX* gets quieter with SFX as well.
- The bar beside the fader is how loud it is right now.

The layout is the project's (`audio_buses.txt` in its folder, saved when you let go of a fader) and goes into the
exported game.

**The player's own volumes** are settings of the game ([GAME_UI.md](GAME_UI.md#controls-and-settings)): `volume` for
everything, and one per bus with its name in small letters, `volume_music`, `volume_sfx`, `volume_voice`, for your own bus
*Boss Fight* `volume_boss_fight`. They come on top of your faders and are kept with the player's other choices.

## Other languages and subtitles

Beside a sound may lie the same one spoken in another language, and what is said in it:

```
assets/voice/hello.wav       the sound everything names
assets/voice/hello.srt       its lines
assets/voice/hello.de.wav    in German
assets/voice/hello.de.srt
```

Nothing has to be set: when the player's language (the setting `language`) is `de`, the
German file plays wherever `hello.wav` is asked for. Without one it is the first file, and its
lines are still shown in German if `hello.de.srt` is there.

The `.srt` file is the usual one, which every program for subtitles writes (`.vtt` lines work
as well): a time and the words, which may be `{text.<name>}` and have the marks of
any text of a game. They are shown below the view while the sound plays and can be heard:
not for a sound with a place that is further away than its radius. The player switches them off
with the setting `subtitles`.

## In C++

`AudioEngine::load_file(path)` decides by the length. A long clip has `frames()`
but no `samples`; pass `load_file(path, true)` if you need them all. The parts
are in `engine/core/audio`: `sound_file` opens and decodes, `stream_feeder` is the
thread, `mixer` only reads what is ready and never waits. `audio_check` compares
the two ways with each other.
