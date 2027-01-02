#pragma once

// ============================================================
// Looking at a program on another computer
// ============================================================
//
// A game or a dedicated server opens a door (`open`, `--watch`), and the editor's
// Tracking window on another computer connects to it (`Viewer`): what the recorder
// (trace.h) kept there arrives as a capture like any other.
//
// The door is closed unless somebody asks for it, and wants a code. What goes through is
// what stands in a capture (zones, counters, lines of the log), and the only things that
// can be asked for are a capture, recording on or off and counting the GPU's work. It is
// not encrypted: for one's own network, or through a tunnel.
//
// One viewer at a time. When it leaves, recording is as it was before.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace gws::trace { struct Capture; }

namespace gws::watch {

inline constexpr uint16_t kPort = 7788;

/// Open the door. `name`: what the viewer reads ("server on ..."). `port` 0: any free one.
/// An empty `code` makes one up. False: the port is taken.
bool open(const std::string& name, uint16_t port = kPort, std::string code = {});
void close();
uint16_t    port();      // 0: closed
std::string code();

/// `--watch [port]` and `--watch-code <code>`, or GWS_WATCH=<port> and GWS_WATCH_CODE. Says in the log
/// where the door is. Without any of them nothing happens. Call after trace::init_from_env().
void open_from(int argc, char** argv, const std::string& name);

/// The one that looks. Everything here returns at once; the network has a thread of its own.
class Viewer {
public:
    enum class State { Off, Connecting, On };
    struct Status {
        bool   recording = false, gpu_work = false;
        size_t frames = 0, capacity = 0;
    };

    Viewer();
    ~Viewer();
    Viewer(const Viewer&) = delete;
    Viewer& operator=(const Viewer&) = delete;

    /// `address`: "192.168.0.5", "server.local" or with ":port".
    void connect(const std::string& address, const std::string& code);
    void disconnect();

    State       state() const;
    std::string name() const;       // of the program
    std::string problem() const;    // why there is no connection (or "")
    Status      status() const;     // asked for once a second

    void record(bool on);
    void count_gpu(bool on);
    /// Ask for the last `frames` frames (0: all). One is on its way at a time.
    void ask(size_t frames);
    bool waiting() const;
    /// A capture has arrived. `text`: as it would stand in a file.
    bool take(trace::Capture& out, std::string* text = nullptr);

private:
    struct Inside;
    std::shared_ptr<Inside> in_;
};

}  // namespace gws::watch
