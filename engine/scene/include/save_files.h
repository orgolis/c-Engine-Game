#pragma once

// ============================================================================
// The files of one save: all of them, or none.
//
// A scene is several files -- the scene itself, its gameplay components, its
// logic graph, the ground of every terrain -- and they only fit each other: the
// gameplay file knows an object by its place in the scene. When one of them
// could not be written and the others were, the next load gave objects their
// neighbour's components, and a crash in the middle of a save left half a scene.
//
// So every file is written under a temporary name beside the old one, and
// commit() puts them in place once all of them are complete. If one cannot be
// written or replaced, nothing on the disk has changed and error() says why.
//
//     SaveFiles files;
//     files.open("north.scene") << ...;
//     files.write("north.scene.terrain_0.r32", {{heights.data(), bytes}});
//     if (!files.commit()) tell(files.error());
//
// The ground of a large terrain is some hundred megabytes, and mostly it is not
// what has changed since the last save. A large file that would come out as this
// program left it on the disk is not written again.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

namespace schizo::scene {

/// `path` in UTF-8. Every path in the engine is: Windows hands them over that
/// way too, because every program says so (cmake/windows/program.manifest).
/// Until 0.9.48 the paths of Windows' file dialogs were in the system's code
/// page, and scenes and projects have them in that form. std::filesystem throws
/// on them, so they are turned into UTF-8 here.
std::string to_utf8(const std::string& path);

/// The file a string names, whichever of the two encodings it is in.
std::filesystem::path disk_path(const std::string& path);

/// The other way round: in UTF-8, with '/' between the folders.
std::string path_text(const std::filesystem::path& path);

/// The next line of a scene, a prefab or a project file: in UTF-8 and without
/// its ending, which is two characters in a file from Windows and one in a file
/// from Linux. False at the end of the file.
bool read_line(std::istream& in, std::string& line);

class SaveFiles {
public:
    struct Bytes { const void* data; std::size_t size; };

    /// `Copy`: files that nobody else writes, a copy for after a crash. One of them can then
    /// be the same file on the disk as one in the copy before, under two names.
    enum class Kind { Original, Copy };

    explicit SaveFiles(Kind kind = Kind::Original) : kind_(kind) {}
    ~SaveFiles();                                     // what was not committed is thrown away
    SaveFiles(const SaveFiles&) = delete;
    SaveFiles& operator=(const SaveFiles&) = delete;

    /// A file written bit by bit; the stream lives until commit(). The first
    /// file opened is put in place last: the scene, whose text names the others.
    std::ofstream& open(const std::string& path, std::ios::openmode mode = std::ios::out);

    /// A whole file at once. Closed at once too: a terrain can have ninety, and
    /// a program can only hold so many open.
    void write(const std::string& path, std::initializer_list<Bytes> parts);

    /// This file is not needed any more (the logic graph is empty): commit()
    /// deletes it.
    void remove(const std::string& path);

    /// Puts every file in place. False when that is not possible: then all of
    /// them are what they were before.
    bool commit();

    /// Why commit() said no: "north.scene.gameplay is write-protected".
    const std::string& error() const { return error_; }

    /// How much write() did not have to write, in bytes.
    std::size_t spared() const { return spared_; }

    /// What a large file holds: two hashes and its size.
    struct Content {
        std::uint64_t a = 0, b = 0;
        std::size_t   size = 0;                       // 0: it was not looked at
        bool operator==(const Content&) const = default;
    };

private:
    struct File {
        std::filesystem::path target, fresh, old;     // the file, the new one, the one to go back to
        std::unique_ptr<std::ofstream> out;
        bool remove = false;                          // delete it instead
        bool same = false;                            // it is there already
        Content content;                              // of a large one
        bool had_old = false;
        std::string problem;                          // why it could not be written
    };

    void finish(File& f);
    bool put_in_place(File& f);
    void put_back(File& f);
    bool fail(const File& f, const std::string& why);

    std::vector<File> files_;
    std::string error_;
    std::size_t spared_ = 0;
    Kind kind_;
};

/// One file, whole or as it was before. Returns why it could not be written; nothing:
/// it is.
std::string write_file(const std::string& path, const std::string& text);

} // namespace schizo::scene
