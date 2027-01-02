#include "repository.h"

#if __has_include(<nlohmann/json.hpp>)
#include <nlohmann/json.hpp>
#else
#include "json.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace worldshaper {
namespace fs = std::filesystem;
namespace {

using json = nlohmann::json;


// What goes through LFS by its kind. The engine's own text files do not: their history is worth reading.
constexpr const char* kLargeKinds[] = {"png", "jpg", "jpeg", "tga", "bmp", "hdr", "exr", "ktx", "ktx2", "dds", "ctex", "vt", "psd", "fbx", "glb", "gltf", "bin", "obj", "usd",
                                       "usda", "usdc", "usdz", "blend", "wav", "ogg", "mp3", "flac", "mp4", "ttf", "otf", "pak", "raw", "r16", "zip", "dll", "exe"};
constexpr const char* kTextKinds[]  = {"scene", "logic", "gameplay", "items", "holes", "schizo", "py", "cs", "cpp", "h"};
constexpr const char* kIgnored = "# Build output and caches\nbuild/\nbuild-*/\n.cache/\ncooked/\nscript_cache/\n\n# Editor and user state\neditor.ini\nimgui.ini\n*.user\n\n"
                                 "# Crash reports and logs\ndiagnostics/\n*.log\n*.dmp\n\n# OS noise\nThumbs.db\n.DS_Store\n";

std::string setting(const char* name, const char* otherwise) {
    const char* v = std::getenv(name);
    return v && *v ? v : otherwise;
}
// From here on a file goes through LFS, whatever it is. (GitHub's end is 100 MB.)
std::uintmax_t large() { return std::strtoull(setting("GWS_LARGE_FILE", "52428800").c_str(), nullptr, 10); }
std::string github()     { return setting("GWS_GIT_BASE", "https://github.com/"); }      // tests have a folder here
std::string github_api() { return setting("GWS_GITHUB_API", "https://api.github.com"); }
std::string address_of(const std::string& repo) { return github() + repo + ".git"; }

std::string lower(std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }
std::string trimmed(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    s.erase(0, std::min(s.find_first_not_of(" \t\r\n"), s.size()));
    return s;
}
fs::path path_of(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string text_of(const fs::path& p) { const auto u = p.u8string(); return std::string(u.begin(), u.end()); }
std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}
std::vector<std::string> split(const std::string& s, char at) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    for (std::string one; std::getline(ss, one, at);) if (!one.empty()) out.push_back(one);
    return out;
}
std::string named(const std::vector<std::string>& files) {
    std::string out;
    for (std::size_t i = 0; i < files.size() && i < 8; ++i) out += (i ? ", " : "") + files[i];
    return files.size() > 8 ? out + " and " + std::to_string(files.size() - 8) + " more" : out;
}

struct Ran {
    int         code = -1;      // -1: it did not start
    std::string out;            // what was asked for
    std::string said;           // everything it wrote: its warnings and errors too
    bool ok() const { return code == 0; }
};
using Line = std::function<void(const std::string&)>;

#ifdef _WIN32
std::wstring wide(const std::string& s) {
    std::wstring w(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), static_cast<int>(w.size()));
    return w;
}
std::wstring variable(const wchar_t* name) {
    std::wstring v(32768, L'\0');
    v.resize(GetEnvironmentVariableW(name, v.data(), static_cast<DWORD>(v.size())));
    return v;
}

/// git.exe with its folder. Never looked for in the current folder. Also where its installer puts it: PATH is as old as this program.
std::wstring git_program() {
    static std::mutex m;
    static std::wstring found;
    std::lock_guard lock(m);
    std::error_code ec;
    if (!found.empty() && fs::is_regular_file(found, ec)) return found;
    std::vector<std::wstring> places;
    std::wstringstream path(variable(L"PATH"));
    for (std::wstring one; std::getline(path, one, L';');) if (one.size() > 2 && one[1] == L':') places.push_back(one);
    places.push_back(variable(L"ProgramFiles") + L"\\Git\\cmd");
    places.push_back(variable(L"LOCALAPPDATA") + L"\\Programs\\Git\\cmd");
    for (const auto& p : places) if (fs::is_regular_file(p + L"\\git.exe", ec)) return found = p + L"\\git.exe";
    return {};
}

std::wstring quoted(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t c : a) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

/// Ends git and the helpers it started, but not a browser that one of them opened.
void end_git(DWORD root) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    std::vector<DWORD> tree{root};
    std::vector<PROCESSENTRY32W> all;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    if (snap != INVALID_HANDLE_VALUE) {
        for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e)) all.push_back(e);
        CloseHandle(snap);
    }
    for (std::size_t i = 0; i < tree.size(); ++i)
        for (const auto& p : all)
            if (p.th32ParentProcessID == tree[i] && _wcsnicmp(p.szExeFile, L"git", 3) == 0 && std::find(tree.begin(), tree.end(), p.th32ProcessID) == tree.end()) tree.push_back(p.th32ProcessID);
    for (const DWORD id : tree)
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, id)) { TerminateProcess(h, 1); CloseHandle(h); }
}

/// git with these words, in this folder. `quiet`: never asks anybody anything.
Ran git(const std::string& folder, const std::vector<std::string>& words, bool quiet = false, const std::string& input = {}, const Line& line = {}, const std::atomic<bool>* stop = nullptr) {
    Ran out;
    const std::wstring program = git_program();
    if (program.empty()) { out.said = "Git is not installed."; return out; }
    std::wstring command = quoted(program);
    for (const auto& w : words) command += L" " + quoted(wide(w));

    // Its messages in English (they are read here), and no question in a window that nobody sees.
    std::wstring env;
    const std::vector<std::wstring> ours{L"GIT_TERMINAL_PROMPT=0", L"LC_ALL=C", quiet ? L"GCM_INTERACTIVE=never" : L"GCM_INTERACTIVE=auto"};
    if (wchar_t* all = GetEnvironmentStringsW()) {
        for (const wchar_t* p = all; *p; p += wcslen(p) + 1)
            if (std::none_of(ours.begin(), ours.end(), [&](const std::wstring& o) { return _wcsnicmp(p, o.c_str(), o.find(L'=') + 1) == 0; })) env.append(p).push_back(L'\0');
        FreeEnvironmentStringsW(all);
    }
    for (const auto& o : ours) env.append(o).push_back(L'\0');
    env.push_back(L'\0');

    SECURITY_ATTRIBUTES pass{sizeof pass, nullptr, TRUE};
    HANDLE read_end = nullptr, write_end = nullptr, err_end = nullptr, err_write = nullptr, in_read = nullptr, in_write = nullptr;
    if (!CreatePipe(&read_end, &write_end, &pass, 1 << 16) || !CreatePipe(&err_end, &err_write, &pass, 1 << 16) || !CreatePipe(&in_read, &in_write, &pass, 1 << 16)) return out;
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_end, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);

    // Only these three go to it, not every handle this program has.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> room(size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb         = sizeof si;
    si.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput  = in_read;
    si.StartupInfo.hStdOutput = write_end;
    si.StartupInfo.hStdError  = err_write;
    si.lpAttributeList        = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
    HANDLE its[3] = {in_read, write_end, err_write};
    InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
    UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, its, sizeof its, nullptr, nullptr);
    PROCESS_INFORMATION pi{};
    const std::wstring where = path_of(folder).wstring();
    const BOOL started = CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                                        env.data(), where.empty() ? nullptr : where.c_str(), &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    CloseHandle(write_end);
    CloseHandle(err_write);
    CloseHandle(in_read);
    if (started) {
        DWORD n = 0;
        if (!input.empty()) WriteFile(in_write, input.data(), static_cast<DWORD>(input.size()), &n, nullptr);      // (short: fits into the pipe)
    }
    CloseHandle(in_write);
    if (!started) { CloseHandle(read_end); CloseHandle(err_end); out.said = "Git could not be started."; return out; }

    std::string now;      // the line that is being written; "42%\r" counts as one
    char part[4096];
    const auto take = [&](HANDLE from, bool asked_for) {      // whether there was something
        DWORD there = 0, n = 0;
        if (!PeekNamedPipe(from, nullptr, 0, nullptr, &there, nullptr) || !there || !ReadFile(from, part, std::min<DWORD>(there, sizeof part), &n, nullptr)) return false;
        out.said.append(part, n);
        if (asked_for) out.out.append(part, n);
        for (DWORD i = 0; i < n; ++i) {
            if (part[i] != '\r' && part[i] != '\n') { now += part[i]; continue; }
            if (line && !now.empty()) line(now);
            now.clear();
        }
        return true;
    };
    for (bool ended = false;;) {
        const bool some = take(read_end, true), more = take(err_end, false);
        if (some || more) continue;
        if (ended) break;      // (something it left running may still hold the other ends)
        ended = WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0;
        if (!ended && stop && *stop) { end_git(pi.dwProcessId); stop = nullptr; }
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(read_end);
    CloseHandle(err_end);
    out.code = static_cast<int>(code);
    return out;
}
#else
Ran git(const std::string&, const std::vector<std::string>&, bool = false, const std::string& = {}, const Line& = {}, const std::atomic<bool>* = nullptr) {
    return {-1, {}, "Shared projects work on Windows only so far."};
}
#endif

/// What git said, for people. `repo` may be empty.
std::string plain(const Ran& r, const std::string& repo) {
    const std::string l = lower(r.said);
    const auto has = [&](const char* t) { return l.find(t) != std::string::npos; };
    if (r.code < 0) return r.said;
    if (has("data quota") || has("lfs budget") || has("over its storage") || has("bandwidth limit"))
        return "GitHub's allowance for large files (LFS) is used up for the owner of " + repo + ". It renews each month; more can be bought on GitHub under Billing.";
    if (has("gh001") || has("file size limit")) return "A file is larger than the 100 MB that GitHub takes, and it is in an older version already. It has to be moved to Git LFS in the history (git lfs migrate).";
    if (has("could not resolve host") || has("failed to connect") || has("connection timed out") || has("couldn't connect")) return "No connection to GitHub.";
    if (has("repository not found") || has("not found") || has("error: 403") || has("does not exist") || has("does not appear to be a git repository") || has("access denied"))
        return "Your GitHub account cannot get at " + repo + " yet. Its owner's WorldShaper lets you in the next time it is open.";
    if (has("authentication failed") || has("could not read username") || has("terminal prompts disabled") || has("interactivity has been disabled")) return "Not signed in to GitHub.";
    if (has("no space left") || has("not enough space")) return "The disk is full.";
    if (has("filename too long")) return "The path is too long for Windows. Choose a folder with a shorter one.";
    std::string last;
    for (auto& one : split(r.said, '\n')) {
        one = trimmed(one.substr(one.rfind('\r') == std::string::npos || one.rfind('\r') + 1 == one.size() ? 0 : one.rfind('\r') + 1));
        if (one.rfind("fatal:", 0) == 0 || one.rfind("error:", 0) == 0) return "Git: " + trimmed(one.substr(6));
        if (!one.empty()) last = one;
    }
    return "Git: " + (last.empty() ? "error " + std::to_string(r.code) : last);
}

/// Away with a folder that was only half downloaded. (Git writes some of its files read-only.)
void remove_folder(const fs::path& p) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(p, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code e2;
        fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, e2);
    }
    fs::remove_all(p, ec);
}

/// The rules for large files and for what does not belong into a repository, where there are none yet.
void write_rules(const fs::path& folder) {
    const fs::path rules = folder / ".gitattributes", ignored = folder / ".gitignore";
    const std::string old = read(rules);
    if (old.find("filter=lfs") == std::string::npos) {
        std::string add = old.empty() || old.back() == '\n' ? old : old + "\n";
        add += "# Large files go through Git LFS, the engine's text files do not.\n";
        for (const char* k : kLargeKinds) add += std::string("*.") + k + " filter=lfs diff=lfs merge=lfs -text\n";
        for (const char* k : kTextKinds) add += std::string("*.") + k + " text\n";
        std::ofstream(rules, std::ios::binary) << add;
    }
    std::error_code ec;
    if (!fs::exists(ignored, ec)) std::ofstream(ignored, std::ios::binary) << kIgnored;
}

}  // namespace

// ---- The jobs --------------------------------------------------------------------

struct Repositories::Core {
    std::mutex                             m;
    RepositoryJob                          job;
    std::map<std::string, RepositoryState> states;
    std::string                            author, login;
    std::atomic<bool>                      stop{false};

    void fail(const std::string& why) { std::lock_guard lock(m); job.error = why; }
    void note(const std::string& what) { std::lock_guard lock(m); if (job.error.empty()) job.note = what; }
    bool failed() { std::lock_guard lock(m); return !job.error.empty() || !job.both.empty(); }
    Line progress() {
        return [this](const std::string& l) {
            std::lock_guard lock(m);
            job.step = trimmed(l);
            const auto p = l.find('%');
            std::size_t from = p;
            while (from != std::string::npos && from > 0 && std::isdigit(static_cast<unsigned char>(l[from - 1]))) --from;
            job.part = p != std::string::npos && from < p ? std::clamp(static_cast<float>(std::atoi(l.c_str() + from)) / 100.0f, 0.0f, 1.0f) : -1.0f;
        };
    }
    /// A step that may take long or ask for the sign-in to GitHub.
    Ran long_step(const std::string& folder, const std::vector<std::string>& words) { return git(folder, words, false, {}, progress(), &stop); }

    void look(const std::string& folder, bool ask_github) {
        RepositoryState s;
        s.known = true;
        s.repo  = repo_of(folder);
        if (!s.repo.empty()) {
            { std::lock_guard lock(m); ask_github = ask_github && !job.running; }      // (two that fetch get in each other's way)
            if (ask_github) s.offline = !git(folder, {"fetch", "--quiet", "origin"}, true).ok();
            const Ran r = git(folder, {"--no-optional-locks", "status", "--porcelain=v2", "--branch"}, true);
            for (const auto& l : split(r.out, '\n')) {
                if (l.rfind("# branch.ab ", 0) == 0) std::sscanf(l.c_str(), "# branch.ab +%d -%d", &s.ahead, &s.behind);
                else if (l[0] == '1' || l[0] == '2' || l[0] == 'u' || l[0] == '?') ++s.changed;
            }
        }
        std::lock_guard lock(m);
        states[folder] = s;
    }

    // ---- GitHub itself, as whoever git is signed in as on this computer ----
    struct Key { std::string user, secret; };
    Key key() {
        Key k;
        if (const std::string t = setting("GWS_GITHUB_TEST_KEY", ""); !t.empty()) return {"tester", t};
        const Ran r = git({}, {"credential", "fill"}, false, "protocol=https\nhost=github.com\n\n", {}, &stop);
        if (r.ok()) for (const auto& l : split(r.out, '\n')) {
            if (l.rfind("username=", 0) == 0) k.user = trimmed(l.substr(9));
            if (l.rfind("password=", 0) == 0) k.secret = trimmed(l.substr(9));
        }
        if (k.secret.empty()) fail(r.code < 0 ? r.said : "Not signed in to GitHub.");
        return k;
    }
    static WebAnswer ask(const Key& k, const std::string& method, const std::string& path, const json& body = nullptr) {
        return web_request(method, github_api() + path, {"Authorization: Bearer " + k.secret, "Accept: application/vnd.github+json", "X-GitHub-Api-Version: 2022-11-28", "Content-Type: application/json"},
                           body.is_null() ? std::string() : body.dump());
    }
    static std::string reason(const WebAnswer& a) {
        if (a.status == 0) return "No connection to GitHub.";
        const json j = json::parse(a.body, nullptr, false);
        return "GitHub: " + (j.is_object() && j.contains("message") && j["message"].is_string() ? j["message"].get<std::string>() : "error " + std::to_string(a.status));
    }

    // ---- Steps ----
    std::vector<std::string> as_author(const std::string& folder, std::vector<std::string> words) {
        std::string name, who;
        { std::lock_guard lock(m); name = author; who = login; }
        if (name.empty()) name = "WorldShaper";
        if (!git(folder, {"config", "user.email"}).ok()) words.insert(words.begin(), {"-c", "user.email=" + (who.empty() ? std::string("nobody") : who) + "@users.noreply.github.com"});
        if (!git(folder, {"config", "user.name"}).ok()) words.insert(words.begin(), {"-c", "user.name=" + name});
        return words;
    }

    /// One's own changes as a version on this computer.
    bool commit(const std::string& folder, const std::string& what) {
        write_rules(path_of(folder));
        // A large file that no rule names gets one.
        const Ran list = git(folder, {"-c", "core.quotepath=off", "ls-files", "-z", "--others", "--modified", "--exclude-standard"});
        for (const auto& f : split(list.out, '\0')) {
            std::error_code ec;
            const auto size = fs::file_size(path_of(folder) / path_of(f), ec);
            if (ec || size < large()) continue;
            const Ran rule = git(folder, {"-c", "core.quotepath=off", "check-attr", "-z", "filter", "--", f});
            if (rule.out.find(std::string("filter\0lfs", 10)) == std::string::npos && !git(folder, {"lfs", "track", "--filename", f}).ok()) {
                fail(f + " is too large for GitHub without Git LFS, and Git LFS is not installed.");
                return false;
            }
        }
        if (const Ran r = long_step(folder, {"add", "-A"}); !r.ok()) { fail(plain(r, {})); return false; }
        if (git(folder, {"diff", "--cached", "--quiet"}).ok()) return true;      // nothing of one's own
        const Ran r = git(folder, as_author(folder, {"commit", "--quiet", "-F", "-"}), false, trimmed(what).empty() ? "Changes" : trimmed(what));
        if (!r.ok()) fail(plain(r, {}));
        return r.ok();
    }

    /// What the others sent, together with one's own. Says whether anything came.
    bool newest(const std::string& folder, Whose whose, bool& came) {
        came = false;
        const std::string repo = repo_of(folder);
        if (const Ran r = long_step(folder, {"fetch", "--progress", "origin"}); !r.ok()) { fail(plain(r, repo)); return false; }
        const std::string branch = trimmed(git(folder, {"symbolic-ref", "--short", "HEAD"}).out), there = "refs/remotes/origin/" + branch;
        if (!git(folder, {"rev-parse", "--verify", "--quiet", there}).ok()) return true;      // nobody has sent anything yet
        int mine = 0, theirs = 0;
        std::sscanf(git(folder, {"rev-list", "--left-right", "--count", "HEAD..." + there}).out.c_str(), "%d %d", &mine, &theirs);
        if (!theirs) return true;
        const Ran r = long_step(folder, as_author(folder, {"merge", "--no-edit", "--no-stat", there}));
        if (r.ok()) return came = true;

        std::vector<std::string> both = split(git(folder, {"-c", "core.quotepath=off", "diff", "--name-only", "--diff-filter=U", "-z"}).out, '\0');
        if (both.empty()) {      // it did not begin: files that are changed here and not committed
            if (git(folder, {"rev-parse", "--verify", "--quiet", "MERGE_HEAD"}).ok()) git(folder, {"merge", "--abort"});
            std::vector<std::string> files;
            for (const auto& l : split(r.said, '\n')) if (l[0] == '\t') files.push_back(trimmed(l));
            fail(files.empty() ? plain(r, repo) : "You changed files that have a newer version: " + named(files) + ". Send your changes, then both are brought together.");
            return false;
        }
        if (whose == Whose::Ask) {
            git(folder, {"merge", "--abort"});
            std::lock_guard lock(m);
            job.both = both;
            return false;
        }
        for (const auto& f : both)      // (a file that one side deleted has no version there: then it goes)
            if (!git(folder, {"checkout", whose == Whose::Mine ? "--ours" : "--theirs", "--", f}).ok()) git(folder, {"rm", "--quiet", "--force", "--", f});
            else git(folder, {"add", "--", f});
        const Ran end = git(folder, as_author(folder, {"commit", "--quiet", "--no-edit"}));
        if (!end.ok()) { git(folder, {"merge", "--abort"}); fail(plain(end, repo)); return false; }
        return came = true;
    }

    bool push(const std::string& folder) {
        const Ran r = long_step(folder, {"push", "--progress", "--set-upstream", "origin", "HEAD"});
        if (r.ok()) return true;
        const bool late = r.said.find("fetch first") != std::string::npos || r.said.find("non-fast-forward") != std::string::npos;
        fail(late ? "Somebody sent something at the same moment. Send again." : plain(r, repo_of(folder)));
        return false;
    }

    /// An invitation to the repository that waits on GitHub, accepted: who downloads a project wants it.
    bool accept_invitation(const std::string& repo) {
        const Key k = key();
        if (k.secret.empty()) return false;
        const WebAnswer a = ask(k, "GET", "/user/repository_invitations?per_page=100");
        const json all = json::parse(a.body, nullptr, false);
        if (!a.ok() || !all.is_array()) return false;
        for (const auto& i : all) {
            const json r = i.value("repository", json::object());
            if (r.contains("full_name") && r["full_name"].is_string() && lower(r["full_name"]) == lower(repo) && i.contains("id") && i["id"].is_number_integer())
                return ask(k, "PATCH", "/user/repository_invitations/" + std::to_string(i["id"].get<long long>())).ok();
        }
        return false;
    }
};

Repositories::Repositories() : core_(std::make_shared<Core>()) {}
Repositories::~Repositories() { core_->stop = true; }

const RepositoryJob& Repositories::job() {
    std::lock_guard lock(core_->m);
    return view_ = core_->job;
}

RepositoryState Repositories::state(const std::string& folder) {
    {
        std::lock_guard lock(core_->m);
        const auto [it, fresh] = core_->states.try_emplace(folder);
        if (!fresh) return it->second;
    }
    looks_.add([c = core_, folder] { c->look(folder, false); c->look(folder, true); });
    return {};
}
void Repositories::look_again(const std::string& folder) { looks_.add([c = core_, folder] { c->look(folder, true); }); }
void Repositories::clear_message() {
    std::lock_guard lock(core_->m);
    core_->job.error.clear();
    core_->job.note.clear();
    core_->job.both.clear();
}
void Repositories::stop() { core_->stop = true; }
void Repositories::set_author(const std::string& name, const std::string& github_login) {
    std::lock_guard lock(core_->m);
    core_->author = name;
    core_->login  = github_login;
}

void Repositories::start(std::string what, std::string folder, std::function<void(Core&)> work) {
    {
        std::lock_guard lock(core_->m);
        if (core_->job.running) return;      // one at a time; the buttons are off meanwhile
        const int number = core_->job.number;
        core_->job = {};
        core_->job.running = true;
        core_->job.number  = number;
        core_->job.what    = std::move(what);
        core_->job.folder  = std::move(folder);
        core_->stop        = false;
    }
    worker_.add([c = core_, work = std::move(work)] {
        try { work(*c); } catch (const std::exception& e) { c->fail(e.what()); }
        std::string folder;
        {
            std::lock_guard lock(c->m);
            if (c->stop) { c->job.error.clear(); c->job.note = "Stopped."; c->job.both.clear(); }
            folder = c->job.folder;
        }
        if (!folder.empty() && !repo_of(folder).empty()) c->look(folder, false);
        std::lock_guard lock(c->m);
        c->job.running = false;
        c->job.step.clear();
        ++c->job.number;
    });
}

void Repositories::download(const std::string& repo, const std::string& parent) {
    const std::string name = repo.substr(repo.find('/') + 1);
    start("Downloading " + name, {}, [repo, parent, name](Core& c) {
        if (!valid_repo(repo)) { c.fail("This is not a repository on GitHub."); return; }
        std::error_code ec;
        const fs::path in = path_of(parent), to = in / path_of(name), half = in / path_of("." + name + ".downloading");
        const auto here = [&] { std::lock_guard lock(c.m); c.job.folder = text_of(to); };
        if (fs::exists(to, ec) && !fs::is_empty(to, ec)) {
            if (lower(repo_of(text_of(to))) == lower(repo)) { here(); c.note("It is on this computer already."); }
            else c.fail("There is another folder with this name: " + text_of(to));
            return;
        }
        fs::create_directories(in, ec);
        if (fs::exists(half, ec)) remove_folder(half);      // what was left when it was stopped
        const std::vector<std::string> words{"clone", "--progress", "-c", "core.longpaths=true", "--", address_of(repo), text_of(half)};
        Ran r = c.long_step(parent, words);
        if (!r.ok() && !c.stop) {
            const std::string why = plain(r, repo);
            if (why.find("cannot get at") != std::string::npos && c.accept_invitation(repo)) {
                remove_folder(half);
                r = c.long_step(parent, words);
            }
        }
        if (!r.ok()) { remove_folder(half); c.fail(plain(r, repo)); return; }
        fs::remove(to, ec);      // (an empty folder)
        fs::rename(half, to, ec);
        if (ec) { c.fail("It was downloaded, but could not be put at " + text_of(to) + ": " + ec.message()); return; }
        here();
        c.note(name + " is on this computer now.");
    });
}

void Repositories::get_newest(const std::string& folder, Whose whose) {
    start("Getting the newest version", folder, [folder, whose](Core& c) {
        bool came = false;
        // To say whose files count, one's own have to be a version first.
        if (whose != Whose::Ask && !c.commit(folder, "Changes")) return;
        if (c.newest(folder, whose, came)) c.note(came ? "This is the newest version now." : "You have the newest version.");
    });
}

void Repositories::send(const std::string& folder, const std::string& what_changed, Whose whose) {
    start("Sending your changes", folder, [folder, what_changed, whose](Core& c) {
        bool came = false;
        if (c.commit(folder, what_changed) && c.newest(folder, whose, came) && c.push(folder))
            c.note(came ? "Sent, together with what the others had changed." : "Your changes are on GitHub.");
    });
}

void Repositories::publish(const std::string& folder, const std::string& name) {
    start("Putting " + name + " on GitHub", folder, [folder, name](Core& c) {
        std::string repo = repo_of(folder);
        if (repo.empty()) {
            std::string as;
            for (const char ch : name) as += std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_' || ch == '.' ? ch : '-';
            as = as.substr(0, 100);
            std::error_code ec;
            if (!fs::exists(path_of(folder) / ".git", ec) && !git(folder, {"init", "--quiet", "-b", "main"}).ok()) { c.fail("Git could not be set up in this folder."); return; }
            if (!git(folder, {"lfs", "install", "--local"}).ok()) { c.fail("Git LFS is missing. It comes with Git for Windows."); return; }
            if (!c.commit(folder, "First version")) return;
            const Core::Key k = c.key();
            if (k.secret.empty()) return;
            const WebAnswer a = c.ask(k, "POST", "/user/repos", {{"name", as}, {"private", true}});
            const json j = json::parse(a.body, nullptr, false);
            repo = j.is_object() && j.contains("full_name") && j["full_name"].is_string() ? j["full_name"].get<std::string>() : std::string();
            if (!a.ok() || !valid_repo(repo)) {
                c.fail(a.status == 422 ? "You have a repository named " + as + " on GitHub already. Give the project another name." : c.reason(a));
                return;
            }
            git(folder, {"remote", "remove", "origin"});
            if (const Ran r = git(folder, {"remote", "add", "origin", address_of(repo)}); !r.ok()) { c.fail(plain(r, repo)); return; }
        } else if (bool came = false; !c.commit(folder, "Changes") || !c.newest(folder, Whose::Ask, came)) return;
        if (!c.push(folder)) return;
        { std::lock_guard lock(c.m); c.job.published = repo; }
        c.note("The project is on GitHub: " + repo);
    });
}

void Repositories::set_access(const std::string& repo, const std::vector<std::string>& in, const std::vector<std::string>& out) {
    start("Setting who has access to " + repo, {}, [repo, in, out](Core& c) {
        if (!valid_repo(repo)) return;
        const Core::Key k = c.key();
        if (k.secret.empty()) return;
        std::vector<std::string> bad;
        std::string why;
        const auto set = [&](const std::string& who, bool may) {
            if (!valid_repo(who + "/x") || lower(who) == lower(repo.substr(0, repo.find('/')))) return;      // (the owner has it)
            const WebAnswer a = may ? c.ask(k, "PUT", "/repos/" + repo + "/collaborators/" + who, {{"permission", "push"}})
                                    : c.ask(k, "DELETE", "/repos/" + repo + "/collaborators/" + who);
            if (a.ok()) return;
            bad.push_back(who);
            why = a.status == 403 || a.status == 404 ? "Only who owns " + repo + " can change that." : c.reason(a);
        };
        for (const auto& who : in) set(who, true);
        for (const auto& who : out) set(who, false);
        if (bad.empty()) c.note("Everybody in the group with a GitHub account has access to " + repo + ".");
        else c.fail("The access of " + named(bad) + " could not be changed. " + why);
    });
}

GitAnswer ask_git(const std::string& folder, const std::vector<std::string>& words, bool may_ask) {
    const Ran r = git(folder, words, !may_ask);
    return {r.ok(), r.out, r.ok() ? std::string() : plain(r, Repositories::repo_of(folder))};
}

bool Repositories::has_git() {
#ifdef _WIN32
    return !git_program().empty();
#else
    return false;
#endif
}
void Repositories::get_git() { Account::open_page()("https://git-scm.com/download/win"); }

bool Repositories::valid_repo(const std::string& repo) {
    const auto cut = repo.find('/');
    if (cut == std::string::npos || cut == 0 || cut > 39 || repo[0] == '-') return false;
    const std::string owner = repo.substr(0, cut), name = repo.substr(cut + 1);
    if (name.empty() || name.size() > 100 || name == "." || name == ".." || name[0] == '-') return false;
    return std::all_of(owner.begin(), owner.end(), [](unsigned char c) { return std::isalnum(c) || c == '-'; }) &&
           std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_' || c == '.'; });
}

std::string Repositories::repo_of(const std::string& folder) {
    std::istringstream config(read(path_of(folder) / ".git" / "config"));
    bool origin = false;
    for (std::string l; std::getline(config, l);) {
        l = trimmed(l);
        if (!l.empty() && l[0] == '[') { origin = l == "[remote \"origin\"]"; continue; }
        if (!origin || l.rfind("url", 0) != 0 || l.find('=') == std::string::npos) continue;
        std::string url = trimmed(l.substr(l.find('=') + 1));
        for (const std::string& start : {github(), std::string("https://github.com/"), std::string("git@github.com:"), std::string("ssh://git@github.com/")}) {
            if (url.rfind(start, 0) != 0) continue;
            std::string repo = url.substr(start.size());
            while (!repo.empty() && repo.back() == '/') repo.pop_back();
            if (repo.size() > 4 && repo.compare(repo.size() - 4, 4, ".git") == 0) repo.resize(repo.size() - 4);
            if (valid_repo(repo)) return repo;
        }
    }
    return {};
}

}  // namespace worldshaper
