#include "game_update_start.h"

#include "game_update.h"
#include "system_words.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#else
#include "linux_ask.h"

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#endif

namespace schizo::editor {
namespace {

#ifdef _WIN32
std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

/// Windows' own progress window, from a thread of its own; it comes up when it takes longer than a moment.
class Shown {
public:
    explicit Shown(const std::string& title) : title_(wide(title)), thread_([this] { run(); }) {}
    ~Shown() { over_ = true; thread_.join(); }
    void set(float done, const std::string& what) {
        done_ = done;
        std::scoped_lock lock(mutex_);
        what_ = what;
    }
private:
    void run() {
        for (int i = 0; i < 10; ++i) { if (over_) return; std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
        IProgressDialog* window = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_ProgressDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IProgressDialog, reinterpret_cast<void**>(&window)))) {
            window->SetTitle(title_.c_str());
            window->StartProgressDialog(nullptr, nullptr, PROGDLG_NOMINIMIZE | PROGDLG_NOCANCEL, nullptr);
            while (!over_) {
                { std::scoped_lock lock(mutex_); window->SetLine(1, wide(what_).c_str(), FALSE, nullptr); }
                window->SetProgress(static_cast<DWORD>(done_ * 1000.0f), 1000);
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
            window->StopProgressDialog();
            window->Release();
        }
        CoUninitialize();
    }
    std::wstring       title_;
    std::mutex         mutex_;
    std::string        what_;
    std::atomic<float> done_{0.0f};
    std::atomic<bool>  over_{false};
    std::thread        thread_;              // last: it uses the others
};

bool start_again() {
    std::wstring command = GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}
#else
/// This program with what it was called with. The path is asked before the update: afterwards the
/// running one is the old file, which was moved aside.
struct Again {
    std::string              program;
    std::vector<std::string> said;
    Again() {
        std::error_code ec;
        program = std::filesystem::read_symlink("/proc/self/exe", ec).string();
        std::ifstream in("/proc/self/cmdline", std::ios::binary);
        const std::string all((std::istreambuf_iterator<char>(in)), {});
        for (size_t at = 0; at < all.size();) {
            const size_t end = std::min(all.find('\0', at), all.size());
            said.push_back(all.substr(at, end - at));
            at = end + 1;
        }
    }
    void start() {                   // returns only when it did not work
        std::vector<char*> words;
        for (std::string& w : said) words.push_back(w.data());
        words.push_back(nullptr);
        if (!program.empty() && !said.empty()) execv(program.c_str(), words.data());
    }
};
#endif

}  // namespace

bool update_game_at_start(const std::filesystem::path& game_dir, const std::string& title, const std::string& version, bool quiet) {
    namespace gu = gupdate;
    gu::in_german() = system_is_german();
    gu::Applied done;
    bool waiting = false;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(game_dir, ec), end; !ec && it != end; it.increment(ec))
        waiting |= it->path().extension() == gu::kUpdateEnding || it->path().filename() == gu::kStageFolder;
    if (!waiting) return false;
#ifndef _WIN32
    Again again;
#endif
#ifdef _WIN32
    if (!quiet) {
        Shown shown(title);
        done = gu::apply_waiting(game_dir, title, version, [&](float f, const std::string& what) { shown.set(f, what); });
    } else
#endif
        done = gu::apply_waiting(game_dir, title, version);
    if (!done.problem.empty()) {
        spdlog::warn("[update] {}", done.problem);
#ifdef _WIN32
        if (!quiet) MessageBoxW(nullptr, wide(done.problem).c_str(), wide(title).c_str(), MB_OK | MB_ICONINFORMATION);
#else
        if (!quiet) linux_ask::tell(title, done.problem);
#endif
    }
    if (done.count == 0) return false;
    spdlog::info("[update] {} is version {} now ({} put in)", title, done.version, done.count);
#ifdef _WIN32
    if (!quiet && !start_again())
        MessageBoxW(nullptr, wide(system_words("The update is in. Start the game again.", "Das Update ist eingespielt. Starte das Spiel noch einmal.")).c_str(), wide(title).c_str(), MB_OK | MB_ICONINFORMATION);
#else
    if (!quiet) {
        spdlog::default_logger()->flush();
        again.start();
        linux_ask::tell(title, system_words("The update is in. Start the game again.", "Das Update ist eingespielt. Starte das Spiel noch einmal."));
    }
#endif
    return true;
}

}  // namespace schizo::editor
