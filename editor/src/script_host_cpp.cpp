// ============================================================
// Native C++ script backend — g++ -> DLL (.so on Linux) hot swap (Stage 12)
// ============================================================
//
// A user .cpp (including assets/scripts/schizo_script.h) is compiled with the
// system g++ into script_cache/<name>_<n>.dll (.so), loaded, and its exported
// on_start/on_update called with the SAME ScriptApi table every backend uses.
// Hot reload: the ScriptSystem re-creates the instance on file change; each
// compile targets a FRESH dll name (Windows locks loaded DLLs), the old module
// is freed and its file best-effort deleted on instance destruction.
//
// Compile errors are captured (g++ stderr) and surfaced in the Inspector.
// Native code runs in-process: a crashing script crashes the editor — that is
// the documented trade-off of the native backend.

#include "script_system.h"
#include "game_export.h"     // prebuilt_key
#include "project_paths.h"   // engine_scripts_dir
#include "script_os.h"

#include "playtest/chance.h"

#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <array>
#include <string>

// Layout guard: the shipped SDK header must stay binary-identical to the
// editor's ScriptApi. A drift breaks user scripts at runtime — fail the
// EDITOR build instead.
#include "../../assets/scripts/schizo_script.h"
#include <cstddef>
#include <cstdint>
static_assert(sizeof(SchizoScriptApi) == sizeof(schizo::editor::ScriptApi),
              "schizo_script.h drifted from script_api.h (size)");
static_assert(offsetof(SchizoScriptApi, time) ==
              offsetof(schizo::editor::ScriptApi, time),
              "schizo_script.h drifted from script_api.h (time)");
static_assert(offsetof(SchizoScriptApi, spawn_primitive) ==
              offsetof(schizo::editor::ScriptApi, spawn_primitive),
              "schizo_script.h drifted from script_api.h (spawn_primitive)");
static_assert(offsetof(SchizoScriptApi, audio_stop) ==
              offsetof(schizo::editor::ScriptApi, audio_stop),
              "schizo_script.h drifted from script_api.h (audio_stop)");
static_assert(offsetof(SchizoScriptApi, use_item) ==
              offsetof(schizo::editor::ScriptApi, use_item),
              "schizo_script.h drifted from script_api.h (use_item)");
static_assert(offsetof(SchizoScriptApi, interact) ==
              offsetof(schizo::editor::ScriptApi, interact),
              "schizo_script.h drifted from script_api.h (interact)");
static_assert(offsetof(SchizoScriptApi, reload_weapon) ==
              offsetof(schizo::editor::ScriptApi, reload_weapon),
              "schizo_script.h drifted from script_api.h (reload_weapon)");
static_assert(offsetof(SchizoScriptApi, drive) ==
              offsetof(schizo::editor::ScriptApi, drive),
              "schizo_script.h drifted from script_api.h (drive)");
static_assert(offsetof(SchizoScriptApi, toggle_flashlight) ==
              offsetof(schizo::editor::ScriptApi, toggle_flashlight),
              "schizo_script.h drifted from script_api.h (toggle_flashlight)");
static_assert(offsetof(SchizoScriptApi, get_param_string) ==
              offsetof(schizo::editor::ScriptApi, get_param_string),
              "schizo_script.h drifted from script_api.h (get_param_string)");
static_assert(offsetof(SchizoScriptApi, get_forward) ==
              offsetof(schizo::editor::ScriptApi, get_forward),
              "schizo_script.h drifted from script_api.h (get_forward)");

namespace schizo::editor {

namespace {

using namespace script_os;

// How a script is built. On Linux: code that can lie anywhere, only what SCHIZO_SCRIPT
// marks seen from outside, and no "unique" symbols: a library with one is never let go
// of, and two objects with the same script would share its variables.
std::string build_options([[maybe_unused]] const std::string& compiler) {
    std::string s = " -std=c++17 -O2 -shared ";
#ifndef _WIN32
    s += "-fPIC -fvisibility=hidden ";
    if (compiler.find("clang") == std::string::npos) s += "-fno-gnu-unique ";
#endif
    return s;
}

using StartFn  = void (*)(const SchizoScriptApi*, unsigned);
using UpdateFn = void (*)(const SchizoScriptApi*, unsigned, float);
// Phase 4.8: a command entry point. Takes the api so an extension command can
// do the same things on_start can, and nothing else -- a command is a verb, not
// a lifecycle hook.
using CommandFn = void (*)(const SchizoScriptApi*);

class CppInstance final : public ScriptInstance {
public:
    CppInstance(Library mod, std::string dll_path, const ScriptApi* api,
                StartFn s, UpdateFn u)
        : mod_(mod), dll_path_(std::move(dll_path)), api_(api), start_(s), update_(u) {}

    ~CppInstance() override {
        if (mod_) close_library(mod_);
        // Best-effort: remove the now-unloaded dll from the cache.
        std::error_code ec;
        std::filesystem::remove(dll_path_, ec);
    }

    bool start(uint32_t entity, std::string& err) override {
        (void)err;
        if (start_) start_(reinterpret_cast<const SchizoScriptApi*>(api_), entity);
        return true;
    }
    bool update(uint32_t entity, float dt, std::string& err) override {
        (void)err;
        if (update_) update_(reinterpret_cast<const SchizoScriptApi*>(api_), entity, dt);
        return true;
    }

    // Both optional:  int on_save(api, entity, char* out, int size)   how long its text is
    //                 void on_load(api, entity, const char* text)
    std::string saved(uint32_t entity, scene::Scene&) override {
        const auto fn = mod_ ? reinterpret_cast<int (*)(const SchizoScriptApi*, unsigned, char*, int)>(find_in(mod_, "on_save")) : nullptr;
        if (!fn) return {};
        std::string text(4096, '\0');
        int n = fn(reinterpret_cast<const SchizoScriptApi*>(api_), entity, text.data(), static_cast<int>(text.size()));
        if (n >= static_cast<int>(text.size()) && n < (1 << 24)) {        // it had more to say
            text.assign(static_cast<size_t>(n) + 1, '\0');
            n = fn(reinterpret_cast<const SchizoScriptApi*>(api_), entity, text.data(), static_cast<int>(text.size()));
        }
        text.resize(n > 0 ? std::min(static_cast<size_t>(n), text.size()) : 0);
        return text;
    }
    void load(uint32_t entity, const std::string& saved, scene::Scene&) override {
        if (const auto fn = mod_ ? reinterpret_cast<void (*)(const SchizoScriptApi*, unsigned, const char*)>(find_in(mod_, "on_load")) : nullptr)
            fn(reinterpret_cast<const SchizoScriptApi*>(api_), entity, saved.c_str());
    }

    // The token is an exported symbol name. Resolved on each call rather than
    // cached at load: the set of commands is decided by the script at run time,
    // so there is no list to resolve against when the DLL is opened.
    bool invoke(const char* token, std::string& err) override {
        if (!token || !*token) { err = "empty command token"; return false; }
        if (!mod_) { err = "script module is not loaded"; return false; }
        auto fn = reinterpret_cast<CommandFn>(find_in(mod_, token));
        if (!fn) {
            err = std::string("the script exports no function named '") + token +
                  "' (write SCHIZO_SCRIPT before it)";
            return false;
        }
        fn(reinterpret_cast<const SchizoScriptApi*>(api_));
        return true;
    }

private:
    Library          mod_;
    std::string      dll_path_;
    const ScriptApi* api_;
    StartFn          start_;
    UpdateFn         update_;
};

// A Hub-launched editor does not inherit a developer shell's PATH. Prefer the
// configured compiler, then the project's pinned Windows toolchain, with PATH
// lookup available for other MinGW installations.
std::string script_compiler() {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (const char* configured = std::getenv("GWS_SCRIPT_CXX"); configured && fs::is_regular_file(configured, ec))
        return configured;
#ifdef _WIN32
    if (fs::is_regular_file("C:/Strawberry/c/bin/g++.exe", ec)) return "C:/Strawberry/c/bin/g++.exe";
#endif
    return "g++";
}

// Where a script finds its headers: the project's scripts, its own folder, and last the
// engine's, for `#include "schizo_script.h"` in a project that has no copy of it.
std::string include_folders(const std::string& script) {
    namespace fs = std::filesystem;
    std::string s = " -I " + in_quotes("assets/scripts");
    if (const std::string own = fs::path(script).parent_path().string(); !own.empty()) s += " -I " + in_quotes(own);
    if (const std::string engine = engine_scripts_dir().string(); !engine.empty()) s += " -I " + in_quotes(engine);
    return s;
}

// The script's path as the export keyed it: project-relative.
std::string project_relative(const std::string& source_path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path sp(source_path);
    if (!sp.is_absolute()) return sp.generic_string();
    const fs::path rel = fs::relative(sp, fs::current_path(ec), ec);
    return ec ? sp.generic_string() : rel.generic_string();
}

bool build_cpp_script(const std::string& source_path, std::string& dll, std::string& err) {
        namespace fs = std::filesystem;
        static std::atomic<uint32_t> gen{0};
        std::error_code ec;
        const std::string stem = fs::path(source_path).stem().string();

        // An exported game: the script was built at export; load a private
        // copy of it (never a compiler on the player's computer).
        if (const PrebuiltScripts& pb = prebuilt_scripts(); !pb.dir.empty()) {
            const std::string rel = project_relative(source_path);
            const fs::path pre = fs::path(pb.dir) / (gexport::prebuilt_key(rel) + kLibrary);
            if (!fs::is_regular_file(pre, ec)) {
                err = "this game was exported without the script " + rel + " (export it again)";
                return false;
            }
            fs::create_directories(pb.instance_dir, ec);
            dll = (fs::path(pb.instance_dir) / (stem + "_" + std::to_string(process_number()) + "_" +
                                                std::to_string(gen++) + kLibrary)).string();
            fs::copy_file(pre, dll, fs::copy_options::overwrite_existing, ec);
            if (ec) { err = "cannot prepare " + rel + ": " + ec.message(); return false; }
            spdlog::info("[script] '{}' built for this game", rel);
            return true;
        }

        if (!fs::exists(source_path)) { err = "cannot open " + source_path; return false; }
        fs::create_directories("script_cache", ec);

        // Fresh dll per compile — loaded DLLs are locked, so never overwrite.
        dll = "script_cache/" + stem + "_" +
                                 std::to_string(process_number()) + "_" + std::to_string(gen++) + kLibrary;

        const std::string compiler = script_compiler();
        // Hash the preprocessed translation unit. GCC resolves nested includes,
        // conditionals and SDK headers exactly as it will for the real build.
        // Each instance still loads a private DLL (scripts can have globals).
        const std::string options = build_options(compiler);
        const std::string prefix = in_quotes(compiler) + options;
        const fs::path preprocessed = dll + ".ii";
        struct TempFile {
            fs::path path;
            ~TempFile() { std::error_code ignored; fs::remove(path, ignored); }
        } cleanup{preprocessed};
        const std::string preprocess = prefix + "-E " + in_quotes(source_path) + " -o " +
                                       in_quotes(preprocessed.string()) + include_folders(source_path);
        std::string output;
        if (run_capture(preprocess, output) != 0) {
            err = "preprocessing failed: " + output.substr(0, 600);
            return false;
        }
        uint64_t digest = 14695981039346656037ull;
        auto hash = [&](const char* data, size_t length) {
            for (size_t i = 0; i < length; ++i)
                digest = (digest ^ static_cast<unsigned char>(data[i])) * 1099511628211ull;
        };
        const fs::path tool = program_file(compiler);
        auto stamp = fs::last_write_time(tool, ec).time_since_epoch().count();
        const std::string identity = tool.string() + options + std::to_string(static_cast<long long>(stamp));
        hash(identity.data(), identity.size());
        std::ifstream input(preprocessed, std::ios::binary);
        std::array<char, 16384> buffer;
        while (input) {
            input.read(buffer.data(), buffer.size());
            hash(buffer.data(), static_cast<size_t>(input.gcount()));
        }
        if (!input.eof()) { err = "cannot read preprocessed script"; return false; }
        input.close();
        const fs::path cached = fs::path("script_cache") / ("compiled_" + std::to_string(digest) + kLibrary);
        if (fs::copy_file(cached, dll, fs::copy_options::overwrite_existing, ec)) {
            spdlog::info("[script] reused compiled '{}'", source_path);
        } else {
            spdlog::info("[script] compiling '{}' -> {}", source_path, dll);
            const std::string build = prefix + "-o " + in_quotes(dll) + " " + in_quotes(preprocessed.string());
            if (run_capture(build, output) != 0) {
                err = "compile failed: " + output.substr(0, 600);
                return false;
            }
            // Publish a complete image atomically if two game processes race.
            TempFile stage{dll + ".publishing"};
            if (fs::copy_file(dll, stage.path, fs::copy_options::overwrite_existing, ec))
                fs::rename(stage.path, cached, ec);
        }

        return true;
}

class CppHost final : public ScriptHost {
public:
    const char* language() const override { return "C++ (g++)"; }

    std::unique_ptr<ScriptInstance> create(const std::string& source_path,
                                           const ScriptApi* api,
                                           std::string& err) override {
        std::string dll;
        if (!build_cpp_script(source_path,dll,err)) return nullptr;
        if (schizo::playtest::Chance::same_each_time()) std::srand(static_cast<unsigned>(schizo::playtest::Chance::next()));
        const Library mod = open_library(dll, err);
        if (!mod) return nullptr;
        auto s = reinterpret_cast<StartFn>(find_in(mod, "on_start"));
        auto u = reinterpret_cast<UpdateFn>(find_in(mod, "on_update"));
        if (!s && !u) {
            close_library(mod);
            err = "script exports neither on_start nor on_update "
                  "(use SCHIZO_SCRIPT from schizo_script.h)";
            return nullptr;
        }
        return std::make_unique<CppInstance>(mod, dll, api, s, u);
    }
};

}  // namespace

bool export_cpp_script(const std::string& rel_source, const std::string& out_dll, std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_regular_file(rel_source, ec)) { error = "cannot open " + rel_source; return false; }
    fs::create_directories(fs::path(out_dll).parent_path(), ec);
    // -s: no symbols in a shipped game.
    const std::string compiler = script_compiler();
    const std::string cmd = in_quotes(compiler) + build_options(compiler) + kForGame + " -s -o " + in_quotes(out_dll) + " " +
                            in_quotes(rel_source) + include_folders(rel_source);
    std::string output;
    if (run_capture(cmd, output) != 0 || !fs::is_regular_file(out_dll, ec)) {
        error = output.empty() ? std::string("the compiler did not run (is g++ installed? GWS_SCRIPT_CXX names it)")
                               : output.substr(0, 1500);
        return false;
    }
    return true;
}

bool prepare_cpp_script(const std::string& path,std::string& error) {
    std::string instance;
    bool ok=build_cpp_script(path,instance,error);
    std::error_code ignored;
    if (!instance.empty()) std::filesystem::remove(instance,ignored);
    return ok;
}

std::unique_ptr<ScriptHost> make_cpp_host() { return std::make_unique<CppHost>(); }

}  // namespace schizo::editor
