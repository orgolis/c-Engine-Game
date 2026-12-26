#pragma once

// ============================================================
// ScriptSystem — drives per-entity user scripts (Stage 12)
// ============================================================
//
// Language-agnostic: backends implement ScriptHost (one per language,
// registered by file extension) and produce ScriptInstance objects with the
// two lifecycle hooks. The system:
//   - lazily instantiates a script when its entity is first seen while playing
//   - calls on_start once, then on_update every frame
//   - watches file mtimes (every 0.5 s) and re-instantiates on change — hot
//     reload: state lives in the scene/ECS, so replacing the VM is safe
//   - tears everything down when Play stops
//   - pushes per-script status ("ok" / error text) into ScriptComponent for
//     the Inspector
//
// The system itself has no engine dependencies beyond the scene — the engine
// capabilities scripts call are supplied per-frame via the ScriptApi table
// (built by the editor, or by a test harness in tools/script_check).

#include "script_api.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>

namespace schizo::scene { class Scene; }

namespace schizo::editor {

class ScriptInstance {
public:
    virtual ~ScriptInstance() = default;
    // Both return false on script error; `err` gets the message.
    virtual bool start(uint32_t entity, std::string& err) = 0;
    virtual bool update(uint32_t entity, float dt, std::string& err) = 0;

    /// Call a no-argument entry point named `token` (Phase 4.8) -- how an editor
    /// command registered by a script gets back into that script when someone
    /// runs it. Not pure virtual: a backend that cannot do it stays compilable
    /// and simply reports so, rather than every host being forced to grow a stub
    /// on the day this was added.
    virtual bool invoke(const char* token, std::string& err) {
        err = std::string("this script backend cannot invoke '") +
              (token ? token : "") + "'";
        return false;
    }

    /// What it keeps in a saved game, as text of its own, and back. A graph keeps its
    /// variables; a Python or C++ script says it with on_save and on_load. Entity ids are
    /// others after loading: the scene knows the permanent ones.
    virtual std::string saved(uint32_t /*entity*/, schizo::scene::Scene& /*scene*/) { return {}; }
    virtual void load(uint32_t /*entity*/, const std::string& /*saved*/, schizo::scene::Scene& /*scene*/) {}
};

class ScriptHost {
public:
    virtual ~ScriptHost() = default;
    virtual const char* language() const = 0;
    // Load + prepare `source_path`. Returns nullptr with `err` set on failure
    // (syntax error, missing file, compile failure...).
    virtual std::unique_ptr<ScriptInstance> create(const std::string& source_path,
                                                   const ScriptApi* api,
                                                   std::string& err) = 0;
};

/// Factory for the Python (pocketpy) backend — defined in script_host_python.cpp.
std::unique_ptr<ScriptHost> make_python_host();
/// Factory for the native C++ (g++ -> DLL) backend — script_host_cpp.cpp.
/// Returns nullptr on non-Windows platforms.
bool prepare_cpp_script(const std::string& path, std::string& error);
std::unique_ptr<ScriptHost> make_cpp_host();
/// Factory for the C# (.NET via hostfxr + dotnet build) backend —
/// script_host_cs.cpp. Returns nullptr on non-Windows platforms.
std::unique_ptr<ScriptHost> make_cs_host();

/// An exported game's scripts are built at export (game_export.h) and never
/// compiled on the player's computer. With `dir` set, the C++ and C# backends
/// load a script from dir/<prebuilt_key(source)> (.dll for C++, a folder for
/// C#), through a private copy per instance in `instance_dir` -- writable,
/// unlike a game installed under Program Files -- so two entities running one
/// script keep their own globals, as when it is compiled per instance.
struct PrebuiltScripts {
    std::string dir;            // "" = compile as usual (the editor)
    std::string instance_dir;
};
inline PrebuiltScripts& prebuilt_scripts() { static PrebuiltScripts p; return p; }

/// Export: build one script for a game. `rel_source` is project-relative and
/// the current directory is the project. C++ -> one self-contained .dll (its
/// C++ runtime linked in, so it depends on nothing beside the game); C# -> a
/// folder with the assembly and its runtimeconfig.
bool export_cpp_script(const std::string& rel_source, const std::string& out_dll, std::string& error);
bool export_cs_script(const std::string& rel_source, const std::string& out_dir, std::string& error);
/// Factory for the logic-graph backend (visual scripts, ".lgraph") --
/// script_host_logic.cpp. Every ScriptApi entry is a node there.
std::unique_ptr<ScriptHost> make_logic_host();

class ScriptSystem {
public:
    bool network_client=false; // Native simulation runs on the host; UI graphs remain local.
    // Map a file extension (".py") to a backend.
    void register_host(const std::string& ext, std::unique_ptr<ScriptHost> host) {
        hosts_[ext] = std::move(host);
    }

    // Drive one frame. `playing` false tears down all instances (Play ended).
    // `api` must stay valid for the duration of the call; its dt/time are
    // already filled by the caller.
    void update(const std::shared_ptr<schizo::scene::Scene>& scene,
                bool playing, float dt, const ScriptApi& api);

    // Force one entity's script to re-instantiate next frame (Inspector's
    // Reload button).
    void force_reload(uint32_t entity_id) { slots_.erase(entity_id); }

    void clear() { slots_.clear(); to_load_.clear(); }

    /// What the script of an object keeps in a saved game.
    std::string saved(uint32_t entity_id, schizo::scene::Scene& scene) {
        const auto it = slots_.find(entity_id);
        return it != slots_.end() && it->second.inst && it->second.started ? it->second.inst->saved(entity_id, scene) : std::string();
    }
    /// And back, by object: at the next update, for a new one right after its on_start.
    void load(std::unordered_map<uint32_t, std::string> saved) { to_load_ = std::move(saved); }
    size_t active_count() const { return slots_.size(); }

private:
    struct Slot {
        std::unique_ptr<ScriptInstance> inst;
        std::string path;
        uint64_t    mtime   = 0;       // raw FILETIME ticks (100 ns) on Windows
        bool        started = false;
        bool        failed  = false;   // don't retry a broken script every frame
    };
    std::unordered_map<uint32_t, Slot> slots_;                       // entity id -> script
    std::unordered_map<std::string, std::unique_ptr<ScriptHost>> hosts_;  // ".py" -> backend
    std::unordered_map<uint32_t, std::string> to_load_;              // entity id -> what a saved game has for it
    float watch_timer_ = 0.0f;
};

}  // namespace schizo::editor
