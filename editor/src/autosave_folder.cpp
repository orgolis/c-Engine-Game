#include "autosave_folder.h"

#include "save_files.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace schizo::editor {

namespace fs = std::filesystem;

// ---- A file held open ---------------------------------------------------------

HeldFile& HeldFile::operator=(HeldFile&& other) noexcept {
    if (this != &other) {
        let_go();
        handle_.store(other.handle_.exchange(kNone));
    }
    return *this;
}

bool HeldFile::take(const fs::path& file) {
    let_go();
#ifdef _WIN32
    // Others may read it, so that the project can be copied while it is open. No program
    // that the editor starts gets the handle: a compiler that hangs would hold it on.
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    handle_.store(reinterpret_cast<std::intptr_t>(h));
#else
    const int fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return false;
    }
    handle_.store(fd);
#endif
    return true;
}

void HeldFile::let_go() noexcept {
    const std::intptr_t h = handle_.exchange(kNone);
    if (h == kNone) return;
#ifdef _WIN32
    CloseHandle(reinterpret_cast<HANDLE>(h));
#else
    ::close(static_cast<int>(h));
#endif
}

// ---- The folder ---------------------------------------------------------------

namespace {

constexpr const char* kRunning = "running";
constexpr const char* kOpening = "opening";
constexpr const char* kCopy    = "copy_";
constexpr const char* kList    = "copy.txt";
constexpr const char* kHead    = "GameWorldshaper autosave ";
constexpr int         kFormat  = 1;

std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}

std::string name_of(const fs::path& p) { return utf8(p.filename()); }

// "20261224_154210_51144", and "..._2" for a second one in the same second. Anything
// else in there is not ours, and is left alone.
bool is_an_editors(const std::string& name) {
    std::size_t part = 0, digits = 0;
    for (const char c : name + "_") {
        if (c >= '0' && c <= '9') { ++digits; continue; }
        if (c != '_' || digits == 0 || (part == 0 && digits != 8) || (part == 1 && digits != 6)) return false;
        ++part;
        digits = 0;
    }
    return part == 3 || part == 4;
}

// A virus scanner reads what was just written, and as long as it does, Windows does
// not delete it. It is over in a moment.
bool remove_file(const fs::path& p) {
    std::error_code ec;
    for (int i = 0; i < 12; ++i) {
        if (i) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        fs::remove(p, ec);
        if (!ec) return true;
    }
    return false;
}

void remove_folder(const fs::path& p) {
    std::error_code ec;
    for (int i = 0; i < 12; ++i) {
        if (i) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        fs::remove_all(p, ec);
        if (!ec) return;
    }
}

// The list goes first. What is left when this does not get to its end is not a copy any
// more, and the next start cleans it away.
void remove_copy(const fs::path& copy) {
    remove_file(copy / kList);
    remove_folder(copy);
}

void remove_editors_folder(const fs::path& folder, HeldFile& held) {
    std::error_code ec;
    std::vector<fs::path> copies;
    for (const auto& entry : fs::directory_iterator(folder, ec)) copies.push_back(entry.path());
    for (const fs::path& p : copies)
        if (name_of(p).rfind(kCopy, 0) == 0) remove_copy(p);
    remove_file(folder / kOpening);
    held.let_go();                               // Windows does not delete a file that is open
    remove_folder(folder);
    // The last one out leaves nothing behind.
    const fs::path all = folder.parent_path();
    bool empty = true;
    for (const auto& entry : fs::directory_iterator(all, ec)) empty = empty && name_of(entry.path()) == ".gitignore";
    if (empty) {
        fs::remove(all / ".gitignore", ec);
        fs::remove(all, ec);
    }
}

std::string now_as_name() {
    const std::time_t now = std::time(nullptr);
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &now);
    const unsigned long process = GetCurrentProcessId();
#else
    localtime_r(&now, &t);
    const unsigned long process = static_cast<unsigned long>(getpid());
#endif
    char text[64];
    std::snprintf(text, sizeof text, "%04d%02d%02d_%02d%02d%02d_%lu", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                  t.tm_hour, t.tm_min, t.tm_sec, process);
    return text;
}

enum class Copy { Whole, Broken, FromNewerEditor };

Copy read_copy(const fs::path& copy, LeftOver& left) {
    std::ifstream in(copy / kList);
    std::string line;
    const std::string head = kHead;
    if (!in || !schizo::scene::read_line(in, line) || line.compare(0, head.size(), head) != 0) return Copy::Broken;
    if (std::atoi(line.c_str() + head.size()) > kFormat) return Copy::FromNewerEditor;
    left.documents.clear();
    while (schizo::scene::read_line(in, line)) {
        const std::size_t eq = line.find('=');
        const std::string value = eq == std::string::npos ? std::string() : line.substr(eq + 1);
        if (line.size() > 2 && line.front() == '[' && line.back() == ']') left.documents.push_back({line.substr(1, line.size() - 2), {}, {}});
        else if (line.compare(0, 5, "TIME=") == 0) left.saved = static_cast<std::time_t>(std::atoll(value.c_str()));
        else if (!left.documents.empty() && line.compare(0, 9, "ORIGINAL=") == 0) left.documents.back().original = value;
        else if (!left.documents.empty() && line.compare(0, 5, "FILE=") == 0) left.documents.back().file = value;
    }
    std::error_code ec;
    for (const CopiedDocument& d : left.documents)
        if (d.file.empty() || d.file.find_first_of("/\\") != std::string::npos ||
            !fs::is_regular_file(copy / schizo::scene::disk_path(d.file), ec)) return Copy::Broken;
    return left.documents.empty() ? Copy::Broken : Copy::Whole;
}

}  // namespace

std::vector<LeftOver> left_overs(const fs::path& project) {
    std::vector<fs::path> folders;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(project / kAutosaveFolder, ec))
        if (entry.is_directory(ec) && is_an_editors(name_of(entry.path()))) folders.push_back(entry.path());
    std::sort(folders.begin(), folders.end(), [](const fs::path& a, const fs::path& b) { return a.filename() > b.filename(); });

    std::vector<LeftOver> found;
    for (const fs::path& folder : folders) {
        LeftOver left;
        left.folder = folder;
        if (!left.held.take(folder / kRunning)) continue;            // its editor is still there
        left.opening = fs::exists(folder / kOpening, ec);

        std::vector<std::pair<int, fs::path>> copies;
        for (const auto& entry : fs::directory_iterator(folder, ec))
            if (const std::string n = name_of(entry.path()); n.rfind(kCopy, 0) == 0)
                copies.push_back({std::atoi(n.c_str() + std::string(kCopy).size()), entry.path()});
        std::sort(copies.begin(), copies.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        bool newer = false;
        for (const auto& [number, copy] : copies) {
            const Copy is = read_copy(copy, left);
            newer = newer || is == Copy::FromNewerEditor;
            if (is != Copy::Whole) continue;
            left.copy = copy;
            break;
        }
        if (left.copy.empty()) left.documents.clear();
        if (left.copy.empty() && newer) continue;                    // that one can open it, this one leaves it alone
        if (left.copy.empty() && !left.opening) delete_left_over(left);
        else found.push_back(std::move(left));
    }
    return found;
}

void delete_left_over(LeftOver& left) {
    if (!left.folder.empty() && left.held.held()) remove_editors_folder(left.folder, left.held);
    left = LeftOver{};
}

bool AutosaveFolder::begin(const fs::path& project) {
    running_.let_go();
    folder_.clear();
    why_.clear();
    copy_ = 0;
    next_ = 1;
    const fs::path    all  = project / kAutosaveFolder;
    const std::string name = now_as_name();
    std::error_code ec;
    // More than one try: another editor that is just being closed cleans up in there.
    for (int n = 1; n <= 20; ++n) {
        const fs::path folder = all / (n == 1 ? name : name + "_" + std::to_string(n));
        fs::create_directories(all, ec);
        if (ec || !fs::create_directory(folder, ec) || !running_.take(folder / kRunning)) continue;
        folder_ = folder;
        if (!fs::exists(all / ".gitignore", ec)) std::ofstream(all / ".gitignore") << "*\n";
        std::ofstream(folder_ / kOpening) << "The project is being opened.\n";
        return true;
    }
    why_ = "the folder of the project cannot be written to" + (ec ? " (" + ec.message() + ")" : std::string());
    return false;
}

void AutosaveFolder::opened() {
    if (active()) remove_file(folder_ / kOpening);
}

fs::path AutosaveFolder::begin_copy() {
    if (!active()) return {};
    const fs::path copy = folder_ / (kCopy + std::to_string(next_));
    std::error_code ec;
    fs::remove_all(copy, ec);                                        // one that did not get finished
    fs::create_directory(copy, ec);
    if (!ec) return copy;
    why_ = ec.message();
    return {};
}

bool AutosaveFolder::finish_copy(const std::vector<CopiedDocument>& documents) {
    if (!active() || documents.empty()) return false;
    const fs::path copy = folder_ / (kCopy + std::to_string(next_));
    std::string text = kHead + std::to_string(kFormat) + "\nTIME=" + std::to_string(static_cast<long long>(std::time(nullptr))) + "\n";
    for (const CopiedDocument& d : documents) text += "\n[" + d.kind + "]\nORIGINAL=" + d.original + "\nFILE=" + d.file + "\n";

    // All of it or nothing: a list that ends in the middle would name fewer files than there are.
    schizo::scene::SaveFiles list;
    list.write(utf8(copy / kList), {{text.data(), text.size()}});
    if (!list.commit()) {
        why_ = list.error();
        remove_folder(copy);
        return false;
    }
    const int old = std::exchange(copy_, next_++);
    if (old > 0) remove_copy(folder_ / (kCopy + std::to_string(old)));
    return true;
}

void AutosaveFolder::clear() {
    if (active() && copy_ > 0) remove_copy(folder_ / (kCopy + std::to_string(copy_)));
    copy_ = 0;
}

void AutosaveFolder::end() {
    if (active()) remove_editors_folder(folder_, running_);
    folder_.clear();
    copy_ = 0;
}

}  // namespace schizo::editor
