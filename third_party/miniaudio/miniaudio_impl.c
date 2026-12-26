// The single translation unit that compiles the miniaudio implementation.
// Consumers include "miniaudio.h" for DECLARATIONS only (they must NOT define
// MINIAUDIO_IMPLEMENTATION), and link the `miniaudio` static lib built here.
//
// This miniaudio does not bring its decoders along: it opens a WAV or an MP3 only if
// dr_wav.h and dr_mp3.h were included before it, and without them every file fails.
// TinyUSDZ has both. Everything of theirs is static here, so that it cannot meet
// another copy in the same program.
#define DRWAV_API     static
#define DRWAV_PRIVATE static
#define DR_WAV_IMPLEMENTATION
#include "../tinyusdz/src/external/dr_wav.h"
#define DRMP3_API     static
#define DRMP3_PRIVATE static
#define DR_MP3_IMPLEMENTATION
#include "../tinyusdz/src/external/dr_mp3.h"

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
