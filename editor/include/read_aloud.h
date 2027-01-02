#pragma once

// The menus of a game, read aloud: the voice of the system (Windows' own voices, `spd-say` on
// Linux) says what the pointer or the gamepad is on. For players who cannot read the screen.

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace schizo::editor {

class ReadAloud {
public:
    ~ReadAloud() { stop(); }
    /// Says this now; what was being said ends. `language`: as the files of the texts are called ("de").
    void say(std::string text, const std::string& language);
    /// Silence, and the voice is given back.
    void stop();
    /// What was said last, for the log and for tests.
    const std::string& said() const { return said_; }

private:
    void run();
    std::thread             thread_;       // the voice belongs to it: making one takes a moment
    std::mutex              lock_;
    std::condition_variable wake_;
    std::string             next_, language_, said_;
    bool                    fresh_ = false, over_ = false;
};

}  // namespace schizo::editor
