#include "save_files.h"

#include <algorithm>
#include <chrono>
#include <istream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace schizo::scene {

namespace fs = std::filesystem;

#ifdef _WIN32
namespace {
std::wstring widen(const std::string& s, UINT code_page, DWORD flags) {
    const int n = MultiByteToWideChar(code_page, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(code_page, flags, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// The one the system has for programs that do not say UTF-8 (1252 in Western
// Europe). CP_ACP is no longer it: this program does say so.
UINT old_code_page() {
    DWORD cp = 0;
    GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER,
                    reinterpret_cast<LPWSTR>(&cp), sizeof(cp) / sizeof(wchar_t));
    return cp != 0 && cp != CP_UTF8 ? cp : 1252;
}
}  // namespace

std::string to_utf8(const std::string& path) {
    if (std::all_of(path.begin(), path.end(), [](unsigned char c) { return c < 0x80; })) return path;
    if (!widen(path, CP_UTF8, MB_ERR_INVALID_CHARS).empty()) return path;   // it is UTF-8 already
    const std::wstring w = widen(path, old_code_page(), 0);
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}
#else
std::string to_utf8(const std::string& path) { return path; }
#endif

fs::path disk_path(const std::string& path) {
    const std::string s = to_utf8(path);
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string path_text(const fs::path& path) {
    const std::u8string s = path.generic_u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}

bool read_line(std::istream& in, std::string& line) {
    if (!std::getline(in, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    line = to_utf8(line);
    return true;
}

namespace {

std::string name_of(const fs::path& p) {
    const std::u8string n = p.filename().u8string();
    return {reinterpret_cast<const char*>(n.data()), n.size()};
}

fs::path with_ending(fs::path p, const char* ending) {
    p += ending;
    return p;
}

// A virus scanner or a backup reads a file the moment it is written, and
// Windows does not replace a file somebody has open. It is over in a moment.
bool replace_file(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    for (int i = 0; i < 12; ++i) {
        fs::rename(from, to, ec);
        if (!ec) return true;
        if (std::error_code gone; !fs::exists(from, gone)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
}

std::string why_not_written(const fs::path& p) {
    std::error_code ec;
    const fs::path dir = p.has_parent_path() ? p.parent_path() : fs::path(".");
    if (!fs::is_directory(dir, ec)) return "its folder does not exist";
    const auto space = fs::space(dir, ec);
    if (!ec && space.available < 1024 * 1024) return "the disk is full";
    return "this folder cannot be written to";
}

}  // namespace

SaveFiles::~SaveFiles() {
    std::error_code ec;
    for (File& f : files_) {
        f.out.reset();
        if (!f.remove) fs::remove(f.fresh, ec);
    }
}

std::ofstream& SaveFiles::open(const std::string& path, std::ios::openmode mode) {
    File f;
    std::error_code ec;
    f.target = disk_path(path);
    if (fs::is_symlink(f.target, ec)) f.target = fs::canonical(f.target, ec);   // the file, not the link to it
    f.fresh = with_ending(f.target, ".tmp");
    f.old   = with_ending(f.target, ".old.tmp");
    fs::remove(f.fresh, ec);                                                    // of a save that did not get to its end
    f.out = std::make_unique<std::ofstream>(f.fresh, mode | std::ios::out | std::ios::trunc);
    if (!f.out->is_open()) f.problem = why_not_written(f.target);
    files_.push_back(std::move(f));
    return *files_.back().out;
}

void SaveFiles::write(const std::string& path, std::initializer_list<Bytes> parts) {
    std::ofstream& out = open(path, std::ios::binary);
    for (const Bytes& b : parts) out.write(static_cast<const char*>(b.data), static_cast<std::streamsize>(b.size));
    finish(files_.back());
}

void SaveFiles::remove(const std::string& path) {
    File f;
    f.target = disk_path(path);
    f.old    = with_ending(f.target, ".old.tmp");
    f.remove = true;
    files_.push_back(std::move(f));
}

void SaveFiles::finish(File& f) {
    if (!f.out) return;
    if (f.problem.empty()) {
        f.out->close();                                                         // says no when the last bytes do not fit
        if (f.out->fail()) f.problem = why_not_written(f.target);
    }
    f.out.reset();
}

bool SaveFiles::fail(const File& f, const std::string& why) {
    error_ = name_of(f.target) + (why.rfind("is ", 0) == 0 ? " " : " could not be written: ") + why;
    return false;
}

// The old file under a second name, then the new one over the first: the file is
// never missing, whatever happens in between.
bool SaveFiles::put_in_place(File& f) {
    std::error_code ec;
    f.had_old = fs::exists(f.target, ec);
    if (f.had_old) {
        fs::remove(f.old, ec);
        fs::create_hard_link(f.target, f.old, ec);
        if (ec) {                                                               // a disk without them
            ec.clear();
            fs::copy_file(f.target, f.old, fs::copy_options::overwrite_existing, ec);
            if (ec) return fail(f, "no copy of the old one could be made");
        }
#ifndef _WIN32
        fs::permissions(f.fresh, fs::status(f.target, ec).permissions(), ec);
#endif
    }
    if (f.remove) {
        if (!f.had_old) return true;
        for (int i = 0; i < 12; ++i) {
            if (i) std::this_thread::sleep_for(std::chrono::milliseconds(25));
            fs::remove(f.target, ec);
            if (!ec) return true;
        }
        return fail(f, "is in use by another program");
    }
    return replace_file(f.fresh, f.target) || fail(f, f.had_old ? "is in use by another program" : why_not_written(f.target));
}

void SaveFiles::put_back(File& f) {
    std::error_code ec;
    if (f.had_old) replace_file(f.old, f.target);
    else if (!f.remove) fs::remove(f.target, ec);
}

bool SaveFiles::commit() {
    error_.clear();
    for (File& f : files_) finish(f);
    for (const File& f : files_) {
        if (!f.problem.empty()) return fail(f, f.problem);
        std::error_code ec;
        const auto st = fs::status(f.target, ec);
        if (fs::is_directory(st)) return fail(f, "a folder has that name");
        // Asked here and not left to the rename: Linux would replace the file.
        if (fs::exists(st) && (st.permissions() & fs::perms::owner_write) == fs::perms::none) return fail(f, "is write-protected");
    }
    for (std::size_t i = files_.size(); i-- > 0;) {
        if (put_in_place(files_[i])) continue;
        const std::string why = error_;
        std::error_code ec;
        fs::remove(files_[i].old, ec);                                          // this one was not replaced
        for (std::size_t k = i + 1; k < files_.size(); ++k) put_back(files_[k]);
        error_ = why;
        return false;
    }
    std::error_code ec;
    for (const File& f : files_)
        if (f.had_old) fs::remove(f.old, ec);
    files_.clear();
    return true;
}

std::string write_file(const std::string& path, const std::string& text) {
    SaveFiles file;
    file.write(path, {{text.data(), text.size()}});
    return file.commit() ? std::string() : file.error();
}

} // namespace schizo::scene
