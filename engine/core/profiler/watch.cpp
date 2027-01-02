#include "watch.h"

#include "capture.h"
#include "compression/compression.h"
#include "live_switches.h"
#include "trace.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <csignal>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace gws::watch {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNone = INVALID_SOCKET;
void shut(Socket s) { closesocket(s); }
bool network() {
    static const bool ok = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    return ok;
}
#else
using Socket = int;
constexpr Socket kNone = -1;
void shut(Socket s) { ::close(s); }
bool network() { return true; }
#endif

constexpr int    kLine = 512;                  // the longest line either side sends
constexpr size_t kMost = size_t(1) << 30;      // a capture, unpacked
constexpr const char* kHello = "GWSWATCH 1 ";

void patience(Socket s, int ms) {
#ifdef _WIN32
    const DWORD t = static_cast<DWORD>(ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
#else
    const timeval t{ms / 1000, (ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
#endif
    const int now = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&now), sizeof now);
}

/// Something to read on `a` or `b` (kNone: only `a`) within `ms`: 1, 2, 3 for both, 0 for none.
int readable(Socket a, Socket b, int ms) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(a, &set);
    if (b != kNone) FD_SET(b, &set);
    timeval t{ms / 1000, (ms % 1000) * 1000};
    const int most = static_cast<int>(b != kNone ? std::max(a, b) : a) + 1;
    if (select(most, &set, nullptr, nullptr, &t) <= 0) return 0;
    return (FD_ISSET(a, &set) ? 1 : 0) + (b != kNone && FD_ISSET(b, &set) ? 2 : 0);
}

bool put(Socket s, const void* data, size_t n) {
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL;      // the other side has gone: an error, not a signal
#else
    constexpr int flags = 0;
#endif
    const char* p = static_cast<const char*>(data);
    while (n > 0) {
        const auto k = send(s, p, static_cast<int>(std::min<size_t>(n, 1u << 20)), flags);
        if (k <= 0) return false;
        p += k;
        n -= static_cast<size_t>(k);
    }
    return true;
}
bool put(Socket s, const std::string& line) { return put(s, line.data(), line.size()); }

bool get(Socket s, void* data, size_t n) {
    char* p = static_cast<char*>(data);
    while (n > 0) {
        const auto k = recv(s, p, static_cast<int>(std::min<size_t>(n, 1u << 20)), 0);
        if (k <= 0) return false;
        p += k;
        n -= static_cast<size_t>(k);
    }
    return true;
}
/// One line, without its end. Byte by byte: lines are short and rare, and what follows one stays unread.
bool get_line(Socket s, std::string& line) {
    line.clear();
    for (char c = 0; static_cast<int>(line.size()) < kLine; line += c) {
        if (!get(s, &c, 1)) return false;
        if (c == '\n') return true;
    }
    return false;
}

std::string one_line(std::string text) {
    for (char& c : text) if (static_cast<unsigned char>(c) < 32) c = ' ';
    if (text.size() > 200) text.resize(200);
    return text;
}

// ---- The door -----------------------------------------------------------------------------------

struct Door {
    std::mutex        m;                 // open and close
    std::thread       thread;
    std::atomic<bool> stop{false};
    std::atomic<int>  at{0};
    std::string       name, code;
    Socket            listening = kNone;
    ~Door() { end(); }
    void end() {
        stop = true;
        if (thread.joinable()) thread.join();
        if (listening != kNone) shut(std::exchange(listening, kNone));
        at = 0;
    }
};
Door& door() { static Door d; return d; }

/// What the viewer asks for, until it leaves. Another one who knocks meanwhile is told so.
void serve(Door& d, Socket s) {
    for (auto heard = std::chrono::steady_clock::now(); !d.stop;) {
        const int what = readable(s, d.listening, 200);
        if (what & 2) {
            const Socket other = accept(d.listening, nullptr, nullptr);
            if (other != kNone) {
                patience(other, 1000);
                std::string hello;
                get_line(other, hello);      // (closed with something unread, it would never get the answer)
                put(other, "NO somebody else is looking at it\n");
                shut(other);
            }
        }
        if (!(what & 1)) {
            if (std::chrono::steady_clock::now() - heard > std::chrono::seconds(30)) return;      // it is gone
            continue;
        }
        heard = std::chrono::steady_clock::now();
        std::string line;
        if (!get_line(s, line)) return;
        char word[16] = "";
        unsigned long long n = 0;
        std::sscanf(line.c_str(), "%15s %llu", word, &n);
        if (!std::strcmp(word, "RECORD")) {
            trace::set_enabled(n != 0);
        } else if (!std::strcmp(word, "COUNTGPU")) {
            live::set(live::GpuStats, n != 0);
        } else if (!std::strcmp(word, "STATUS")) {
            char b[96];
            std::snprintf(b, sizeof b, "STATUS %d %d %zu %zu\n", trace::enabled() ? 1 : 0, live::on(live::GpuStats) ? 1 : 0,
                          trace::frames_recorded(), trace::capacity());
            if (!put(s, b)) return;
        } else if (!std::strcmp(word, "CAPTURE")) {
            const std::string text = trace::text(static_cast<size_t>(n));
            const std::vector<uint8_t> packed = text.empty() ? std::vector<uint8_t>{} : compress::compress(compress::Codec::Zstd, text.data(), text.size(), 1);
            char b[64];
            std::snprintf(b, sizeof b, "DATA %zu %zu\n", packed.empty() ? size_t(0) : text.size(), packed.size());
            if (!put(s, b) || !put(s, packed.data(), packed.size())) return;
        } else if (!std::strcmp(word, "BYE")) {
            return;
        }
    }
}

void wait_for_viewers(Door& d) {
    while (!d.stop) {
        if (!readable(d.listening, kNone, 200)) continue;
        const Socket s = accept(d.listening, nullptr, nullptr);
        if (s == kNone) continue;
        patience(s, 5000);
        std::string hello;
        if (!get_line(s, hello) || hello.rfind(kHello, 0) != 0) {
            shut(s);
        } else if (hello.substr(std::strlen(kHello)) != d.code) {
            std::this_thread::sleep_for(std::chrono::seconds(1));      // trying them all takes days
            put(s, "NO the code is wrong\n");
            shut(s);
            spdlog::warn("[watch] somebody tried a wrong code");
        } else {
            const bool recorded = trace::enabled(), counted = live::on(live::GpuStats);
            if (put(s, "OK " + one_line(d.name) + "\n")) {
                spdlog::info("[watch] an editor is looking at this program");
                patience(s, 20000);      // a capture over a slow line
                serve(d, s);
                spdlog::info("[watch] it has left");
            }
            shut(s);
            trace::set_enabled(recorded);
            live::set(live::GpuStats, counted);
        }
    }
}

}  // namespace

bool open(const std::string& name, uint16_t port, std::string code) {
    Door& d = door();
    std::lock_guard<std::mutex> lk(d.m);
    d.end();
    if (!network()) return false;
    const Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kNone) return false;
#ifndef _WIN32
    const int again = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &again, sizeof again);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(s, 4) != 0) { shut(s); return false; }
    socklen_t size = sizeof a;
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &size);
    if (code.empty()) {
        std::random_device any;
        char b[16];
        std::snprintf(b, sizeof b, "%06u", static_cast<unsigned>(any() % 1000000u));
        code = b;
    }
    d.name = name;
    d.code = one_line(std::move(code));
    d.listening = s;
    d.at = ntohs(a.sin_port);
    d.stop = false;
    d.thread = std::thread([&d] { wait_for_viewers(d); });
    return true;
}

void close() {
    Door& d = door();
    std::lock_guard<std::mutex> lk(d.m);
    d.end();
}

uint16_t port() { return static_cast<uint16_t>(door().at.load()); }

std::string code() {
    Door& d = door();
    std::lock_guard<std::mutex> lk(d.m);
    return d.at ? d.code : std::string();
}

void open_from(int argc, char** argv, const std::string& name) {
    bool        wanted = false;
    int         at = kPort;
    std::string secret;
    if (const char* v = std::getenv("GWS_WATCH"); v && *v) {
        wanted = true;
        if (std::atoi(v) > 1) at = std::atoi(v);
    }
    if (const char* v = std::getenv("GWS_WATCH_CODE")) secret = v;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--watch")) {
            wanted = true;
            if (i + 1 < argc && std::atoi(argv[i + 1]) > 0) at = std::atoi(argv[++i]);
        } else if (!std::strcmp(argv[i], "--watch-code") && i + 1 < argc) {
            secret = argv[++i];
        }
    }
    if (!wanted) return;
    if (at > 65535 || !open(name, static_cast<uint16_t>(at), secret)) {
        spdlog::error("[watch] port {} cannot be used; choose another: --watch <port>", at);
        return;
    }
    spdlog::info("[watch] this program can be looked at from another computer: View > Tracking > Another computer, port {}, code {}", port(), code());
}

// ---- The one that looks -------------------------------------------------------------------------

struct Viewer::Inside {
    mutable std::mutex      m;
    State                   state = State::Off;
    std::string             name, problem;
    Status                  status;
    std::deque<std::string> orders;
    bool                    waiting = false, arrived = false;
    trace::Capture          capture;
    std::string             text;
    std::atomic<bool>       stop{false};

    void gone(const std::string& why) {
        std::lock_guard<std::mutex> lk(m);
        if (stop) return;
        state = State::Off;
        problem = why;
        waiting = false;
        orders.clear();
    }
};

namespace {

Socket reach(const std::string& host, const std::string& port, const std::atomic<bool>& stop, std::string& why) {
    addrinfo like{}, *all = nullptr;
    like.ai_family = AF_UNSPEC;
    like.ai_socktype = SOCK_STREAM;
    if (!network() || getaddrinfo(host.c_str(), port.c_str(), &like, &all) != 0) { why = "no computer has the address " + host; return kNone; }
    Socket s = kNone;
    for (const addrinfo* a = all; a && s == kNone && !stop; a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == kNone) continue;
        if (connect(s, a->ai_addr, static_cast<socklen_t>(a->ai_addrlen)) != 0) shut(std::exchange(s, kNone));
    }
    freeaddrinfo(all);
    if (s == kNone) why = "nothing answers at " + host + ", port " + port + ". Was the program started with --watch, and does its firewall let it through?";
    return s;
}

}  // namespace

Viewer::Viewer() : in_(std::make_shared<Inside>()) {}
Viewer::~Viewer() { disconnect(); }

void Viewer::disconnect() {
    in_->stop = true;                       // (its thread ends by itself, and holds what it uses)
    in_ = std::make_shared<Inside>();
}

void Viewer::connect(const std::string& address, const std::string& code) {
    disconnect();
    std::string host = address, at = std::to_string(kPort);
    while (!host.empty() && host.back() == ' ') host.pop_back();
    while (!host.empty() && host.front() == ' ') host.erase(0, 1);
    if (const size_t colon = host.rfind(':'); colon != std::string::npos && host.find(':') == colon) {
        at = host.substr(colon + 1);
        host.resize(colon);
    }
    if (host.empty()) { in_->problem = "an address is needed"; return; }
    in_->state = State::Connecting;
    std::thread([in = in_, host, at, code = one_line(code)] {
        std::string why, line;
        const Socket s = reach(host, at, in->stop, why);
        if (s == kNone) return in->gone(why);
        struct Shut { Socket s; ~Shut() { shut(s); } } shut_it{s};
        patience(s, 8000);
        if (!put(s, kHello + code + "\n") || !get_line(s, line)) return in->gone("something answers there, but no program of this engine");
        if (line.rfind("OK ", 0) != 0) return in->gone(line.rfind("NO ", 0) == 0 ? line.substr(3) : "something answers there, but no program of this engine");
        patience(s, 20000);
        {
            std::lock_guard<std::mutex> lk(in->m);
            in->state = State::On;
            in->name = line.substr(3);
        }
        const char* lost = "the connection is gone";
        for (auto next = std::chrono::steady_clock::now(); !in->stop;) {
            std::string order;
            {
                std::lock_guard<std::mutex> lk(in->m);
                if (!in->orders.empty()) { order = std::move(in->orders.front()); in->orders.pop_front(); }
            }
            if (order.empty() && std::chrono::steady_clock::now() >= next) {
                order = "STATUS\n";
                next = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            }
            if (order.empty()) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
            if (!put(s, order)) return in->gone(lost);
            if (order[0] == 'S') {
                int rec = 0, gpu = 0;
                Status now;
                if (!get_line(s, line) || std::sscanf(line.c_str(), "STATUS %d %d %zu %zu", &rec, &gpu, &now.frames, &now.capacity) != 4) return in->gone(lost);
                now.recording = rec != 0;
                now.gpu_work = gpu != 0;
                std::lock_guard<std::mutex> lk(in->m);
                in->status = now;
            } else if (order[0] == 'C' && order[1] == 'A') {
                size_t size = 0, packed = 0;
                if (!get_line(s, line) || std::sscanf(line.c_str(), "DATA %zu %zu", &size, &packed) != 2 || size > kMost || packed > kMost) return in->gone(lost);
                std::vector<uint8_t> bytes(packed);
                std::string text(size, '\0');
                if (!get(s, bytes.data(), packed)) return in->gone(lost);
                trace::Capture c;
                std::string bad;
                if (size && (!compress::decompress(compress::Codec::Zstd, bytes.data(), packed, text.data(), size) || !trace::load_text(text, c, &bad)))
                    return in->gone("what it sent cannot be read: " + bad);
                std::lock_guard<std::mutex> lk(in->m);
                in->capture = std::move(c);
                in->text = std::move(text);
                in->waiting = false;
                in->arrived = true;
            }
        }
        put(s, "BYE\n");
    }).detach();
}

Viewer::State  Viewer::state() const   { std::lock_guard<std::mutex> lk(in_->m); return in_->state; }
std::string    Viewer::name() const    { std::lock_guard<std::mutex> lk(in_->m); return in_->name; }
std::string    Viewer::problem() const { std::lock_guard<std::mutex> lk(in_->m); return in_->problem; }
Viewer::Status Viewer::status() const  { std::lock_guard<std::mutex> lk(in_->m); return in_->status; }
bool           Viewer::waiting() const { std::lock_guard<std::mutex> lk(in_->m); return in_->waiting; }

void Viewer::record(bool on) {
    std::lock_guard<std::mutex> lk(in_->m);
    in_->status.recording = on;
    in_->orders.push_back(on ? "RECORD 1\n" : "RECORD 0\n");
}
void Viewer::count_gpu(bool on) {
    std::lock_guard<std::mutex> lk(in_->m);
    in_->status.gpu_work = on;
    in_->orders.push_back(on ? "COUNTGPU 1\n" : "COUNTGPU 0\n");
}
void Viewer::ask(size_t frames) {
    std::lock_guard<std::mutex> lk(in_->m);
    if (in_->waiting) return;
    in_->waiting = true;
    in_->orders.push_back("CAPTURE " + std::to_string(frames) + "\n");
}
bool Viewer::take(trace::Capture& out, std::string* text) {
    std::lock_guard<std::mutex> lk(in_->m);
    if (!in_->arrived) return false;
    in_->arrived = false;
    out = std::move(in_->capture);
    if (text) *text = std::move(in_->text);
    return true;
}

}  // namespace gws::watch
