#pragma once

// ====================
// Sound files
// ====================
//
// Opens a sound file for reading. The one place that decodes, for sounds in memory and
// for long ones. miniaudio stays inside the .cpp.

#include "audio/long_sound.h"

#include <cstdint>
#include <memory>
#include <string>

namespace gws::audio {

/// What tells a file apart from the one that was at its place before.
struct FileStamp {
    uint64_t size = 0;
    uint64_t time = 0;      // of the last write
    bool operator==(const FileStamp& o) const { return size == o.size && time == o.time; }
    bool operator!=(const FileStamp& o) const { return !(*this == o); }
};

/// Of the file that is at `path` now; all zero if there is none.
FileStamp stamp_of(const std::string& path);

/// The same file as `path`, wherever the current folder is later. A long sound opens its
/// file again and again.
std::string whole_path(const std::string& path);

/// Opens a WAV or MP3 (UTF-8 path). Null if it is not one. The samples come as float,
/// with `channels` and `sample_rate`; 0 = as in the file.
std::unique_ptr<SampleReader> open_sound_file(const std::string& path, uint32_t channels = 0,
                                              uint32_t sample_rate = 0, FileStamp* stamp = nullptr);

}  // namespace gws::audio
