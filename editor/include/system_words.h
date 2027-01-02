#pragma once
// What a game says in windows of the system, before it is running and has its own texts: in
// German on a German Windows, else in English.

#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace schizo::editor {

inline bool system_is_german() {
#ifdef _WIN32
    static const bool german = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_GERMAN;
    return german;
#else
    return false;
#endif
}
inline std::string system_words(const char* en, const char* de) { return system_is_german() ? de : en; }

}  // namespace schizo::editor
