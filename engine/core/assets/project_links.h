// What the files of a project say about each other: which file names which, which names lead
// nowhere, and which files nothing names any more.
//
// Used by `gws validate`, by the export and by the editor's window "Check Project". Standard
// library only, nothing is loaded: it reads text, so it is fast and runs without a graphics card.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace gws::assets {

/// A place in a file that names another file.
struct Mention {
    enum class State : uint8_t {
        Found,
        Missing,       // no such file
        OtherCase,     // found, but written with other capitals: fails on Linux
        Outside,       // a place on this computer, not in the project
    };
    std::string file;      // who names it, from the project's folder, '/'
    int         line = 0;
    std::string path;      // what it names, as written
    State       state = State::Found;
    bool        in_script = false;   // the text of a script: it may be put together while it runs
};

struct UnusedFile {
    std::string file;
    uint64_t    bytes = 0;
};

struct ProjectLinks {
    std::vector<Mention>    broken;    // every one that is not Found, in the order of the files
    std::vector<UnusedFile> unused;    // largest first
    size_t files = 0;                  // looked through
    size_t mentions = 0;               // files named in them
};

struct LinkOptions {
    /// Places besides the project where a file may be (the engine's own content).
    std::vector<std::filesystem::path> also;
    /// True leaves a file or a folder out, as if it was not there; "" never comes.
    std::function<bool(const std::string& rel, bool folder)> skip;
};

/// The files a text names, `kind` being its file ending with the dot (".scene"). States are not
/// decided: everything that looks like a file is listed, longest reading first in `path`.
std::vector<Mention> mentions_in(const std::string& text, const std::string& kind);

ProjectLinks check_links(const std::filesystem::path& project, const LinkOptions& options = {});

/// "scenes/a.scene, line 12: assets/gone.png is missing"
std::string in_words(const Mention& m);

}  // namespace gws::assets
