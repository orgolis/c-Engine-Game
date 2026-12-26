#pragma once
// ============================================================================
// A program asks another one on the same computer, of the same user: one text there,
// one text back. A named pipe on Windows, a Unix socket elsewhere. Nothing of it can be
// reached over the network, and not by a web page as a port on localhost could.
//
// The server answers one request after the other. Its thread only moves the bytes; the
// program takes the request when it suits it, and answers from any thread.
// ============================================================================

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace gws::platform {

/// More than this is no request, and no answer either.
inline constexpr std::size_t kMostLinkBytes = 64u << 20;

class LocalServer {
public:
    LocalServer();
    ~LocalServer();
    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;

    /// `name`: letters, digits, '-' and '_'. `woken` is called in the thread of the server
    /// when a request has come. False when it cannot listen: the name is taken.
    bool open(const std::string& name, std::function<void()> woken = {});
    void close();
    bool is_open() const { return thread_.joinable(); }

    /// The request that waits, once. It has to be answered: whoever asked waits for it, and
    /// so do all the others.
    std::optional<std::string> take();
    void answer(std::string text);
    /// Whether one was taken and not answered yet.
    bool owes_answer() const { return stage_.load(std::memory_order_acquire) == kTaken; }

private:
    enum Stage : int { kNone, kWaiting, kTaken, kAnswered };
    struct Os;
    void serve();
    /// In the thread of the server: gives the request to the program and waits for the answer.
    std::string ask_program(std::string request);

    std::unique_ptr<Os>     os_;
    std::thread             thread_;
    std::function<void()>   woken_;
    std::mutex              mutex_;
    std::condition_variable changed_;
    std::string             text_;
    std::atomic<int>        stage_{kNone};
    std::atomic<bool>       closing_{false};
};

enum class LinkResult { Ok, NobodyThere, Failed, TimedOut };
/// Asks the server of that name and waits for its answer.
LinkResult ask_local(const std::string& name, const std::string& request, std::string& answer, double seconds);
/// Whether there is a server of that name.
bool local_server_there(const std::string& name);

}  // namespace gws::platform
