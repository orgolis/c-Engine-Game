#pragma once
// What the C++ and the C# script host need from the system, in one form for Windows and
// Linux: loading what was built, and running the compiler.

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace schizo::editor::script_os {

#ifdef _WIN32

using Library = HMODULE;
constexpr const char* kLibrary = ".dll";
// -static: the C++ runtime inside the DLL, so it depends on nothing but
// Windows (the compiler's own runtime DLLs are not the engine's).
constexpr const char* kForGame = " -static";

inline Library open_library(const std::string& path, std::string& err) {
    Library mod = LoadLibraryA(path.c_str());
    if (!mod) err = "LoadLibrary failed (err " + std::to_string(static_cast<unsigned long>(GetLastError())) + ")";
    return mod;
}
inline void  close_library(Library mod) { FreeLibrary(mod); }
inline void* find_in(Library mod, const char* name) { return reinterpret_cast<void*>(GetProcAddress(mod, name)); }
inline unsigned long process_number() { return GetCurrentProcessId(); }

inline std::string in_quotes(const std::string& s) { return "\"" + s + "\""; }
inline FILE* start_command(const std::string& cmd) {
    // cmd.exe strips the outer quote pair. Keep the compiler and the script's
    // own quoted paths intact, including installs/projects containing spaces.
    return _popen(("\"" + cmd + " 2>&1\"").c_str(), "r");
}
inline int end_command(FILE* p) { return _pclose(p); }

// Where PATH has it. A complete path stays what it is.
inline std::filesystem::path program_file(const std::string& name) {
    char resolved[MAX_PATH]{};
    SearchPathA(nullptr, name.c_str(), ".exe", MAX_PATH, resolved, nullptr);
    return resolved[0] ? resolved : name;
}

#else

using Library = void*;
constexpr const char* kLibrary = ".so";
constexpr const char* kForGame = "";     // (the game's own program needs the system's C++ runtime too)

inline Library open_library(const std::string& path, std::string& err) {
    // (without a folder in its name it would be looked for among the system's)
    Library mod = dlopen(std::filesystem::absolute(path).c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!mod) { const char* why = dlerror(); err = std::string("the built script does not load: ") + (why ? why : "no reason given"); }
    return mod;
}
inline void  close_library(Library mod) { dlclose(mod); }
inline void* find_in(Library mod, const char* name) { return dlsym(mod, name); }
inline unsigned long process_number() { return static_cast<unsigned long>(getpid()); }

inline std::string in_quotes(const std::string& s) {
    std::string q = "'";
    for (const char c : s) { if (c == '\'') q += "'\\''"; else q += c; }
    return q + "'";
}
inline FILE* start_command(const std::string& cmd) { return popen((cmd + " 2>&1").c_str(), "r"); }
inline int end_command(FILE* p) { return pclose(p); }

inline std::filesystem::path program_file(const std::string& name) {
    namespace fs = std::filesystem;
    if (name.find('/') != std::string::npos) return name;
    const char* path = std::getenv("PATH");
    std::istringstream folders(path ? path : "");
    std::error_code ec;
    for (std::string folder; std::getline(folders, folder, ':');)
        if (const fs::path file = fs::path(folder) / name; fs::is_regular_file(file, ec)) return file;
    return name;
}

#endif

// Run a command line, capture combined stdout+stderr, return exit code.
inline int run_capture(const std::string& cmd, std::string& out) {
    out.clear();
    FILE* p = start_command(cmd);
    if (!p) return -1;
    char buf[512];
    while (fgets(buf, sizeof buf, p)) out += buf;
    return end_command(p);
}

}  // namespace schizo::editor::script_os
