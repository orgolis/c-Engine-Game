#pragma once

#include <filesystem>
#include <system_error>

namespace gws::platform {

/// Copies `from` to `to`, over a file that is already there. The old one stays until the new
/// one is complete. False with `ec` set when it did not work.
///
/// std::filesystem::copy_file with overwrite_existing does not do it on Windows with MinGW's
/// library (GCC 13): it takes any two files for the same one, says "File exists" and leaves
/// the old one.
inline bool copy_over(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& ec) {
    namespace fs = std::filesystem;
    fs::path fresh = to;
    fresh += ".copying";
    std::error_code ignored;
    fs::remove(fresh, ignored);
    if (!fs::copy_file(from, fresh, ec) || ec) return false;
    fs::rename(fresh, to, ec);
    if (!ec) return true;
    fs::remove(fresh, ignored);
    return false;
}

}  // namespace gws::platform
