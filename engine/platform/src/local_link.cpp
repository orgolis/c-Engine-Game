#include "gws/platform/local_link.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#else
#include "gws/platform/user_dirs.h"
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace gws::platform {
namespace {

using Clock = std::chrono::steady_clock;
constexpr double kMoveBytes = 10.0;     // seconds that a program may take to send or to read one text

int milliseconds_to(Clock::time_point end) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
    return static_cast<int>(left < 0 ? 0 : left > 1000000 ? 1000000 : left);
}
Clock::time_point in_seconds(double s) { return Clock::now() + std::chrono::milliseconds(static_cast<long long>(s * 1000.0)); }

#ifdef _WIN32

using Handle = HANDLE;

std::wstring full_name(const std::string& name) { return L"\\\\.\\pipe\\GameWorldshaper-" + std::wstring(name.begin(), name.end()); }

/// Waits for what has begun on the pipe, or until `stop`.
bool finish(HANDLE pipe, OVERLAPPED& o, HANDLE stop, DWORD ms, DWORD& moved) {
    const HANDLE both[2] = {o.hEvent, stop};
    const DWORD  r = WaitForMultipleObjects(stop ? 2 : 1, both, FALSE, ms);
    if (r != WAIT_OBJECT_0) CancelIoEx(pipe, &o);
    return GetOverlappedResult(pipe, &o, &moved, TRUE) != 0 && r == WAIT_OBJECT_0;
}

/// All `n` bytes, one way or the other.
bool move_bytes(HANDLE pipe, char* data, std::size_t n, bool write, HANDLE stop, Clock::time_point end) {
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = event != nullptr;
    while (ok && n > 0) {
        OVERLAPPED o{};
        o.hEvent = event;
        ResetEvent(event);
        const DWORD part = static_cast<DWORD>(n > (1u << 20) ? (1u << 20) : n);
        DWORD moved = 0;
        const BOOL now = write ? WriteFile(pipe, data, part, nullptr, &o) : ReadFile(pipe, data, part, nullptr, &o);
        ok = (now || GetLastError() == ERROR_IO_PENDING) && finish(pipe, o, stop, static_cast<DWORD>(milliseconds_to(end)), moved) && moved > 0;
        data += moved;
        n -= moved;
    }
    if (event) CloseHandle(event);
    return ok;
}

/// Only for the user who runs this program: not even to be read by others.
PSECURITY_DESCRIPTOR only_this_user() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return nullptr;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> user(size);
    PSECURITY_DESCRIPTOR out = nullptr;
    LPWSTR sid = nullptr;
    if (size > 0 && GetTokenInformation(token, TokenUser, user.data(), size, &size) &&
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid)) {
        const std::wstring rule = L"D:P(A;;GA;;;" + std::wstring(sid) + L")";
        ConvertStringSecurityDescriptorToSecurityDescriptorW(rule.c_str(), SDDL_REVISION_1, &out, nullptr);
        LocalFree(sid);
    }
    CloseHandle(token);
    return out;
}

#else

using Handle = int;

std::string full_name(const std::string& name) {
    const auto dir = user_dir(UserDir::Cache);
    return dir.empty() ? std::string() : (dir / "links" / (name + ".sock")).string();
}

bool address_of(const std::string& name, sockaddr_un& a) {
    const std::string path = full_name(name);
    a = {};
    a.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof a.sun_path) return false;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    return true;
}

/// Waits until the socket can be read or written, or until `stop` can be read.
bool ready(int fd, short what, int stop, int ms) {
    pollfd p[2] = {{fd, what, 0}, {stop, POLLIN, 0}};
    const int n = poll(p, stop >= 0 ? 2 : 1, ms);
    return n > 0 && (stop < 0 || p[1].revents == 0) && p[0].revents != 0;
}

bool move_bytes(int fd, char* data, std::size_t n, bool write, int stop, Clock::time_point end) {
    while (n > 0) {
        if (!ready(fd, write ? POLLOUT : POLLIN, stop, milliseconds_to(end))) return false;
#ifdef MSG_NOSIGNAL
        const ssize_t moved = write ? send(fd, data, n, MSG_NOSIGNAL) : recv(fd, data, n, 0);
#else
        const ssize_t moved = write ? send(fd, data, n, 0) : recv(fd, data, n, 0);
#endif
        if (moved < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (moved <= 0) return false;
        data += moved;
        n -= static_cast<std::size_t>(moved);
    }
    return true;
}

#endif

/// A text with its length in front.
bool send_text(Handle h, const std::string& text, Handle stop, Clock::time_point end) {
    std::uint32_t n = static_cast<std::uint32_t>(text.size());
    char head[4];
    std::memcpy(head, &n, 4);
    return move_bytes(h, head, 4, true, stop, end) && move_bytes(h, const_cast<char*>(text.data()), text.size(), true, stop, end);
}
bool receive_text(Handle h, std::string& text, Handle stop, Clock::time_point end, Clock::time_point rest_end) {
    char head[4];
    std::uint32_t n = 0;
    if (!move_bytes(h, head, 4, false, stop, end)) return false;
    std::memcpy(&n, head, 4);
    if (n > kMostLinkBytes) return false;
    text.resize(n);
    return move_bytes(h, text.data(), n, false, stop, rest_end);
}

bool good_name(const std::string& name) {
    return !name.empty() && name.size() <= 64 &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string::npos;
}

}  // namespace

// ---- the program's side -------------------------------------------------------

LocalServer::~LocalServer() { close(); }

std::optional<std::string> LocalServer::take() {
    if (stage_.load(std::memory_order_acquire) != kWaiting) return std::nullopt;
    std::lock_guard lock(mutex_);
    stage_.store(kTaken, std::memory_order_release);
    return std::move(text_);
}

void LocalServer::answer(std::string text) {
    std::lock_guard lock(mutex_);
    if (stage_.load(std::memory_order_acquire) != kTaken) return;
    text_ = std::move(text);
    stage_.store(kAnswered, std::memory_order_release);
    changed_.notify_all();
}

std::string LocalServer::ask_program(std::string request) {
    {
        std::lock_guard lock(mutex_);
        text_ = std::move(request);
        stage_.store(kWaiting, std::memory_order_release);
    }
    if (woken_) woken_();
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return closing_.load() || stage_.load() == kAnswered; });
    std::string out = stage_.load() == kAnswered ? std::move(text_) : std::string();
    text_.clear();
    stage_.store(kNone, std::memory_order_release);
    return out;
}

#ifdef _WIN32

struct LocalServer::Os {
    HANDLE pipe = INVALID_HANDLE_VALUE, stop = nullptr;
    ~Os() {
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        if (stop) CloseHandle(stop);
    }
};

bool LocalServer::open(const std::string& name, std::function<void()> woken) {
    close();
    if (!good_name(name)) return false;
    auto os = std::make_unique<Os>();
    PSECURITY_DESCRIPTOR rule = only_this_user();
    if (!rule) return false;
    SECURITY_ATTRIBUTES who{sizeof who, rule, FALSE};
    os->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    os->pipe = CreateNamedPipeW(full_name(name).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 16, 1 << 16, 0, &who);
    LocalFree(rule);
    if (os->pipe == INVALID_HANDLE_VALUE || !os->stop) return false;
    os_ = std::move(os);
    woken_ = std::move(woken);
    closing_ = false;
    thread_ = std::thread([this] { serve(); });
    return true;
}

void LocalServer::close() {
    if (!thread_.joinable()) return;
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
        changed_.notify_all();
    }
    SetEvent(os_->stop);
    thread_.join();
    os_.reset();
}

void LocalServer::serve() {
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    while (event && !closing_) {
        OVERLAPPED o{};
        o.hEvent = event;
        ResetEvent(event);
        DWORD moved = 0;
        bool there = ConnectNamedPipe(os_->pipe, &o) != 0;
        if (!there) {
            const DWORD e = GetLastError();
            there = e == ERROR_PIPE_CONNECTED || (e == ERROR_IO_PENDING && finish(os_->pipe, o, os_->stop, INFINITE, moved));
            if (!there && e != ERROR_IO_PENDING && e != ERROR_NO_DATA) Sleep(50);
        }
        if (there) {
            std::string text;
            const auto end = in_seconds(kMoveBytes);
            if (receive_text(os_->pipe, text, os_->stop, end, end)) {
                text = ask_program(std::move(text));
                if (send_text(os_->pipe, text, os_->stop, in_seconds(kMoveBytes))) {
                    // Until the other side has read it: disconnecting throws away what it has not.
                    char last = 0;
                    move_bytes(os_->pipe, &last, 1, false, os_->stop, in_seconds(kMoveBytes));
                }
            }
        }
        DisconnectNamedPipe(os_->pipe);
    }
    if (event) CloseHandle(event);
}

bool local_server_there(const std::string& name) {
    if (!good_name(name)) return false;
    return WaitNamedPipeW(full_name(name).c_str(), 1) || GetLastError() == ERROR_SEM_TIMEOUT;
}

LinkResult ask_local(const std::string& name, const std::string& request, std::string& answer, double seconds) {
    if (!good_name(name) || request.size() > kMostLinkBytes) return LinkResult::Failed;
    const auto end = in_seconds(seconds);
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (;;) {
        pipe = CreateFileW(full_name(name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND) return LinkResult::NobodyThere;
        if (e != ERROR_PIPE_BUSY) return LinkResult::Failed;
        const int left = milliseconds_to(end);         // it is answering somebody else
        if (left == 0) return LinkResult::TimedOut;
        WaitNamedPipeW(full_name(name).c_str(), static_cast<DWORD>(left));
    }
    const bool ok = send_text(pipe, request, nullptr, in_seconds(kMoveBytes)) &&
                    receive_text(pipe, answer, nullptr, end, end + std::chrono::seconds(10));
    CloseHandle(pipe);
    return ok ? LinkResult::Ok : milliseconds_to(end) == 0 ? LinkResult::TimedOut : LinkResult::Failed;
}

#else

struct LocalServer::Os {
    int listening = -1, stop[2] = {-1, -1};
    std::string path;
    ~Os() {
        if (listening >= 0) { ::close(listening); ::unlink(path.c_str()); }
        for (const int s : stop) if (s >= 0) ::close(s);
    }
};

bool LocalServer::open(const std::string& name, std::function<void()> woken) {
    close();
    sockaddr_un a;
    if (!good_name(name) || !address_of(name, a) || local_server_there(name)) return false;
    std::error_code ec;
    const auto folder = std::filesystem::path(a.sun_path).parent_path();
    std::filesystem::create_directories(folder, ec);
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all, ec);   // only for this user
    if (ec) return false;
    ::unlink(a.sun_path);                                                          // of one that went down
    auto os = std::make_unique<Os>();
    if (::pipe(os->stop) != 0) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 || ::chmod(a.sun_path, 0600) != 0 || ::listen(fd, 8) != 0) {
        ::close(fd);
        return false;
    }
    os->listening = fd;
    os->path = a.sun_path;
    os_ = std::move(os);
    woken_ = std::move(woken);
    closing_ = false;
    thread_ = std::thread([this] { serve(); });
    return true;
}

void LocalServer::close() {
    if (!thread_.joinable()) return;
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
        changed_.notify_all();
    }
    const char one = 1;
    [[maybe_unused]] const ssize_t n = ::write(os_->stop[1], &one, 1);
    thread_.join();
    os_.reset();
}

void LocalServer::serve() {
    while (!closing_) {
        if (!ready(os_->listening, POLLIN, os_->stop[0], -1)) continue;
        const int fd = ::accept(os_->listening, nullptr, nullptr);
        if (fd < 0) continue;
        std::string text;
        const auto end = in_seconds(kMoveBytes);
        if (receive_text(fd, text, os_->stop[0], end, end)) {
            text = ask_program(std::move(text));
            send_text(fd, text, os_->stop[0], in_seconds(kMoveBytes));
        }
        ::close(fd);
    }
}

bool local_server_there(const std::string& name) {
    sockaddr_un a;
    if (!good_name(name) || !address_of(name, a)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    const bool there = ::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
    ::close(fd);
    return there;
}

LinkResult ask_local(const std::string& name, const std::string& request, std::string& answer, double seconds) {
    sockaddr_un a;
    if (!good_name(name) || !address_of(name, a) || request.size() > kMostLinkBytes) return LinkResult::Failed;
    const auto end = in_seconds(seconds);
    const int  fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return LinkResult::Failed;
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) { ::close(fd); return LinkResult::NobodyThere; }
    const bool ok = send_text(fd, request, -1, in_seconds(kMoveBytes)) && receive_text(fd, answer, -1, end, end + std::chrono::seconds(10));
    ::close(fd);
    return ok ? LinkResult::Ok : milliseconds_to(end) == 0 ? LinkResult::TimedOut : LinkResult::Failed;
}

#endif

LocalServer::LocalServer() = default;

}  // namespace gws::platform
