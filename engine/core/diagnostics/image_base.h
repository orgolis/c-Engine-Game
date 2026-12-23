#pragma once

// ============================================================================
// Where an .exe or .dll wanted to be loaded
// ============================================================================
//
// addr2line and gdb count from the base address that is written in the file
// (0x140000000 for our programs). Windows loads the program somewhere else and
// overwrites that field in the loaded image, so it has to be read from the
// file. A tool gets (address - where the image is) + this.

#include <cstdint>
#include <fstream>
#include <string>

#if defined(_WIN32)
#  include <windows.h>
#endif

namespace gws::diag {

/// The base address written in the file, 0 when it cannot be read.
inline uint64_t preferred_image_base(const std::string& path) {
#if defined(_WIN32)
    std::ifstream f(path, std::ios::binary);
    if (!f) return 0;
    IMAGE_DOS_HEADER dos{};
    f.read(reinterpret_cast<char*>(&dos), sizeof dos);
    if (!f || dos.e_magic != IMAGE_DOS_SIGNATURE) return 0;
    f.seekg(dos.e_lfanew);
    IMAGE_NT_HEADERS64 nt{};
    f.read(reinterpret_cast<char*>(&nt), sizeof nt);
    if (!f || nt.Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt.OptionalHeader.ImageBase;
#else
    (void)path;
    return 0;
#endif
}

}  // namespace gws::diag
