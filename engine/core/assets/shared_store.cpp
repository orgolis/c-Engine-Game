#include "shared_store.h"

#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#endif

namespace gws::assets {
namespace fs = std::filesystem;
namespace {

constexpr size_t kMostWaiting = 512ull * 1024 * 1024;      // bytes: what comes on top is not given

fs::path path_of(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string text_of(const fs::path& p) { const auto u = p.generic_u8string(); return std::string(u.begin(), u.end()); }

std::string own_name() {
    static const uint64_t process = (static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}() ^
                                    static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    static std::atomic<uint32_t> count{0};
    return std::to_string(process) + "_" + std::to_string(++count);
}

bool read_whole(const fs::path& file, std::vector<unsigned char>& bytes) {
    std::ifstream f(file, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff size = f.tellg();
    if (size <= 0) return false;
    bytes.resize(static_cast<size_t>(size));
    f.seekg(0);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(bytes.data()), size));
}

bool write_whole(const fs::path& file, const std::vector<unsigned char>& bytes) {
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    f.close();
    return !f.fail();
}

// Runs curl, which Windows and every Linux bring. What it is to do goes in by its input, so the
// pass is never in a list of running programs. Its exit code; -1: it did not start.
int curl(const std::string& what) {
#ifdef _WIN32
    wchar_t system[MAX_PATH] = L"";
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring program = std::wstring(system) + L"\\curl.exe";      // never one from the current folder
    std::wstring line = L"curl.exe -q -K -";
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE in = nullptr, out = nullptr;
    if (!CreatePipe(&in, &out, &sa, 0)) return -1;
    SetHandleInformation(out, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in;
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(in);
    if (!started) { CloseHandle(out); return -1; }
    DWORD n = 0;
    WriteFile(out, what.data(), static_cast<DWORD>(what.size()), &n, nullptr);
    CloseHandle(out);
    WaitForSingleObject(pi.hProcess, INFINITE);      // (curl has its own limits of time)
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
#else
    FILE* p = popen("curl -q -K - 2>/dev/null", "w");
    if (!p) return -1;
    std::fwrite(what.data(), 1, what.size(), p);
    const int code = pclose(p);
    return WIFEXITED(code) ? WEXITSTATUS(code) : -1;
#endif
}

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '\n' || c == '\r') continue;
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

constexpr int kNoSuchFile = 22;      // curl: the server answered, with 400 or more

}  // namespace

void SharedStore::use(std::string place, bool give, std::string pass) {
    while (place.size() > 1 && (place.back() == '/' || place.back() == '\\')) place.pop_back();
    std::lock_guard lk(m_);
    if (place == place_.at && give == place_.give && pass == place_.pass) return;
    place_.web = place.rfind("http://", 0) == 0 || place.rfind("https://", 0) == 0;
    place_.at = std::move(place);
    place_.pass = std::move(pass);
    place_.give = give;
    ++place_.turn;
    no_get_ = no_put_ = false;
    trouble_.clear();
    waiting_.clear();
    waiting_bytes_ = 0;
}

bool SharedStore::on() const {
    std::lock_guard lk(m_);
    return !place_.at.empty() && !(no_get_ && (no_put_ || !place_.give));
}

std::string SharedStore::place() const { std::lock_guard lk(m_); return place_.at; }
std::string SharedStore::trouble() const { std::lock_guard lk(m_); return trouble_; }
SharedStore::Counts SharedStore::counts() const { std::lock_guard lk(m_); return counts_; }

void SharedStore::give_up(const Place& p, const std::string& why, bool only_giving) {
    std::lock_guard lk(m_);
    if (p.turn != place_.turn || (only_giving ? no_put_ : no_get_)) return;
    (only_giving ? no_put_ : no_get_) = true;
    if (!only_giving) no_put_ = true;
    trouble_ = why;
    spdlog::warn("[cache] {}: {}", p.at, why);
}

bool SharedStore::get(const std::string& name, std::vector<unsigned char>& bytes) {
    Place p;
    {
        std::lock_guard lk(m_);
        if (place_.at.empty() || no_get_) return false;
        p = place_;
    }
    bool there = false;
    std::error_code ec;
    if (!p.web) {
        there = read_whole(path_of(p.at) / name, bytes);
        if (!there && !fs::is_directory(path_of(p.at), ec)) give_up(p, "this folder is not there; the shared cache is not used until the next start", false);
    } else {
        const fs::path to = fs::temp_directory_path(ec) / ("gws_" + own_name() + ".part");
        std::string what = "silent\nfail\nlocation\nconnect-timeout = 5\nspeed-limit = 1000\nspeed-time = 15\n"
                           "url = " + quoted(p.at + "/" + name) + "\noutput = " + quoted(text_of(to)) + "\n";
        if (!p.pass.empty()) what += "header = " + quoted("Authorization: Bearer " + p.pass) + "\n";
        const int code = curl(what);
        there = code == 0 && read_whole(to, bytes);
        fs::remove(to, ec);
        if (code != 0 && code != kNoSuchFile)
            give_up(p, code == -1 ? "curl could not be started; the shared cache is not used" : "no answer (curl " + std::to_string(code) + "); the shared cache is not used until the next start", false);
    }
    if (!there) bytes.clear();
    std::lock_guard lk(m_);
    ++(there ? counts_.found : counts_.missing);
    return there;
}

void SharedStore::put(const std::string& name, std::vector<unsigned char> bytes) {
    std::lock_guard lk(m_);
    if (place_.at.empty() || !place_.give || no_put_ || bytes.empty() || waiting_bytes_ + bytes.size() > kMostWaiting) return;
    waiting_bytes_ += bytes.size();
    waiting_.emplace_back(name, std::move(bytes));
    if (!std::exchange(running_, true)) std::thread([this] { writes(); }).detach();
    more_.notify_one();
}

void SharedStore::finish() {
    std::unique_lock lk(m_);
    done_.wait(lk, [&] { return waiting_.empty() && !busy_; });
}

void SharedStore::writes() {
    std::unique_lock lk(m_);
    for (;;) {
        more_.wait(lk, [&] { return !waiting_.empty(); });
        auto [name, bytes] = std::move(waiting_.front());
        waiting_.pop_front();
        waiting_bytes_ -= std::min(waiting_bytes_, bytes.size());
        const Place p = place_;
        const bool skip = no_put_;
        busy_ = true;
        lk.unlock();
        bool given = false;
        std::error_code ec;
        if (skip) {
        } else if (!p.web) {
            const fs::path to = path_of(p.at) / name;
            if (!fs::exists(to, ec)) {
                // Under a name of its own first: nobody sees half a file.
                const fs::path half = path_of(p.at) / (name + "." + own_name() + "_tmp");
                given = write_whole(half, bytes);
                if (given) { ec.clear(); fs::rename(half, to, ec); given = !ec; }
                if (!given) {
                    fs::remove(half, ec);
                    if (!fs::exists(to, ec)) give_up(p, "nothing can be written there; the shared cache is only read", true);
                }
            }
        } else {
            const fs::path from = fs::temp_directory_path(ec) / ("gws_" + own_name() + ".part");
            if (write_whole(from, bytes)) {
                std::string what = "silent\nfail\nconnect-timeout = 5\nspeed-limit = 1000\nspeed-time = 30\n"
                                   "url = " + quoted(p.at + "/" + name) + "\nupload-file = " + quoted(text_of(from)) + "\n";
                if (!p.pass.empty()) what += "header = " + quoted("Authorization: Bearer " + p.pass) + "\n";
                given = curl(what) == 0;
                if (!given) give_up(p, "it takes no files (PUT); the shared cache is only read", true);
            }
            fs::remove(from, ec);
        }
        lk.lock();
        busy_ = false;
        counts_.given += given;
        if (waiting_.empty()) done_.notify_all();
    }
}

SharedStore& shared_store() {
    static auto* s = new SharedStore;
    return *s;
}

void use_shared_store(std::string place, bool give) {
    const auto env = [](const char* name) { const char* v = std::getenv(name); return std::string(v ? v : ""); };
    if (const std::string e = env("GWS_SHARED_CACHE"); !e.empty()) place = e;
    if (env("GWS_SHARED_CACHE_GIVE") == "0") give = false;
    shared_store().use(std::move(place), give, env("GWS_SHARED_CACHE_PASS"));
}

}  // namespace gws::assets
