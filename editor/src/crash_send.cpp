// Asking a player for a crash report, and sending it. See crash_send.h.
#include "crash_send.h"

#include "shared_store.h"
#include "system_words.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "linux_ask.h"

#include <unistd.h>
#endif

namespace schizo::editor::crash_send {
namespace fs = std::filesystem;
namespace {

constexpr const char* kBegin = "crash_report_";

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream o;
    o << in.rdbuf();
    return o.str();
}
std::string text_of(const fs::path& p) { const std::u8string s = p.generic_u8string(); return {s.begin(), s.end()}; }
std::string one_line(std::string s) {
    std::replace_if(s.begin(), s.end(), [](char c) { return c == '\n' || c == '\r'; }, ' ');
    return s;
}
bool same_letter(char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }

/// Every `what` in the text, in large or small letters. `whole`: only where no letter or digit touches it.
void put_instead(std::string& text, const std::string& what, const std::string& instead, bool whole) {
    if (what.size() < 2) return;
    auto part_of_word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || (static_cast<unsigned char>(c) & 0x80); };
    std::string out;
    size_t from = 0;
    for (auto it = text.begin();;) {
        it = std::search(it, text.end(), what.begin(), what.end(), same_letter);
        if (it == text.end()) break;
        const size_t at = static_cast<size_t>(it - text.begin()), end = at + what.size();
        it += static_cast<std::ptrdiff_t>(what.size());
        if (whole && ((at > 0 && part_of_word(text[at - 1])) || (end < text.size() && part_of_word(text[end])))) continue;
        out.append(text, from, at - from);
        out += instead;
        from = end;
    }
    text = out + text.substr(from);
}

#ifdef _WIN32
std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

struct Asking {
    std::string  title, report;                     // the report as it would be sent, without the player's words
    std::wstring words;
    bool         yes = false, never = false;
};
enum : int { kWords = 101, kReport = 102, kNever = 103 };

INT_PTR CALLBACK window(HWND w, UINT message, WPARAM wp, LPARAM lp) {
    auto* a = reinterpret_cast<Asking*>(GetWindowLongPtrW(w, GWLP_USERDATA));
    switch (message) {
        case WM_INITDIALOG: {
            a = reinterpret_cast<Asking*>(lp);
            SetWindowLongPtrW(w, GWLP_USERDATA, lp);
            SetWindowTextW(w, wide(a->title).c_str());
            NONCLIENTMETRICSW m{};
            m.cbSize = sizeof m;
            static const HFONT own = SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0) ? CreateFontIndirectW(&m.lfMessageFont) : nullptr;
            auto font = reinterpret_cast<WPARAM>(own ? static_cast<HGDIOBJ>(own) : GetStockObject(DEFAULT_GUI_FONT));
            RECT r{};
            GetClientRect(w, &r);
            const int width = r.right - 24;
            auto add = [&](const wchar_t* kind, const wchar_t* text, DWORD style, int id, int x, int y, int cx, int cy) {
                HWND c = CreateWindowExW(kind[0] == L'E' ? WS_EX_CLIENTEDGE : 0, kind, text, WS_CHILD | WS_VISIBLE | style, x, y, cx, cy, w,
                                         reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
                SendMessageW(c, WM_SETFONT, font, TRUE);
                return c;
            };
            add(L"STATIC", wide(system_words("The game closed unexpectedly last time. Do you want to send this report to those who make it, so that they can repair it?", "Das Spiel wurde beim letzten Mal unerwartet beendet. Möchtest du diesen Bericht an die Entwickler schicken, damit sie den Fehler beheben können?")).c_str(), 0, 0, 12, 12, width, 34);
            add(L"STATIC", wide(system_words("What did you do just before? (you can leave this empty)", "Was hast du kurz davor gemacht? (kann leer bleiben)")).c_str(), 0, 0, 12, 52, width, 16);
            HWND words = add(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, kWords, 12, 70, width, 22);
            SendMessageW(words, EM_LIMITTEXT, 500, 0);
            add(L"STATIC", wide(system_words("This is all that is sent. Your name and your computer's name are not in it:", "Mehr wird nicht verschickt. Dein Name und der deines Computers stehen nicht darin:")).c_str(), 0, 0, 12, 102, width, 16);
            std::string lines;
            for (char c : a->report) { if (c == '\n') lines += '\r'; if (c != '\r') lines += c; }
            HWND report = add(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL, kReport, 12, 120, width, r.bottom - 120 - 52);
            SendMessageW(report, EM_LIMITTEXT, 0, 0);
            SetWindowTextW(report, wide(lines).c_str());
            const int y = r.bottom - 38;
            add(L"BUTTON", wide(system_words("Do not ask again", "Nicht mehr fragen")).c_str(), WS_TABSTOP | BS_AUTOCHECKBOX, kNever, 12, y + 4, 200, 20);
            add(L"BUTTON", wide(system_words("Send", "Senden")).c_str(), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, r.right - 12 - 110 - 8 - 110, y, 110, 26);
            add(L"BUTTON", wide(system_words("Do not send", "Nicht senden")).c_str(), WS_TABSTOP, IDCANCEL, r.right - 12 - 110, y, 110, 26);
            SetForegroundWindow(w);
            SetFocus(words);
            return FALSE;                                       // (the focus is set)
        }
        case WM_COMMAND:
            if (LOWORD(wp) != IDOK && LOWORD(wp) != IDCANCEL) return FALSE;
            a->yes = LOWORD(wp) == IDOK;
            a->never = IsDlgButtonChecked(w, kNever) == BST_CHECKED;
            a->words.resize(600);
            a->words.resize(GetDlgItemTextW(w, kWords, a->words.data(), 600));
            EndDialog(w, 0);
            return TRUE;
        default: return FALSE;
    }
}
/// False: the window could not be shown.
bool ask(Asking& a) {
    alignas(4) struct { DLGTEMPLATE d; WORD menu, window_class, title; } t{};
    t.d.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_CENTER | DS_MODALFRAME;
    t.d.cx = 380;                                              // (in units of the system's letters)
    t.d.cy = 250;
    return DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &t.d, nullptr, window, reinterpret_cast<LPARAM>(&a)) != -1;
}
#endif

}  // namespace

fs::path waiting(const fs::path& reports, const std::string& project, const fs::path& state) {
    std::string last;
    std::istringstream in(read_file(state));
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("never", 0) == 0) return {};
        if (line.rfind("asked ", 0) == 0) last = line.substr(6);
    }
    while (!last.empty() && last.back() == '\r') last.pop_back();
    std::vector<fs::path> newer;                               // their names begin with the time
    std::error_code ec;
    for (fs::directory_iterator it(reports, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = text_of(it->path().filename());
        if (name.rfind(kBegin, 0) == 0 && it->path().extension() == ".txt" && name > last) newer.push_back(it->path());
    }
    std::sort(newer.begin(), newer.end(), std::greater<>());
    for (const fs::path& p : newer) {
        std::ifstream f(p, std::ios::binary);
        std::string line;
        for (int i = 0; i < 20 && std::getline(f, line); ++i) {
            while (!line.empty() && line.back() == '\r') line.pop_back();
            if (line == "project: " + project) return p;
        }
    }
    return {};
}

void asked(const fs::path& state, const fs::path& report, bool never_again) {
    std::error_code ec;
    fs::create_directories(state.parent_path(), ec);
    std::ofstream f(state, std::ios::binary | std::ios::trunc);
    f << "asked " << text_of(report.filename()) << "\n";
    if (never_again) f << "never\n";
}

Owner this_owner() {
    Owner o;
#ifdef _WIN32
    wchar_t t[1024];
    if (const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", t, 1024); n > 0 && n < 1024) o.home = narrow(t);
    if (const DWORD n = GetEnvironmentVariableW(L"USERNAME", t, 1024); n > 0 && n < 1024) o.user = narrow(t);
    if (const DWORD n = GetEnvironmentVariableW(L"COMPUTERNAME", t, 1024); n > 0 && n < 1024) o.computer = narrow(t);
#else
    if (const char* v = std::getenv("HOME")) o.home = v;
    if (const char* v = std::getenv("USER")) o.user = v;
    char name[256] = {};
    if (gethostname(name, sizeof name - 1) == 0) o.computer = name;
#endif
    return o;
}

std::string text_to_send(const std::string& report, const std::string& title, const std::string& version, const std::string& words,
                         const Owner& owner) {
    std::string text = report;
    // The home folder in both ways of writing it, then the names wherever else they stand.
    std::string slashes = owner.home;
    std::replace(slashes.begin(), slashes.end(), '\\', '/');
    put_instead(text, owner.home, "<home>", false);
    put_instead(text, slashes, "<home>", false);
    put_instead(text, owner.computer, "<computer>", true);      // (first: it may have the user's name in it)
    put_instead(text, owner.user, "<user>", true);
    std::string head = "game:    " + one_line(title) + " " + one_line(version) + "\n";
    if (!words.empty()) head += "player:  " + one_line(words) + "\n";
    return head + text;
}

bool usable_address(const std::string& address) {
    if (address.find_first_of(" \t\r\n\"\\") != std::string::npos) return false;
    if (address.rfind("https://", 0) == 0) return address.size() > 11;
    if (address.rfind("http://", 0) != 0) return false;
    // Without encryption only where nobody is in between.
    const std::string host = address.substr(7, address.find_first_of(":/", 7) - 7);
    if (host == "localhost" || host.rfind("127.", 0) == 0 || host.rfind("10.", 0) == 0 || host.rfind("192.168.", 0) == 0) return true;
    return host.rfind("172.", 0) == 0 && std::atoi(host.c_str() + 4) >= 16 && std::atoi(host.c_str() + 4) <= 31;
}

std::string request(const std::string& address, const fs::path& file, const std::string& title, const std::string& version) {
    using gws::assets::curl_quoted;
    std::string what = "silent\nfail\nconnect-timeout = 8\nmax-time = 30\nurl = " + curl_quoted(address) + "\n";
    const bool discord = address.find("://discord.com/api/webhooks/") != std::string::npos || address.find("://discordapp.com/api/webhooks/") != std::string::npos;
    if (discord) {
        what += "form-string = " + curl_quoted("content=Crash report: " + one_line(title) + " " + one_line(version)) + "\n";
        what += "form = " + curl_quoted("file=@" + text_of(file) + ";type=text/plain;filename=" + text_of(file.filename())) + "\n";
    } else {
        what += "header = " + curl_quoted("Content-Type: text/plain; charset=utf-8") + "\n";
        what += "data-binary = " + curl_quoted("@" + text_of(file)) + "\n";
    }
    return what;
}

bool send(const std::string& address, const std::string& text, const std::string& title, const std::string& version) {
    if (!usable_address(address)) return false;
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / ("gws_report_" + std::to_string(static_cast<uint64_t>(fs::file_time_type::clock::now().time_since_epoch().count())));
    fs::create_directories(dir, ec);
    const fs::path file = dir / "crash_report.txt";
    { std::ofstream f(file, std::ios::binary); f << text; }
    const bool sent = gws::assets::run_curl(request(address, file, title, version)) == 0;
    fs::remove_all(dir, ec);
    return sent;
}

void ask_at_start(const fs::path& reports, const std::string& project, const fs::path& state, const std::string& address,
                  const std::string& title, const std::string& version, bool quiet) {
    if (quiet || address.empty() || !usable_address(address)) return;
    const fs::path report = waiting(reports, project, state);
    if (report.empty()) return;
    const std::string raw = read_file(report);
    std::string words;
    bool yes = false;
#ifdef _WIN32
    Asking a;
    a.title = title;
    a.report = text_to_send(raw, title, version, "", this_owner());
    if (!ask(a)) return;
    asked(state, report, a.never);
    yes = a.yes;
    words = narrow(a.words);
#else
    std::error_code ec;
    const fs::path shown = fs::temp_directory_path(ec) / ("gws_report_" + std::to_string(getpid()) + ".txt");
    { std::ofstream f(shown, std::ios::binary); f << text_to_send(raw, title, version, "", this_owner()); }
    const auto answer = linux_ask::ask_about(title,
        system_words("The game closed unexpectedly last time. Do you want to send this report to those who make it, so that they can repair it? "
                     "This is all that is sent; your name and your computer's name are not in it.",
                     "Das Spiel wurde beim letzten Mal unerwartet beendet. Möchtest du diesen Bericht an die Entwickler schicken, damit sie den Fehler "
                     "beheben können? Mehr wird nicht verschickt; dein Name und der deines Computers stehen nicht darin."),
        shown.string(), system_words("Send", "Senden"), system_words("Do not send", "Nicht senden"), system_words("Do not ask again", "Nicht mehr fragen"));
    fs::remove(shown, ec);
    if (answer == linux_ask::Answer::None) return;             // nobody could be asked: the next start tries again
    asked(state, report, answer == linux_ask::Answer::Never);
    yes = answer == linux_ask::Answer::Yes;
    if (yes) words = linux_ask::line(title, system_words("What did you do just before? (you can leave this empty)", "Was hast du kurz davor gemacht? (kann leer bleiben)"));
#endif
    if (!yes) return;
    // The player plays meanwhile; the program's end does not wait for a network that is not there.
    std::thread([address, title, version, text = text_to_send(raw, title, version, words, this_owner())] {
        const bool sent = send(address, text, title, version);
        spdlog::info("[report] the crash report was {}", sent ? "sent" : "not sent: no answer from its address");
    }).detach();
}

}  // namespace schizo::editor::crash_send
