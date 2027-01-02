#pragma once

// ============================================================================
// PlayTape -- what a Play got from outside, frame by frame, so that it can be
// played again exactly (DBG-1).
// ============================================================================
//
// The simulation is the same every time it gets the same: the length of each frame,
// what was pressed, where the mouse went, whether the game had the keyboard and the
// mouse, and the number that chance starts from. That is what a tape
// holds, and nothing of what came of it. Once a second it also holds a sum of the
// world: where a replay has another one, something has been forgotten here.
//
// A tape is a file: a few lines of text about the run (TapeHead), then the frames, a few
// bytes each. Ten minutes are one or two megabytes. One that ends in the middle of a frame,
// because the game crashed, is good up to there.

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <map>
#include <string>
#include <vector>

namespace schizo::playtest {

/// What was so when Play began.
struct TapeHead {
    std::string engine;                          // the version that made it
    std::string scene;                           // the scene's file; texts["scene"] is how it stood then
    std::uint64_t seed = 1;                      // where chance starts
    std::map<std::string, std::string> settings; // what else a run goes by: keys, sensitivity, the game mode
    std::map<std::string, std::uint64_t> files;  // files too large to keep here, and a sum of each
    std::map<std::string, std::string> texts;    // whole files as they were: the scene, its gameplay, what the player had saved
};

/// A gamepad as it was: only when one is in use.
struct TapePad {
    std::uint32_t buttons = 0;
    float axes[6] = {};                          // left x y, right x y, both triggers
    bool operator==(const TapePad&) const = default;
};

/// The sum of the world at the end of a frame, in parts: which one differs says where to look.
struct TapeSum {
    std::uint64_t places = 0, rules = 0, chance = 0;
    bool operator==(const TapeSum&) const = default;
};

struct TapeFrame {
    float dt = 0.0f;
    std::vector<std::uint16_t> down;             // keys and mouse buttons, smallest first
    float look[2] = {}, script_look[2] = {};     // how far the mouse went, for the camera and for scripts
    float wheel = 0.0f;
    std::uint8_t is = 0;                         // Is: what was so in this frame
    TapePad pad;
    // The documents of the game (menus, text fields):
    float view[2] = {}, pointer[2] = {};         // the size of the view, and the mouse in it
    float menu_wheel = 0.0f;
    std::uint8_t keys = 0;                       // UiKey: pressed this frame, repeats included (Enter: held)
    std::vector<std::uint32_t> typed;            // letters, what was pasted too
    bool    summed = false;
    TapeSum sum;

    enum Is : std::uint8_t {
        Focused = 1,                             // the keys go to the game
        HasMouse = 2,                            // the game has the mouse, and not the editor
        OverView = 8,                            // the pointer is over the view, for the menus
        MouseMoved = 16, EscapeTapped = 32,
        AllThere = 64,                           // nothing is being loaded (the next scene waits for that)
        UiListens = 128
    };
    enum UiKey : std::uint8_t { Click = 1, Release = 2, Enter = 4, Escape = 8, Tab = 16, Erase = 32 };
    bool operator==(const TapeFrame&) const = default;
};

/// Writes frames one after the other. Each only says what is not as in the one before.
class TapeWriter {
public:
    explicit TapeWriter(std::ostream& out) : out_(out) {}
    void head(const TapeHead& head);
    void frame(const TapeFrame& f);
    bool good() const;
private:
    std::ostream& out_;
    TapeFrame     last_;
    std::string   bytes_;
};

class TapeReader {
public:
    explicit TapeReader(std::istream& in) : in_(in) {}
    /// False: not a tape, or one of another form; `error` says which.
    bool head(TapeHead& head, std::string& error);
    /// False: no more.
    bool frame(TapeFrame& f);
private:
    std::istream& in_;
    TapeFrame     last_;
};

/// A sum of bytes: the same for the same bytes, on every computer.
class Sum {
public:
    void add(const void* data, std::size_t bytes);
    void add(std::uint64_t v) { h_ = mix(h_ ^ v); }
    void add(const std::string& s) { add(s.size()); add(s.data(), s.size()); }
    std::uint64_t value() const { return h_; }
private:
    static std::uint64_t mix(std::uint64_t x) { x ^= x >> 32; x *= 0xd6e8feb86659fd93ull; x ^= x >> 32; x *= 0xd6e8feb86659fd93ull; return x ^ (x >> 32); }
    std::uint64_t h_ = 0x9e3779b97f4a7c15ull;
};

}  // namespace schizo::playtest
