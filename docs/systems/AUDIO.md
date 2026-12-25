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

## In C++

`AudioEngine::load_file(path)` decides by the length. A long clip has `frames()`
but no `samples`; pass `load_file(path, true)` if you need them all. The parts
are in `engine/core/audio`: `sound_file` opens and decodes, `stream_feeder` is the
thread, `mixer` only reads what is ready and never waits. `audio_check` compares
the two ways with each other.
