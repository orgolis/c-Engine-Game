#pragma once
// ============================================================================
// Questions to a player on Linux, before the game has a window
// ============================================================================
//
// Through zenity (GNOME and most others; Steam brings it along) or kdialog (KDE), whichever is
// there. With neither, or with no screen, nothing is asked and nothing is shown.

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace schizo::editor::linux_ask {

inline std::string in_quotes(const std::string& s) {
    std::string out = "'";
    for (char c : s) { if (c == '\'') out += "'\\''"; else out += c; }
    return out + "'";
}

/// Runs it and returns its exit code (-1: it did not run); `said` is what it printed.
inline int run(const std::string& command, std::string* said = nullptr) {
    FILE* p = popen((command + " 2>/dev/null").c_str(), "r");
    if (!p) return -1;
    std::string out;
    char buf[512];
    while (std::fgets(buf, sizeof buf, p)) out += buf;
    while (!out.empty() && out.back() == '\n') out.pop_back();
    if (said) *said = out;
    const int code = pclose(p);
    return WIFEXITED(code) ? WEXITSTATUS(code) : -1;
}

enum class Tool { None, Zenity, Kdialog };
inline Tool tool() {
    static const Tool t = [] {
        const char *x = std::getenv("DISPLAY"), *wayland = std::getenv("WAYLAND_DISPLAY");
        if (!(x && *x) && !(wayland && *wayland)) return Tool::None;
        const auto there = [](const char* name) { return run(std::string("command -v ") + name) == 0; };
        const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
        const bool kde = desktop && std::string(desktop).find("KDE") != std::string::npos;
        if (kde && there("kdialog")) return Tool::Kdialog;
        if (there("zenity")) return Tool::Zenity;
        return there("kdialog") ? Tool::Kdialog : Tool::None;
    }();
    return t;
}

inline void tell(const std::string& title, const std::string& text) {
    if (tool() == Tool::Zenity) run("zenity --info --no-markup --width=420 --title=" + in_quotes(title) + " --text=" + in_quotes(text));
    if (tool() == Tool::Kdialog) run("kdialog --title " + in_quotes(title) + " --msgbox " + in_quotes(text));
}

enum class Answer { None, Yes, No, Never };
/// Shows `file` under the question. None: it could not be asked.
inline Answer ask_about(const std::string& title, const std::string& question, const std::string& file,
                        const std::string& yes, const std::string& no, const std::string& never) {
    if (tool() == Tool::Zenity) {
        // The question stands in the text itself: this kind of window has no line above it.
        std::string said;
        const int code = run("{ printf '%s\\n\\n' " + in_quotes(question) + "; cat " + in_quotes(file) + "; } | zenity --text-info --width=760 --height=560 --title=" +
                             in_quotes(title) + " --ok-label=" + in_quotes(yes) + " --cancel-label=" + in_quotes(no) + " --extra-button=" + in_quotes(never), &said);
        if (code == 0) return Answer::Yes;
        if (code != 1) return Answer::None;
        return said == never ? Answer::Never : Answer::No;
    }
    if (tool() == Tool::Kdialog) {
        if (run("kdialog --title " + in_quotes(title) + " --textbox " + in_quotes(file) + " 760 560") < 0) return Answer::None;
        switch (run("kdialog --title " + in_quotes(title) + " --yes-label " + in_quotes(yes) + " --no-label " + in_quotes(no) + " --cancel-label " +
                    in_quotes(never) + " --yesnocancel " + in_quotes(question))) {
            case 0: return Answer::Yes;
            case 1: return Answer::No;
            case 2: return Answer::Never;
            default: return Answer::None;
        }
    }
    return Answer::None;
}

/// A line of text; empty when there was none.
inline std::string line(const std::string& title, const std::string& question) {
    std::string said;
    int code = -1;
    if (tool() == Tool::Zenity) code = run("zenity --entry --width=520 --title=" + in_quotes(title) + " --text=" + in_quotes(question), &said);
    if (tool() == Tool::Kdialog) code = run("kdialog --title " + in_quotes(title) + " --inputbox " + in_quotes(question), &said);
    return code == 0 ? said : std::string();
}

}  // namespace schizo::editor::linux_ask
