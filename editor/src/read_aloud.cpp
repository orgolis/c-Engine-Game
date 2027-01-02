#include "read_aloud.h"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sapi.h>
#else
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace schizo::editor {

namespace {

/// Without the marks for colours and bold letters, and without blanks that only make room.
std::string as_spoken(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '<') if (const auto end = s.find('>', i); end != std::string_view::npos) { i = end; continue; }
        const char c = s[i] == '\n' ? ',' : s[i];
        if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
        out += c;
    }
    return out;
}

#ifdef _WIN32
/// The number Windows gives a language, in hex; "" leaves the choice to the system.
const char* language_number(const std::string& language) {
    static constexpr struct { const char* word; const char* number; } kAll[] = {
        {"en", "409"}, {"de", "407"}, {"fr", "40C"}, {"es", "40A"}, {"it", "410"}, {"pt", "416"}, {"pl", "415"}, {"nl", "413"}, {"ru", "419"},
        {"tr", "41F"}, {"sv", "41D"}, {"cs", "405"}, {"ja", "411"}, {"ko", "412"}, {"zh", "804"}, {"ar", "401"}, {"he", "40D"}, {"uk", "422"}};
    const std::string word = language.substr(0, language.find_first_of("-_"));
    for (const auto& l : kAll) if (word == l.word) return l.number;
    return "";
}
std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}
/// As the voice wants it, with its language. Letters that mean something there are written out.
std::string as_xml(const std::string& text, const std::string& language) {
    std::string out;
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else out += c;
    }
    const std::string number = language_number(language);
    return number.empty() ? out : "<lang langid=\"" + number + "\">" + out + "</lang>";
}
#endif

}  // namespace

void ReadAloud::say(std::string text, const std::string& language) {
    text = as_spoken(text);
    if (text.empty()) return;
    said_ = text;
    if (std::getenv("GWS_TEST_NO_VOICE")) return;
    {
        std::lock_guard guard(lock_);
        next_ = std::move(text);
        language_ = language;
        fresh_ = true;
        over_ = false;
    }
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    wake_.notify_one();
}

void ReadAloud::stop() {
    said_.clear();
    if (!thread_.joinable()) return;
    { std::lock_guard guard(lock_); over_ = true; }
    wake_.notify_one();
    thread_.join();
}

void ReadAloud::run() {
#ifdef _WIN32
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    ISpVoice* voice = nullptr;
    (void)CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, reinterpret_cast<void**>(&voice));
#endif
    for (;;) {
        std::string text, language;
        {
            std::unique_lock guard(lock_);
            wake_.wait(guard, [&] { return fresh_ || over_; });
            if (over_) break;
            text = std::move(next_);
            language = language_;
            fresh_ = false;
        }
#ifdef _WIN32
        // (A language without a voice on this computer is refused: then the usual voice reads it.)
        if (voice && FAILED(voice->Speak(wide(as_xml(text, language)).c_str(), SPF_ASYNC | SPF_PURGEBEFORESPEAK | SPF_IS_XML, nullptr)))
            voice->Speak(wide(text).c_str(), SPF_ASYNC | SPF_PURGEBEFORESPEAK | SPF_IS_NOT_XML, nullptr);
#else
        const auto start = [](std::initializer_list<const char*> words) {
            std::vector<char*> args;
            for (const char* w : words) args.push_back(const_cast<char*>(w));
            args.push_back(nullptr);
            pid_t child = 0;
            if (posix_spawnp(&child, args[0], nullptr, nullptr, args.data(), environ) == 0) waitpid(child, nullptr, 0);
        };
        start({"spd-say", "--cancel"});
        if (language.empty()) start({"spd-say", "--", text.c_str()});
        else start({"spd-say", "-l", language.c_str(), "--", text.c_str()});
#endif
    }
#ifdef _WIN32
    if (voice) { voice->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr); voice->Release(); }
    if (com) CoUninitialize();
#endif
}

}  // namespace schizo::editor
