#include "editor_extensions.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace schizo::editor {
namespace {

// Seconds between disk stats. Same cadence ScriptSystem uses; frequent enough
// that a save feels immediate, rare enough that it is not a stat per frame.
constexpr float kWatchInterval = 0.5f;

uint64_t mtime_of(const fs::path& p) {
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    if (ec) return 0;
    return static_cast<uint64_t>(t.time_since_epoch().count());
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

void ExtensionSystem::unload_all(CommandRegistry& cmds) {
    for (const LoadedExtension& e : exts_) cmds.remove_owned_by(e.name);
    exts_.clear();
    dir_.clear();
    reload_ = false;
}

void ExtensionSystem::load_all(const fs::path& dir, CommandRegistry& cmds, const ScriptApi& api) {
    unload_all(cmds);
    dir_ = dir;
    if (open_in_ != dir) { open_.clear(); open_in_ = dir; }
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return;   // no extensions: normal

    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        if (!has_host(entry.path().extension().string())) continue;
        found.push_back(entry.path());
    }
    // Alphabetical, so load order is the same on every machine. Extensions can
    // call each other's commands, and an order that depends on the filesystem
    // would make that work here and fail somewhere else.
    std::sort(found.begin(), found.end());

    for (const fs::path& p : found) {
        LoadedExtension e;
        e.name = p.stem().string();
        e.path = p.string();
        exts_.push_back(std::move(e));
        load_one(exts_.size() - 1, cmds, api);
    }
    spdlog::info("[ext] {} editor extension(s) from {}", exts_.size(), dir.string());
}

// What it has registered, and the script itself.
static void forget(LoadedExtension& e) {
    e.commands.clear();
    e.panels.clear();
    e.menus.clear();
    e.sections.clear();
    e.readers.clear();
    e.inst.reset();
}

void ExtensionSystem::load_one(size_t index, CommandRegistry& cmds, const ScriptApi& api) {
    if (index >= exts_.size()) return;
    LoadedExtension& e = exts_[index];

    // ORDER MATTERS: drop the previous registration before re-running, or the
    // reload appends a second copy of every command (see the header).
    cmds.remove_owned_by(e.name);
    forget(e);
    e.error.clear();
    e.mtime = mtime_of(e.path);

    const std::string ext = fs::path(e.path).extension().string();
    auto host = hosts_.find(ext);
    if (host == hosts_.end() || !host->second) {
        e.error = "no backend registered for " + ext;
        return;
    }
    e.language = host->second->language();

    std::string err;
    e.inst = host->second->create(e.path, &api, err);
    if (!e.inst) {
        // A broken extension stays in the list with its error rather than
        // vanishing. An extension that disappears when it fails to compile is
        // indistinguishable from one that was never there.
        e.error = err.empty() ? "failed to load" : err;
        spdlog::warn("[ext] {}: {}", e.name, e.error);
        return;
    }

    loading_ = index;
    const bool ok = e.inst->start(0, err);   // entity 0: an extension has no entity
    loading_ = static_cast<size_t>(-1);
    if (!ok) {
        e.error = err.empty() ? "on_start failed" : err;
        spdlog::warn("[ext] {}: {}", e.name, e.error);
        return;
    }
    spdlog::info("[ext] {} ({}) registered {} command(s), {} window(s), {} menu entries, {} section(s), {} importer(s)", e.name, e.language,
                 e.commands.size(), e.panels.size(), e.menus.size(), e.sections.size(), e.readers.size());
}

void ExtensionSystem::reload(size_t index, CommandRegistry& cmds, const ScriptApi& api) {
    load_one(index, cmds, api);
}

void ExtensionSystem::reload_all(CommandRegistry& cmds, const ScriptApi& api) {
    if (dir_.empty()) return;
    reload_ = loading_ < exts_.size() || running_ < exts_.size();
    if (!reload_) load_all(fs::path(dir_), cmds, api);
}

void ExtensionSystem::poll(CommandRegistry& cmds, const ScriptApi& api, float dt) {
    if (reload_) reload_all(cmds, api);
    watch_timer_ += dt;
    if (watch_timer_ < kWatchInterval) return;
    watch_timer_ = 0.0f;

    for (size_t i = 0; i < exts_.size(); ++i) {
        const uint64_t now = mtime_of(exts_[i].path);
        // 0 means the file is gone. Its commands go, but the entry stays and
        // says so -- silently unregistering would look like the editor losing
        // commands for no reason.
        if (now == 0) {
            if (!exts_[i].inst && exts_[i].error == "file no longer exists") continue;
            cmds.remove_owned_by(exts_[i].name);
            forget(exts_[i]);
            exts_[i].error = "file no longer exists";
            continue;
        }
        if (now != exts_[i].mtime) {
            spdlog::info("[ext] {} changed on disk - reloading", exts_[i].name);
            load_one(i, cmds, api);
        }
    }
}

bool ExtensionSystem::register_command_from_script(CommandRegistry& cmds, const char* title,
                                                   const char* category, const char* token) {
    if (loading_ >= exts_.size()) return false;      // not inside an extension load
    if (!title || !*title || !token || !*token) {
        note_error("register_command needs a non-empty title and token");
        return false;
    }

    LoadedExtension& e = exts_[loading_];
    const size_t      idx = loading_;
    const std::string name(title);
    const std::string tok(token);
    const std::string cat = (category && *category) ? category : "Script";

    cmds.add_owned(title, cat, "", [this, idx, tok, name] { run(idx, tok, name); }, e.name);

    e.commands.push_back(title);
    return true;
}

bool ExtensionSystem::call(size_t index, const std::string& token, const std::string& what, bool draws, std::string& error) {
    if (index >= exts_.size() || !exts_[index].inst) return false;
    const size_t was  = std::exchange(running_, index);       // (a command may run another one's)
    const bool   drew = std::exchange(drawing_, draws);
    if (before_call) before_call(what);
    const bool ok = exts_[index].inst->invoke(token.c_str(), error);
    if (after_call) after_call();
    drawing_ = drew;
    running_ = was;
    if (ok) return true;
    // Surfaced on the extension AND in the log. A command that fails quietly is the worst
    // outcome here: the user clicks, nothing happens, and there is nowhere to look.
    if (error.empty()) error = "'" + token + "' failed";
    exts_[index].error = error;
    spdlog::warn("[ext] {}: '{}' failed: {}", exts_[index].name, token, error);
    return false;
}

bool ExtensionSystem::run(size_t index, const std::string& token, const std::string& what) {
    std::string error;
    return call(index, token, what, false, error);
}

bool ExtensionSystem::draw(size_t index, const std::string& token, const std::string& what, std::string& error) {
    return call(index, token, what, true, error);
}

LoadedExtension* ExtensionSystem::loading(const char* function, const char* name, const char* token) {
    if (loading_ >= exts_.size()) return nullptr;
    if (name && *name && token && *token) return &exts_[loading_];
    note_error(std::string(function) + " needs a name and the name of a function");
    return nullptr;
}

bool ExtensionSystem::register_panel(CommandRegistry& cmds, const char* title, const char* token) {
    LoadedExtension* e = loading("register_panel", title, token);
    if (!e) return false;
    const size_t index = loading_, i = e->panels.size();
    e->panels.push_back({title, token, {}, open_.count(title) != 0});
    cmds.add_owned(title, "Extensions", "", [this, index, i] {
        if (index < exts_.size() && i < exts_[index].panels.size()) show(index, i, true);
    }, e->name);
    return true;
}

bool ExtensionSystem::register_menu(const char* path, const char* token) {
    LoadedExtension* e = loading("register_menu", path, token);
    if (!e) return false;
    // "/Level//Count" is "Level/Count": an entry without a name cannot be clicked.
    std::string       clean, part;
    std::stringstream parts{std::string(path)};
    while (std::getline(parts, part, '/')) if (!part.empty()) clean += (clean.empty() ? "" : "/") + part;
    if (clean.empty()) { note_error("register_menu needs a name"); return false; }
    e->menus.push_back({clean, token});
    return true;
}

bool ExtensionSystem::register_section(const char* component, const char* title, const char* token) {
    LoadedExtension* e = loading("register_section", title, token);
    if (e) e->sections.push_back({component ? component : "", title, token, {}});
    return e != nullptr;
}

bool ExtensionSystem::register_importer(const char* endings, const char* token) {
    LoadedExtension* e = loading("register_importer", endings, token);
    if (!e) return false;
    LoadedExtension::Reader r;
    r.token = token;
    std::string all = lower(endings), one;
    std::replace(all.begin(), all.end(), ',', ' ');
    for (std::stringstream words{all}; words >> one;) r.endings.push_back(one[0] == '.' ? one : "." + one);
    e->readers.push_back(std::move(r));
    return true;
}

void ExtensionSystem::show(size_t index, size_t panel, bool open) {
    LoadedExtension::Panel& p = exts_[index].panels[panel];
    p.open = open;
    if (open) open_.insert(p.title); else open_.erase(p.title);
}

const LoadedExtension::Reader* ExtensionSystem::reader(const std::string& file, size_t& index) const {
    const std::string name = lower(file);
    for (index = 0; index < exts_.size(); ++index)
        for (const auto& r : exts_[index].readers)
            if (std::any_of(r.endings.begin(), r.endings.end(), [&](const std::string& end) { return name.ends_with(end); })) return &r;
    return nullptr;
}

std::string ExtensionSystem::reader_of(const std::string& file) const {
    size_t index = 0;
    return reader(file, index) ? exts_[index].name : std::string();
}

bool ExtensionSystem::import_file(const std::string& file, std::string& error) {
    size_t index = 0;
    const auto* r = reader(file, index);
    if (!r) return false;
    const auto at = file.find_last_of("/\\");
    const std::string was = std::exchange(importing_, file);
    call(index, std::string(r->token), "Import " + (at == std::string::npos ? file : file.substr(at + 1)), false, error);
    importing_ = was;
    return true;
}

void ExtensionSystem::note_error(const std::string& message) {
    const size_t idx = loading_ < exts_.size() ? loading_ : running_;
    if (idx < exts_.size()) exts_[idx].error = message;
    spdlog::warn("[ext] {}", message);
}

size_t ExtensionSystem::total_commands() const {
    size_t n = 0;
    for (const LoadedExtension& e : exts_) n += e.commands.size();
    return n;
}

size_t ExtensionSystem::failed_count() const {
    size_t n = 0;
    for (const LoadedExtension& e : exts_) if (!e.error.empty()) ++n;
    return n;
}

bool ExtensionSystem::write_template(const fs::path& path, std::string* err) {
    std::error_code ec;
    if (fs::exists(path, ec)) {
        if (err) *err = "already exists: " + path.string();
        return false;
    }
    fs::create_directories(path.parent_path(), ec);

    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        if (err) *err = "cannot write " + path.string();
        return false;
    }
    // A template that actually does something. An empty stub teaches nobody the
    // two things that are not guessable: that on_start is where you register,
    // and that the third argument is the NAME of the function to call back.
    out <<
        "# A GameWorldshaper editor extension (Phase 4.8).\n"
        "#\n"
        "# Dropped in <project>/editor_scripts/, this loads when the editor starts and\n"
        "# reloads whenever you save the file. Its commands appear in the command\n"
        "# palette (Ctrl+P) and in Window > Extensions.\n"
        "\n"
        "import engine\n"
        "\n"
        "\n"
        "def on_start(e):\n"
        "    # (title, category, token) -- the token is the NAME of the function below\n"
        "    # to run when the command is chosen.\n"
        "    engine.register_command(\"Count Entities\", \"Script\", \"count_entities\")\n"
        "    engine.register_command(\"Select First Entity\", \"Script\", \"select_first\")\n"
        "    # (title, token) -- a window of your own. The function draws it, each time the\n"
        "    # editor draws itself. Open it in the Extensions menu.\n"
        "    engine.register_panel(\"My Window\", \"draw_my_window\")\n"
        "\n"
        "\n"
        "def count_entities():\n"
        "    engine.set_status(\"This scene has \" + str(engine.entity_count()) + \" entities\")\n"
        "\n"
        "\n"
        "def draw_my_window():\n"
        "    e = engine.selected_entity()\n"
        "    if e == 0:\n"
        "        engine.panel_text(\"Select an object.\", \"quiet\")\n"
        "        return\n"
        "    engine.panel_text(engine.entity_name(e), \"title\")\n"
        "    x, y, z = engine.get_position(e)\n"
        "    # A part gives back its value as it is now. What you change can be undone.\n"
        "    higher = engine.panel_number(\"Height (m)\", y, -500.0, 500.0)\n"
        "    if higher != y:\n"
        "        engine.set_position(e, x, higher, z)\n"
        "    if engine.panel_button(\"Put it on the ground\"):\n"
        "        engine.set_position(e, x, 0.0, z)\n"
        "\n"
        "\n"
        "def select_first():\n"
        "    if engine.entity_count() > 0:\n"
        "        engine.select_entity(engine.entity_at(0))\n"
        "        engine.set_status(\"Selected \" + engine.entity_name(engine.selected_entity()))\n"
        "    else:\n"
        "        engine.set_status(\"The scene is empty\")\n"
        "\n"
        "\n"
        "# Anything the editor can do is reachable by name, including built-ins:\n"
        "#     engine.run_command(\"Save Scene\")\n";
    return true;
}

}  // namespace schizo::editor
