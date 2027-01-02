// ====================
// script_check — Stage 12 scripting verification CLI
// ====================
//
// Drives the editor's ScriptSystem + Python (pocketpy) backend headlessly with
// a minimal ScriptApi over a real OOP scene. Verifies:
//   1. load + on_start + on_update move the entity (engine.set_position)
//   2. scripts can spawn entities (engine.spawn_cube via the mini api)
//   3. HOT RELOAD: rewriting the file re-instantiates the script (fresh
//      globals + on_start re-runs) and the new behavior takes effect
//   4. a broken script reports an error status without crashing the system
//   5. every script function has a node in the logic graphs, or a reason not to
//   6. the graph a scene of v0.9.54 or older had for itself, made into a script,
//      does the same

#include "logic_debug.h"
#include "logic_nodes.h"
#include "old_logic_graph.h"
#include "script_system.h"
#include "script_api.h"
#include "script_params.h"
#include "project_paths.h"

#include "vscript/io.h"
#include "vscript/vm.h"

#include "scene.h"
#include "entity.h"
#include "transform.h"
#include "entity_factory.h"
#include "script_component.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <cstdint>

using namespace schizo;

namespace {
struct MiniCtx {
    std::shared_ptr<scene::Scene> scn;
    int spawn_counter = 0;
};

void mini_log(void*, const char* msg) { std::printf("  [py] %s\n", msg); }
uint32_t mini_find(void* c, const char* name) {
    auto* m = static_cast<MiniCtx*>(c);
    auto e = m->scn->GetEntityByName(name);
    return e ? e->GetId() : 0;
}
bool mini_get_pos(void* c, uint32_t e, float out[3]) {
    auto* m = static_cast<MiniCtx*>(c);
    auto ent = m->scn->GetEntityById(e);
    if (!ent) return false;
    const glm::vec3 p = ent->GetTransform()->GetWorldPosition();
    out[0] = p.x; out[1] = p.y; out[2] = p.z;
    return true;
}
void mini_set_pos(void* c, uint32_t e, const float p[3]) {
    auto* m = static_cast<MiniCtx*>(c);
    if (auto ent = m->scn->GetEntityById(e))
        ent->GetTransform()->SetWorldPosition(glm::vec3(p[0], p[1], p[2]));
}
uint32_t mini_spawn(void* c, int, const float pos[3], float size, const float rgba[4], int) {
    auto* m = static_cast<MiniCtx*>(c);
    auto ent = scene::EntityFactory::CreateCube(
        m->scn, "spawned_" + std::to_string(m->spawn_counter++), size,
        glm::vec4(rgba[0], rgba[1], rgba[2], rgba[3]));
    if (!ent) return 0;
    ent->GetTransform()->SetWorldPosition(glm::vec3(pos[0], pos[1], pos[2]));
    return ent->GetId();
}
const std::string* mini_param(void* c, uint32_t e, const char* name) {
    auto* m = static_cast<MiniCtx*>(c);
    auto ent = name ? m->scn->GetEntityById(e) : nullptr;
    auto sc  = ent ? ent->GetComponent<scene::ScriptComponent>() : nullptr;
    return sc ? sc->FindParam(name) : nullptr;
}
float mini_get_param_float(void* c, uint32_t e, const char* name, float def) {
    const std::string* v = mini_param(c, e, name);
    return v ? std::strtof(v->c_str(), nullptr) : def;
}
int mini_get_param_int(void* c, uint32_t e, const char* name, int def) {
    const std::string* v = mini_param(c, e, name);
    return v ? std::atoi(v->c_str()) : def;
}
bool mini_get_param_bool(void* c, uint32_t e, const char* name, int def) {
    const std::string* v = mini_param(c, e, name);
    if (!v) return def != 0;
    return (*v == "1" || *v == "true" || *v == "True");
}
int mini_get_param_string(void* c, uint32_t e, const char* name, char* out, int out_size, const char* def) {
    if (!out || out_size <= 0) return 0;
    const std::string* v = mini_param(c, e, name);
    const std::string s = v ? *v : (def ? std::string(def) : std::string());
    const int n = std::min(static_cast<int>(s.size()), out_size - 1);
    std::memcpy(out, s.data(), static_cast<size_t>(n)); out[n] = '\0';
    return n;
}
std::map<std::string, int> g_mini_flags;
int  mini_get_flag(void*, const char* key) { auto it = g_mini_flags.find(key); return it == g_mini_flags.end() ? 0 : it->second; }
void mini_set_flag(void*, const char* key, int v) { g_mini_flags[key] = v; }
float mini_distance(void* c, uint32_t a, uint32_t b) {
    auto* m = static_cast<MiniCtx*>(c);
    auto ea = m->scn->GetEntityById(a), eb = m->scn->GetEntityById(b);
    if (!ea || !eb) return -1.0f;
    return glm::distance(ea->GetTransform()->GetWorldPosition(), eb->GetTransform()->GetWorldPosition());
}
}  // namespace

static void write_file(const char* path, const char* text) {
    std::ofstream f(path, std::ios::trunc);
    f << text;
}

// What the logic-graph event test feeds the engine table.
static bool g_space_down = false;
struct FakeEvent { const char* name; float value; uint32_t instigator = 0; uint32_t target = 0; };
static std::vector<FakeEvent> g_events;

/// A source file without its comments; empty when it cannot be read.
static std::string code_of(const std::filesystem::path& path) {
    std::ifstream     f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string in = ss.str();
    std::string       out;
    char              quote = 0;
    for (size_t i = 0; i < in.size(); ++i) {
        const char c = in[i], next = i + 1 < in.size() ? in[i + 1] : '\0';
        if (quote) {
            out += c;
            if (c == '\\' && next) { out += next; ++i; }
            else if (c == quote) quote = 0;
        } else if (c == '/' && next == '/') {
            while (i + 1 < in.size() && in[i + 1] != '\n') ++i;
        } else if (c == '/' && next == '*') {
            i = std::min(in.find("*/", i + 2), in.size() - 2) + 1;
        } else {
            if (c == '"' || c == '\'') quote = c;
            out += c;
        }
    }
    return out;
}
static std::set<std::string> names_in(const std::string& text, const char* pattern) {
    std::set<std::string> out;
    const std::regex      re(pattern);
    for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it) out.insert((*it)[1].str());
    return out;
}

/// Every function in schizo_script.h is called by a node, or is in the list of
/// those without one. Read from the sources: a new function is found by its
/// declaration alone.
static bool every_function_has_a_node() {
    const std::filesystem::path scripts = editor::engine_scripts_dir();
    const std::set<std::string> functions = names_in(code_of(scripts / "schizo_script.h"), R"(\(\s*\*\s*(\w+)\s*\)\s*\(\s*void\s*\*)");
    const std::string host = code_of(scripts.parent_path().parent_path() / "editor" / "src" / "script_host_logic.cpp");
    const size_t      from = host.find("void register_engine_logic_nodes("), to = host.find("#undef API", from);
    const bool        found = from != std::string::npos && to != std::string::npos;
    const std::set<std::string> called = found ? names_in(host.substr(from, to - from), R"(\bAPI->(\w+)\s*\()") : std::set<std::string>();
    // All of the table: a declaration the pattern does not know must not go unseen.
    const size_t entries = (sizeof(editor::ScriptApi) - offsetof(editor::ScriptApi, log)) / sizeof(void*);
    bool ok = found && functions.size() == entries;
    std::printf("  script functions: %d declared (the table has %d), nodes call %d\n", static_cast<int>(functions.size()),
                static_cast<int>(entries), static_cast<int>(called.size()));
    std::set<std::string> without;
    for (const editor::ScriptFunctionWithoutNode& w : editor::script_functions_without_node()) {
        without.insert(w.function);
        const char* wrong = !w.reason || !*w.reason         ? "is listed as without a node, with no reason"
                            : !functions.count(w.function) ? "is listed as without a node, but there is no such function"
                            : called.count(w.function)     ? "is listed as without a node, but has one"
                                                           : nullptr;
        if (!wrong) continue;
        std::printf("    %s %s\n", w.function, wrong);
        ok = false;
    }
    for (const std::string& f : functions) {
        if (called.count(f) || without.count(f)) continue;
        std::printf("    %s has no node: add one in script_host_logic.cpp, or a reason in script_functions_without_node()\n", f.c_str());
        ok = false;
    }
    std::printf("  every script function has a logic node or a reason not to: %s\n", ok ? "OK" : "FAIL");

    // And Python knows each of them.
    const std::set<std::string> python = names_in(code_of(scripts.parent_path().parent_path() / "editor" / "src" / "script_host_python.cpp"),
                                                  R"((?:\bg_api->|\bScriptApi::)(\w+))");
    bool all = true;
    for (const std::string& f : functions) {
        if (python.count(f)) continue;
        std::printf("    %s cannot be called from Python: bind it in script_host_python.cpp\n", f.c_str());
        all = false;
    }
    std::printf("  every script function can be called from Python: %s\n", all ? "OK" : "FAIL");
    ok = ok && all;
    return ok;
}

// What the nodes said to the engine, one line a call.
static std::vector<std::string> g_said;
template <class... A> static void said(const char* format, A... args) {
    char line[256];
    std::snprintf(line, sizeof line, format, args...);
    g_said.push_back(line);
}

/// The nodes for what scripts can do hand over what is wired to them, each
/// value in its place, and get along with an object or a function that is not there.
static bool script_nodes_work(const std::shared_ptr<scene::Scene>& scn, editor::ScriptApi api) {
    using namespace schizo::vs;
    // Without a table, and with an empty one: nothing happens.
    {
        editor::LogicApiSlot slot;
        Registry             reg;
        editor::register_engine_logic_nodes(reg, &slot);
        const editor::ScriptApi none;
        for (const editor::ScriptApi* table : {static_cast<const editor::ScriptApi*>(nullptr), &none}) {
            slot.api = table;
            for (const auto& d : reg.all()) {
                if (!d->fn) continue;
                std::vector<Value> in, out;
                for (const PinDef& p : d->pins)
                    if (!p.type.is_exec()) (p.input ? in : out).push_back(p.input ? p.def : Value::default_of(p.type));
                Context ctx{};
                d->fn(ctx, in.data(), out.data());
            }
        }
    }

    api.play_montage = [](void*, uint32_t e, const char* clip, const char* slot, float rate, float in, float out) {
        said("montage %u %s %s %.2f %.2f %.2f", e, clip, slot, rate, in, out);
        return true;
    };
    api.spawn_mesh = [](void*, const char* path, const float p[3], float scale) {
        said("mesh %s (%.0f %.0f %.0f) %.2f", path, p[0], p[1], p[2], scale);
        return uint32_t(777);
    };
    api.watch_contacts = [](void*, uint32_t e, bool on) { said("contacts %s %s", e ? "of someone" : "of no one", on ? "on" : "off"); return true; };
    // A lamp with an intensity and a colour, and nothing else.
    api.get_property = [](void*, uint32_t e, const char* p, float out[4], char*, int) {
        const std::string name = p;
        out[0] = 2.0f; out[1] = 0.5f; out[2] = 0.25f; out[3] = 1.0f;
        said("get %u %s", e, p);
        return name == "Light.Intensity" ? 1 : name == "Light.Color" ? 4 : 0;
    };
    api.set_property = [](void*, uint32_t e, const char* p, const float* v, const char* text) {
        if (text) said("set %u %s '%s'", e, p, text);
        else said("set %u %s %.2f %.2f %.2f", e, p, v[0], v[1], v[2]);
        return true;
    };
    api.open_scene = [](void*, const char* scene, const char* beside) { said("scene %s at %s", scene, beside); return true; };
    api.spawn_prefab = [](void*, const char* prefab, const float p[3], float yaw) {
        said("prefab %s (%.0f %.0f %.0f) %.0f", prefab, p[0], p[1], p[2], yaw);
        return uint32_t(778);
    };
    api.set_damage_receiver = [](void*, uint32_t part, uint32_t owner, float multiplier) {
        said("receiver %u %u %.2f", part, owner, multiplier);
        return true;
    };
    api.set_wind = [](void*, float x, float z, float strength, float gusts) { said("wind %.0f %.0f %.2f %.2f", x, z, strength, gusts); };
    // No such bone, and what it leaves behind is not a place.
    api.bone_position = [](void*, uint32_t e, const char* bone, float out[3]) {
        said("bone %u %s", e, bone);
        out[0] = out[1] = out[2] = 9.0f;
        return false;
    };
    api.spawn_effect = [](void*, const char* effect, const float p[3], const float d[3], float scale, float reach) {
        said("effect %s (%.0f %.0f %.0f) (%.0f %.0f %.0f) %.2f %.2f", effect, p[0], p[1], p[2], d[0], d[1], d[2], scale, reach);
        return true;
    };
    api.report_shot_paths = [](void*, bool on) { said("paths %d", on ? 1 : 0); };
    api.nearby_combatants = [](void*, unsigned caster, const float c[3], float radius, bool allies, unsigned* out, int capacity) {
        said("nearby %u (%.0f %.0f %.0f) %.2f %d", caster, c[0], c[1], c[2], radius, allies ? 1 : 0);
        if (capacity < 2) return 0;
        out[0] = 501; out[1] = 502;
        return 2;
    };
    api.grant_xp = [](void*, uint32_t e, float amount) { said("xp %u %.0f", e, amount); };
    api.event_segment = [](void*, int event, float a[3], float b[3]) {
        for (int i = 0; i < 3; ++i) { a[i] = static_cast<float>(event * 10 + i); b[i] = static_cast<float>(event * 100 + i); }
        return event >= 0;
    };
    api.event_prior_status = [](void*, int event, const char* status) { return std::string(status) == "burn" ? 40 + event : 0; };
    api.set_anim_param = [](void*, uint32_t e, const char* name, float value) {
        said("param %u %s %.0f", e, name, value);
        return true;
    };

    Script s;
    s.name = "nodes";
    Graph& g = s.add_graph(GraphKind::Event, "EventGraph");
    auto   mk = [&](const char* def) { return g.add(def).id; };
    auto   set = [&](int node, const char* pin, Value v) { g.find(node)->set_default(pin, std::move(v)); };
    const int self = mk("self");
    int       last = mk("event.begin_play");
    auto      then = [&](const char* def) {
        const int n = mk(def);
        g.link(last, "Then", n, "In");
        return last = n;
    };
    const int m1 = then("anim.play_montage");
    g.link(self, "Self", m1, "Entity");
    set(m1, "Clip", Value::string("swing")); set(m1, "Slot", Value::string("full")); set(m1, "Rate", Value::number(1.5));
    set(m1, "Blend In", Value::number(0.25)); set(m1, "Blend Out", Value::number(0.75));
    const int m2 = then("anim.play_montage");   // as it comes out of the menu
    g.link(self, "Self", m2, "Entity");
    set(m2, "Clip", Value::string("wave"));
    const int mesh = then("entity.spawn_mesh");
    set(mesh, "File", Value::string("part.glb")); set(mesh, "Position", Value::vec3({1.0f, 2.0f, 3.0f}));
    const int level = then("world.open_scene");
    set(level, "Scene", Value::string("level2")); set(level, "Beside", Value::string("Door"));
    const int wolf = then("entity.spawn_prefab");
    set(wolf, "Prefab", Value::string("wolf.prefab")); set(wolf, "Position", Value::vec3({4.0f, 5.0f, 6.0f})); set(wolf, "Yaw", Value::number(90.0));
    const int recv = then("combat.set_damage_receiver");
    g.link(mesh, "Entity", recv, "Part"); g.link(self, "Self", recv, "Owner"); set(recv, "Multiplier", Value::number(2.5));
    const int wind = then("world.set_wind");
    set(wind, "Direction", Value::vec3({3.0f, 5.0f, 4.0f})); set(wind, "Strength", Value::number(2.0)); set(wind, "Gusts", Value::number(0.5));
    const int fx = then("effects.show"), bone = mk("anim.bone_position");
    set(bone, "Bone", Value::string("mouth"));   // and no entity
    set(fx, "Effect", Value::string("spark")); g.link(bone, "Position", fx, "Position");
    const int paths = then("combat.report_shot_paths");
    g.link(bone, "Found", paths, "Enabled");
    const int each = then("flow.for_each"), near = mk("combat.nearby"), xp = mk("gameplay.grant_xp");
    g.link(self, "Self", near, "Caster"); set(near, "Center", Value::vec3({7.0f, 8.0f, 9.0f})); set(near, "Allies", Value::boolean(true));
    g.link(near, "Entities", each, "Array"); g.link(each, "Loop Body", xp, "In"); g.link(each, "Element", xp, "Entity");
    set(xp, "Amount", Value::number(6.0));
    // Two events, each asking about itself by its place among the frame's.
    const int shot = mk("event.gameplay"), seg = mk("combat.event_segment"), line = mk("effects.show");
    g.find(shot)->name = "weapon.path";
    g.link(shot, "Then", line, "In"); g.link(shot, "Index", seg, "Event");
    set(line, "Effect", Value::string("beam")); g.link(seg, "Start", line, "Position"); g.link(seg, "End", line, "Direction");
    const int hit = mk("event.about_me"), prior = mk("combat.event_prior_status"), param = mk("anim.set_param");
    g.find(hit)->name = "damage";
    g.link(hit, "Then", param, "In"); g.link(hit, "Index", prior, "Event"); set(prior, "Status", Value::string("burn"));
    g.link(self, "Self", param, "Entity"); set(param, "Parameter", Value::string("heat")); g.link(prior, "Stacks", param, "Value");

    // On Contact: its object asks to be told, and hears where it was met.
    const int met = mk("event.contact_begin"), sparks = mk("effects.show");
    g.link(met, "Then", sparks, "In"); set(sparks, "Effect", Value::string("dust"));
    g.link(met, "Speed", sparks, "Scale"); g.link(met, "Point", sparks, "Position"); g.link(met, "Normal", sparks, "Direction");

    // What hits it dims its lamp to half. No wire says what a property is: a number, as long as nothing does.
    const int now = mk("entity.get_property"), half = mk("math.mul"), dim = mk("entity.set_property");
    g.link(self, "Self", now, "Entity"); g.link(now, "Value", half, "A"); set(half, "B", Value::number(0.5));
    g.link(sparks, "Then", dim, "In"); g.link(self, "Self", dim, "Entity"); g.link(half, "Result", dim, "Value");
    // A colour, and one that the lamp does not have: Found is no, Value is nothing.
    const int colour = mk("entity.get_property"), paint = mk("entity.set_property"), none = mk("entity.get_property"), named = mk("entity.set_property");
    for (const int n : {colour, paint}) { set(n, "Property", Value::string("Light.Color")); g.find(n)->targ = kColor; g.link(self, "Self", n, "Entity"); }
    g.link(dim, "Then", paint, "In"); g.link(colour, "Value", paint, "Value");
    set(none, "Property", Value::string("Water.Clarity")); g.link(self, "Self", none, "Entity");
    set(named, "Property", Value::string("Agent.active")); g.find(named)->targ = kBool;
    g.link(paint, "Then", named, "In"); g.link(self, "Self", named, "Entity"); g.link(none, "Found", named, "Value");

    write_file("script_check_logic_nodes.lgraph", to_text(s).c_str());
    auto e = scn->CreateEntity("LogicNodes");
    auto sc = e->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_nodes.lgraph"));
    editor::ScriptSystem sys;
    sys.register_host(".lgraph", editor::make_logic_host());
    g_said.clear();
    const uint32_t id = e->GetId();
    g_events = {{"other", 0.0f}, {"weapon.path", 0.0f}, {"damage", 0.0f, 0, id}, {"contact.begin", 3.5f, 0, id}, {"contact.begin", 9.0f, 0, id + 1}};
    sys.update(scn, true, 0.1f, api);
    g_events.clear();
    const std::string status = sc->GetStatus();
    sys.update(scn, false, 0.1f, api);
    std::remove("script_check_logic_nodes.lgraph");

    const std::string me = std::to_string(id);
    const std::vector<std::string> expected = {
        "contacts of someone on",
        "montage " + me + " swing full 1.50 0.25 0.75",
        "montage " + me + " wave upper 1.00 0.10 0.20",
        "mesh part.glb (1 2 3) 1.00",
        "scene level2 at Door", "prefab wolf.prefab (4 5 6) 90",
        "receiver 777 " + me + " 2.50",
        "wind 3 4 2.00 0.50",
        "bone 0 mouth",
        "effect spark (0 0 0) (0 1 0) 1.00 10.00",
        "bone 0 mouth",
        "paths 0",
        "nearby " + me + " (7 8 9) 5.00 1",
        "xp 501 6",
        "xp 502 6",
        "effect beam (10 11 12) (100 101 102) 1.00 10.00",
        "param " + me + " heat 42",
        "effect dust (30 31 32) (270 270 270) 3.50 10.00",
        "get " + me + " Light.Intensity", "set " + me + " Light.Intensity 1.00 0.00 0.00",
        "get " + me + " Light.Color", "set " + me + " Light.Color 2.00 0.50 0.25",
        "get " + me + " Water.Clarity", "set " + me + " Agent.active 0.00 0.00 0.00",
    };
    const bool ok = g_said == expected;
    std::printf("  logic nodes for script functions: %d calls (expected %d), status '%s' -> %s\n", static_cast<int>(g_said.size()),
                static_cast<int>(expected.size()), status.c_str(), ok ? "OK" : "FAIL");
    for (size_t i = 0; !ok && i < std::max(g_said.size(), expected.size()); ++i)
        std::printf("    %s '%s', expected '%s'\n", i < g_said.size() && i < expected.size() && g_said[i] == expected[i] ? "  " : "->",
                    i < g_said.size() ? g_said[i].c_str() : "", i < expected.size() ? expected[i].c_str() : "");
    return ok;
}

std::vector<std::string> g_emitted;

// Every kind of node the old graphs had, except Log's text: nobody can read that here.
bool old_graph_works(const std::shared_ptr<scene::Scene>& scn, editor::ScriptApi api) {
    const char* old =
        "LOGIC 60\n"
        "V\tn\t1\t0\t0.0\t\nV\ts\t3\t0\t0.0\t0\n"
        // On Start: two wires, and a second On Start.
        "N\t1\t0\t0\t0\t\t\nN\t2\t101\t0\t0\tstarted\t\nN\t3\t105\t0\t0\tn\t\nN\t4\t301\t0\t0\t5\t\n"
        "L\t1\t2\nL\t1\t3\nL\t4\t3\t0\t1\n"
        "N\t5\t0\t0\t0\t\t\nN\t6\t104\t0\t0\tflipped\t\nL\t5\t6\n"
        // The text "0" is false; NOT and OR.
        "N\t7\t200\t0\t0\t\t\nN\t8\t310\t0\t0\ts\t\nN\t9\t101\t0\t0\twrong\t\nL\t5\t7\nL\t8\t7\t0\t1\nL\t7\t9\n"
        "N\t10\t200\t0\t0\t\t\nN\t11\t333\t0\t0\t\t\nN\t12\t332\t0\t0\t\t\nN\t13\t101\t0\t0\tright\t7\n"
        "L\t5\t10\nL\t8\t11\t0\t1\nL\t11\t12\t0\t2\nL\t12\t10\t0\t1\nL\t10\t13\n"
        // On Event ping: n = n * 1 + 1, and when that is above 5.5 the flag "big" gets it.
        "N\t20\t1\t0\t0\tping\t\nN\t21\t105\t0\t0\tn\t\nN\t22\t320\t0\t0\t\t\nN\t23\t322\t0\t0\t\t\nN\t24\t310\t0\t0\tn\t\nN\t25\t303\t0\t0\t1\t\n"
        "L\t20\t21\nL\t22\t21\t0\t1\nL\t23\t22\t0\t1\nL\t25\t22\t0\t2\nL\t24\t23\t0\t1\nL\t25\t23\t0\t2\n"
        "N\t26\t200\t0\t0\t\t\nN\t27\t330\t0\t0\t\t>\nN\t28\t302\t0\t0\t5.5\t\nN\t29\t101\t0\t0\tbig\t\n"
        "L\t21\t26\nL\t24\t27\t0\t1\nL\t28\t27\t0\t2\nL\t27\t26\t0\t1\nL\t26\t29\nL\t24\t29\t0\t1\n"
        // On Tick, On Flag with Do Once and Delay, the event's name from a pin.
        "N\t30\t4\t0\t0\t0.25\t\nN\t31\t100\t0\t0\tbeat\t\nL\t30\t31\n"
        "N\t32\t5\t0\t0\tbig\t>= 6\nN\t33\t201\t0\t0\t\t\nN\t34\t202\t0\t0\t0.15\t\nN\t35\t100\t0\t0\t\t\nN\t36\t303\t0\t0\tdone\t\n"
        "L\t32\t33\nL\t33\t34\nL\t34\t35\nL\t36\t35\t0\t1\n"
        // Keys, a flag condition in a Branch, and two nodes that lead to each other.
        "N\t40\t2\t0\t0\t32\t\nN\t41\t200\t0\t0\tbig\t== 6\nN\t42\t103\t0\t0\tstarted\t\nN\t43\t101\t0\t0\tpressed\t3\n"
        "L\t40\t41\nL\t41\t42\nL\t42\t43\nL\t43\t42\n"
        "N\t44\t3\t0\t0\t32\t\nN\t45\t101\t0\t0\tlet_go\t\nL\t44\t45\n"
        // Every event.
        "N\t50\t1\t0\t0\t*\t\nN\t51\t102\t0\t0\theard\t\nN\t52\t101\t0\t0\theard\t\nL\t50\t51\nL\t51\t52\n";
    vs::Script script;
    bool ok = editor::script_from_old_logic(old, "old", script) && !editor::script_from_old_logic("LOGIC 1\n", "none", script);
    ok = ok && editor::script_from_old_logic(old, "old", script);
    write_file("script_check_old.lgraph", vs::to_text(script).c_str());
    auto e = scn->CreateEntity("OldGraph");
    auto part = e->AddComponent<scene::ScriptComponent>(std::string("script_check_old.lgraph"));
    g_mini_flags.clear();
    g_events.clear();
    g_emitted.clear();
    g_space_down = false;
    api.emit_event = [](void*, const char* name) { g_emitted.push_back(name); };
    editor::ScriptSystem sys;
    sys.register_host(".lgraph", editor::make_logic_host());
    std::string wrong;
    const auto flag = [&](const char* key, int expected) {
        if (mini_get_flag(nullptr, key) != expected) wrong += std::string(" ") + key + "=" + std::to_string(mini_get_flag(nullptr, key));
    };
    const auto step = [&] { api.time += 0.1f; sys.update(scn, true, 0.1f, api); };      // (waits go on once per new time)
    step();
    flag("started", 1); flag("flipped", 1); flag("wrong", 0); flag("right", 7); flag("heard", 0);
    g_events = {{"ping", 0.0f}};
    step();
    g_events.clear();
    flag("big", 6); flag("heard", 1);
    g_space_down = true;
    step();
    flag("started", 0); flag("pressed", 3); flag("let_go", 0);
    g_space_down = false;
    for (int i = 0; i < 4; ++i) step();
    flag("let_go", 1);
    // 0.7 seconds: two beats, and "done" once.
    const auto said = [&](const char* name) { return std::count(g_emitted.begin(), g_emitted.end(), std::string(name)); };
    if (said("beat") != 2) wrong += " beats: " + std::to_string(said("beat"));
    if (said("done") != 1) wrong += " done: " + std::to_string(said("done"));
    const std::string status = part->GetStatus();
    sys.update(scn, false, 0.1f, api);
    scn->RemoveEntity(e);
    std::remove("script_check_old.lgraph");
    ok = ok && wrong.empty() && status == "running";
    std::printf("  a scene's own graph of before, as a script: status '%s'%s%s -> %s\n", status.c_str(), wrong.empty() ? "" : ", wrong:",
                wrong.c_str(), ok ? "OK" : "FAIL");
    return ok;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("script_check: Stage 12 scripting (Python / C++ / C#)\n");
    // Fresh compile cache so reruns are deterministic.
    { std::error_code ec; std::filesystem::remove_all("script_cache", ec); }

    auto scn = std::make_shared<scene::Scene>("script_test");
    auto obj = scn->CreateEntity("Obj");
    auto sc  = obj->AddComponent<scene::ScriptComponent>(std::string("script_check_tmp.py"));

    // v1: on_start marks, on_update moves to (1,2,3) and spawns one cube once.
    write_file("script_check_tmp.py",
               "import engine\n"
               "spawned = False\n"
               "def on_start(e):\n"
               "    engine.log('v1 start on ' + str(e))\n"
               "def on_update(e, dt):\n"
               "    global spawned\n"
               "    engine.set_position(e, 1.0, 2.0, 3.0)\n"
               "    if not spawned:\n"
               "        spawned = True\n"
               "        engine.spawn_cube(9.0, 9.0, 9.0, 1.0, 1.0, 0.0, 0.0, False)\n");

    editor::ScriptSystem sys;
    sys.register_host(".py", editor::make_python_host());

    MiniCtx ctx{scn, 0};
    editor::ScriptApi api;          // persistent table (address captured)
    api.ctx             = &ctx;
    api.log             = &mini_log;
    api.find_entity     = &mini_find;
    api.get_position    = &mini_get_pos;
    api.set_position    = &mini_set_pos;
    api.spawn_primitive = &mini_spawn;
    api.get_param_float  = &mini_get_param_float;
    api.get_param_int    = &mini_get_param_int;
    api.get_param_bool   = &mini_get_param_bool;
    api.get_param_string = &mini_get_param_string;
    api.get_flag         = &mini_get_flag;
    api.set_flag         = &mini_set_flag;
    api.distance         = &mini_distance;

    for (int i = 0; i < 3; ++i) { api.dt = 0.016f; sys.update(scn, true, 0.016f, api); }

    const glm::vec3 p1  = obj->GetTransform()->GetWorldPosition();
    const bool moved    = std::fabs(p1.x - 1) < 1e-4f && std::fabs(p1.y - 2) < 1e-4f &&
                          std::fabs(p1.z - 3) < 1e-4f;
    const bool spawned  = scn->GetEntityByName("spawned_0") != nullptr;
    const bool running  = sc->GetStatus() == "running";
    std::printf("  v1: moved %s | spawned %s | status '%s' %s\n",
                moved ? "OK" : "FAIL", spawned ? "OK" : "FAIL",
                sc->GetStatus().c_str(), running ? "OK" : "FAIL");

    // ---- hot reload: v2 moves elsewhere; on_start must re-run (fresh VM) ----
    namespace fs = std::filesystem;
    std::error_code mec;
    const auto mt_before = fs::last_write_time("script_check_tmp.py", mec);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));   // distinct mtime
    write_file("script_check_tmp.py",
               "import engine\n"
               "def on_start(e):\n"
               "    engine.set_position(e, 7.0, 42.0, 7.0)\n"
               "    engine.log('v2 start (hot reloaded)')\n");
    const auto mt_after = fs::last_write_time("script_check_tmp.py", mec);
    std::printf("  [diag] mtime changed on disk: %s (ec=%s)\n",
                mt_after != mt_before ? "yes" : "NO",
                mec ? mec.message().c_str() : "ok");
    // Cross the 0.5 s mtime-poll threshold, then run a frame.
    sys.update(scn, true, 0.6f, api);
    sys.update(scn, true, 0.016f, api);
    const glm::vec3 p2 = obj->GetTransform()->GetWorldPosition();
    const bool reloaded = std::fabs(p2.y - 42.0f) < 1e-4f;
    std::printf("  hot reload: pos (%.1f,%.1f,%.1f) -> %s\n",
                p2.x, p2.y, p2.z, reloaded ? "OK" : "FAIL");

    // ---- broken script: error status, no crash ----
    auto bad   = scn->CreateEntity("Bad");
    auto badsc = bad->AddComponent<scene::ScriptComponent>(std::string("script_check_bad.py"));
    write_file("script_check_bad.py", "def on_update(e, dt)\n    syntax error here\n");
    sys.update(scn, true, 0.016f, api);
    const bool errored = !badsc->GetStatus().empty() && badsc->GetStatus() != "running";
    std::printf("  broken script: status '%.60s' -> %s\n",
                badsc->GetStatus().c_str(), errored ? "OK (reported)" : "FAIL");

    // ---- teardown on play stop ----
    sys.update(scn, false, 0.016f, api);
    const bool torn_down = sys.active_count() == 0;

    // ================= native C++ backend (g++ -> DLL) =================
    // Uses the REAL compile pipeline; needs g++ on PATH (present on the dev
    // machine — the engine itself builds with it). In a folder like that of a
    // new project: it has no schizo_script.h, the engine's is used.
    const fs::path engine_scripts = editor::engine_scripts_dir();
    const bool sdk_ok = fs::is_regular_file(engine_scripts / "schizo_script.h", mec) &&
                        fs::is_regular_file(engine_scripts / "SchizoScript.cs", mec);
    std::printf("  the engine's own script files are found: %s\n", sdk_ok ? "OK" : "FAIL");
    bool cpp_ok = true;
    if (auto cpp_host = editor::make_cpp_host()) {
        const fs::path before = fs::current_path();
        const fs::path project = fs::temp_directory_path() /
            ("script_check_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(project / "assets" / "scripts");
        fs::current_path(project);
        const char* const script = "assets/scripts/script_check_tmp.cpp";
        auto cobj = scn->CreateEntity("CppObj");
        cobj->AddComponent<scene::ScriptComponent>(std::string(script));
        write_file(script,
                   "#include \"schizo_script.h\"\n"
                   "SCHIZO_SCRIPT void on_update(const SchizoScriptApi* api, unsigned e, float dt) {\n"
                   "    const float p[3] = {5.0f, 6.0f, 7.0f};\n"
                   "    api->set_position(api->ctx, e, p);\n"
                   "}\n");
        editor::ScriptSystem csys;
        csys.register_host(".cpp", editor::make_cpp_host());
        std::printf("  [cpp] compiling v1 (takes a moment)...\n");
        for (int i = 0; i < 2; ++i) csys.update(scn, true, 0.016f, api);
        const glm::vec3 cp1 = cobj->GetTransform()->GetWorldPosition();
        const bool cpp_moved = std::fabs(cp1.x - 5) < 1e-4f && std::fabs(cp1.y - 6) < 1e-4f;
        std::string export_error;
        const bool exported = editor::export_cpp_script(script, "game/script.dll", export_error);

        // A project's own copy of the header comes before the engine's.
        fs::copy_file(engine_scripts / "schizo_script.h", "assets/scripts/schizo_script.h", mec);
        std::ofstream("assets/scripts/schizo_script.h", std::ios::app) << "\n#define OF_THE_PROJECT 1\n";
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        write_file(script,
                   "#include \"schizo_script.h\"\n"
                   "#ifndef OF_THE_PROJECT\n"
                   "#error the header of the engine\n"
                   "#endif\n"
                   "SCHIZO_SCRIPT void on_start(const SchizoScriptApi* api, unsigned e) {\n"
                   "    const float p[3] = {11.0f, 22.0f, 33.0f};\n"
                   "    api->set_position(api->ctx, e, p);\n"
                   "    api->log(api->ctx, \"C++ v2 hot reloaded\");\n"
                   "}\n");
        std::printf("  [cpp] recompiling v2 (hot reload)...\n");
        csys.update(scn, true, 0.6f, api);
        csys.update(scn, true, 0.016f, api);
        const glm::vec3 cp2 = cobj->GetTransform()->GetWorldPosition();
        const bool cpp_reloaded = std::fabs(cp2.y - 22.0f) < 1e-4f;
        csys.update(scn, false, 0.016f, api);   // frees + deletes the dlls
        std::printf("  cpp: moved %s | hot reload with the project's own header %s | built for a game %s %s\n",
                    cpp_moved ? "OK" : "FAIL", cpp_reloaded ? "OK" : "FAIL", exported ? "OK" : "FAIL", export_error.c_str());
        cpp_ok = cpp_moved && cpp_reloaded && exported;
        fs::current_path(before);
        fs::remove_all(project, mec);
    } else {
        std::printf("  cpp: backend unavailable on this platform — skipped\n");
    }

    // ================= C# backend (.NET via hostfxr) =================
    // Real pipeline: dotnet build + hostfxr load. Needs the .NET SDK; the
    // first build can take several seconds (SDK warmup).
    bool cs_ok = true;
    if (auto cs_probe = editor::make_cs_host()) {
        auto csobj = scn->CreateEntity("CsObj");
        csobj->AddComponent<scene::ScriptComponent>(std::string("script_check_tmp.cs"));
        write_file("script_check_tmp.cs",
                   "using Schizo;\n"
                   "public static class Script {\n"
                   "    public static void OnStart(Api api, uint e) {\n"
                   "        api.Log(\"C# v1 start\");\n"
                   "    }\n"
                   "    public static void OnUpdate(Api api, uint e, float dt) {\n"
                   "        api.SetPosition(e, 13.0f, 14.0f, 15.0f);\n"
                   "    }\n"
                   "}\n");
        editor::ScriptSystem cssys;
        cssys.register_host(".cs", editor::make_cs_host());
        std::printf("  [cs] dotnet build v1 (can take a while on first run)...\n");
        for (int i = 0; i < 2; ++i) cssys.update(scn, true, 0.016f, api);
        const glm::vec3 sp1 = csobj->GetTransform()->GetWorldPosition();
        const bool cs_moved = std::fabs(sp1.x - 13) < 1e-4f && std::fabs(sp1.y - 14) < 1e-4f;

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        write_file("script_check_tmp.cs",
                   "using Schizo;\n"
                   "public static class Script {\n"
                   "    public static void OnStart(Api api, uint e) {\n"
                   "        api.SetPosition(e, 44.0f, 55.0f, 66.0f);\n"
                   "        api.Log(\"C# v2 hot reloaded\");\n"
                   "    }\n"
                   "}\n");
        std::printf("  [cs] dotnet build v2 (hot reload)...\n");
        cssys.update(scn, true, 0.6f, api);
        cssys.update(scn, true, 0.016f, api);
        const glm::vec3 sp2 = csobj->GetTransform()->GetWorldPosition();
        const bool cs_reloaded = std::fabs(sp2.y - 55.0f) < 1e-4f;
        cssys.update(scn, false, 0.016f, api);
        std::printf("  cs: moved %s | hot reload %s\n",
                    cs_moved ? "OK" : "FAIL", cs_reloaded ? "OK" : "FAIL");
        cs_ok = cs_moved && cs_reloaded;
        std::remove("script_check_tmp.cs");
    } else {
        std::printf("  cs: backend unavailable on this platform — skipped\n");
    }

    // ============== script public parameters (Stage 12 script fields) ==============
    // (a) the @param scanner reads declarations straight from source (no execution);
    // (b) get_param_* returns the entity's Inspector-authored override at runtime.
    bool params_ok = false;
    {
        write_file("script_check_params.py",
                   "# @param speed float 90.0 Spin Speed\n"
                   "# @param glow bool true\n"
                   "import engine\n"
                   "def on_update(e, dt):\n"
                   "    s = engine.get_param_float(e, 'speed', 90.0)\n"
                   "    engine.set_position(e, s, 0.0, 0.0)\n");
        auto decls = editor::scan_script_params("script_check_params.py");
        const bool scan_ok = decls.size() == 2 &&
                             decls[0].name == "speed" && decls[0].type == "float" &&
                             decls[0].def == "90.0" && decls[0].label == "Spin Speed" &&
                             decls[1].name == "glow" && decls[1].type == "bool";

        auto pobj = scn->CreateEntity("ParamObj");
        auto psc  = pobj->AddComponent<scene::ScriptComponent>(std::string("script_check_params.py"));
        psc->SetParam("speed", "250");          // stand-in for an Inspector edit
        editor::ScriptSystem psys;
        psys.register_host(".py", editor::make_python_host());
        for (int i = 0; i < 2; ++i) psys.update(scn, true, 0.016f, api);
        const glm::vec3 pp = pobj->GetTransform()->GetWorldPosition();
        const bool runtime_ok = std::fabs(pp.x - 250.0f) < 1e-3f;   // override, not the 90 default
        psys.update(scn, false, 0.016f, api);
        params_ok = scan_ok && runtime_ok;
        std::printf("  params: scan %s | runtime override %s (x=%.1f, expected 250)\n",
                    scan_ok ? "OK" : "FAIL", runtime_ok ? "OK" : "FAIL", pp.x);
        std::remove("script_check_params.py");
    }

    // ---- Unity-style public fields: auto-discovery + global injection --------
    // A script with plain module-level variables (NO @param, NO get_param calls)
    // must (a) expose them as fields and (b) pick up Inspector overrides at run.
    bool fields_ok = false;
    {
        write_file("script_check_auto.py",
                   "import engine\n"
                   "speed = 5.0\n"       // float field
                   "count = 3\n"         // int field
                   "flag = True\n"       // bool field
                   "_hidden = 1.0\n"     // underscore -> NOT a field
                   "def on_update(e, dt):\n"
                   "    engine.set_position(e, speed, count, 0.0)\n");   // uses the globals directly
        auto ad = editor::scan_script_params("script_check_auto.py");
        bool has_speed = false, has_count = false, has_flag = false, has_hidden = false;
        for (const auto& d : ad) {
            if (d.name == "speed" && d.type == "float") has_speed = true;
            if (d.name == "count" && d.type == "int")   has_count = true;
            if (d.name == "flag"  && d.type == "bool")  has_flag  = true;
            if (d.name == "_hidden") has_hidden = true;
        }
        const bool scan_ok = ad.size() == 3 && has_speed && has_count && has_flag && !has_hidden;

        auto aobj = scn->CreateEntity("AutoObj");
        auto asc  = aobj->AddComponent<scene::ScriptComponent>(std::string("script_check_auto.py"));
        asc->SetParam("speed", "20");   // stand-in for Inspector edits
        asc->SetParam("count", "7");
        editor::ScriptSystem asys;
        asys.register_host(".py", editor::make_python_host());
        for (int i = 0; i < 2; ++i) asys.update(scn, true, 0.016f, api);
        const glm::vec3 ap = aobj->GetTransform()->GetWorldPosition();
        const bool inject_ok = std::fabs(ap.x - 20.0f) < 1e-3f && std::fabs(ap.y - 7.0f) < 1e-3f;
        asys.update(scn, false, 0.016f, api);
        fields_ok = scan_ok && inject_ok;
        std::printf("  fields: auto-discover %s | global injection %s (x=%.1f y=%.1f, expected 20,7)\n",
                    scan_ok ? "OK" : "FAIL", inject_ok ? "OK" : "FAIL", ap.x, ap.y);
        std::remove("script_check_auto.py");
    }

    // ---- expanded API: world flags + spatial verbs ----
    bool api2_ok = false;
    {
        write_file("script_check_api2.py",
                   "import engine\n"
                   "def on_update(e, dt):\n"
                   "    engine.set_flag('score', 42)\n"
                   "    engine.set_position(e, float(engine.get_flag('score')), 0.0, 0.0)\n");
        auto o = scn->CreateEntity("Api2");
        o->AddComponent<scene::ScriptComponent>(std::string("script_check_api2.py"));
        editor::ScriptSystem s2;
        s2.register_host(".py", editor::make_python_host());
        for (int i = 0; i < 2; ++i) s2.update(scn, true, 0.016f, api);
        const glm::vec3 fp = o->GetTransform()->GetWorldPosition();
        api2_ok = std::fabs(fp.x - 42.0f) < 1e-3f;
        s2.update(scn, false, 0.016f, api);
        std::printf("  api2: set_flag/get_flag round-trip via script %s (x=%.1f, expected 42)\n",
                    api2_ok ? "OK" : "FAIL", fp.x);
        std::remove("script_check_api2.py");
    }

    bool animation_api_ok = false;
    {
        write_file("script_check_animation.py",
            "import engine\n"
            "def on_update(e, dt):\n"
            "    ok = engine.play_animation(e, 'mouth_beam', False, 0.62, 0.12, True)\n"
            "    p = engine.bone_position(e, 'mouth')\n"
            "    missing = engine.bone_position(e, 'missing')\n"
            "    if ok and p is not None and missing is None:\n"
            "        engine.set_position(e, p[0], p[1], p[2])\n");
        auto o = scn->CreateEntity("AnimationAPI");
        auto* component = o->AddComponent<scene::ScriptComponent>(std::string("script_check_animation.py")).get();
        auto copy = api;
        copy.play_animation = [](void*, uint32_t, const char* clip, bool loop, float speed, float blend, bool restart) {
            return std::string(clip) == "mouth_beam" && !loop && std::abs(speed-.62f)<.001f && std::abs(blend-.12f)<.001f && restart;
        };
        copy.bone_position = [](void*, uint32_t, const char* bone, float* p) {
            if (std::string(bone) != "mouth") return false;
            p[0]=3; p[1]=4; p[2]=5; return true;
        };
        editor::ScriptSystem s2; s2.register_host(".py", editor::make_python_host());
        s2.update(scn, true, .016f, copy);
        animation_api_ok = glm::length(o->GetTransform()->GetWorldPosition()-glm::vec3(3,4,5)) < .001f && component->GetStatus() == "running";
        s2.update(scn, false, .016f, copy);
        std::printf("  named animation + locator API: %s\n", animation_api_ok ? "OK" : "FAIL");
        std::remove("script_check_animation.py");
    }

    // ================= logic graph backend (.lgraph) =================
    // A visual script through the same ScriptSystem: Begin Play places the
    // entity, Tick moves it along X by 2 * dt, and a broken graph reports the
    // node instead of running.
    bool logic_ok = false;
    {
        using namespace schizo::vs;
        Script s;
        s.name = "mover";
        Graph& g = s.add_graph(GraphKind::Event, "EventGraph");
        auto mk = [&](const char* def) { return g.add(def).id; };
        const int begin = mk("event.begin_play"), self1 = mk("self"), set = mk("entity.set_position");
        g.find(set)->set_default("Position", Value::vec3({5.0f, 0.0f, 0.0f}));
        g.link(begin, "Then", set, "In"); g.link(self1, "Self", set, "Entity");
        const int tick = mk("event.tick"), self2 = mk("self"), mv = mk("entity.translate");
        const int mul = mk("math.mul"), vec = mk("vec3.make");
        g.find(mul)->set_default("B", Value::number(2.0));
        g.link(tick, "Then", mv, "In"); g.link(self2, "Self", mv, "Entity");
        g.link(tick, "Delta Seconds", mul, "A"); g.link(mul, "Result", vec, "X"); g.link(vec, "Result", mv, "Delta");
        write_file("script_check_logic.lgraph", to_text(s).c_str());

        auto le = scn->CreateEntity("LogicObj");
        auto lsc = le->AddComponent<scene::ScriptComponent>(std::string("script_check_logic.lgraph"));
        // translate is not in the mini table by default: give it one.
        api.translate = [](void* c, uint32_t e, const float d[3]) {
            auto* m = static_cast<MiniCtx*>(c);
            if (auto ent = m->scn->GetEntityById(e)) {
                const glm::vec3 p = ent->GetTransform()->GetWorldPosition();
                ent->GetTransform()->SetLocalPosition(p + glm::vec3(d[0], d[1], d[2]));
            }
        };
        editor::ScriptSystem ls;
        ls.register_host(".lgraph", editor::make_logic_host());
        for (int i = 0; i < 10; ++i) ls.update(scn, true, 0.1f, api);
        const glm::vec3 lp = le->GetTransform()->GetWorldPosition();
        const bool moved_right = std::fabs(lp.x - 7.0f) < 1e-3f;   // 5 + 10 * (2 * 0.1)
        const bool status_ok = lsc->GetStatus() == "running";

        // A graph with a type error must be refused with a message.
        Script bad;
        Graph& bg = bad.add_graph(GraphKind::Event, "EventGraph");
        const int bb = bg.add("event.begin_play").id, br = bg.add("flow.branch").id, bv = bg.add("vec3.make").id;
        bg.link(bb, "Then", br, "In"); bg.link(bv, "Result", br, "Condition");
        write_file("script_check_logic_bad.lgraph", to_text(bad).c_str());
        auto be = scn->CreateEntity("LogicBad");
        auto bsc = be->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_bad.lgraph"));
        ls.update(scn, true, 0.1f, api);
        const bool refused = bsc->GetStatus().find("cannot connect") != std::string::npos;
        ls.update(scn, false, 0.1f, api);

        // Events: Key Pressed fires once per press, and a gameplay event
        // arrives with its value.
        Script es;
        es.name = "events";
        Graph& eg = es.add_graph(GraphKind::Event, "EventGraph");
        es.add_variable("presses", kInt);
        const int kp = eg.add("event.key_pressed").id;
        eg.find(kp)->name = "Space";
        const int get = eg.add("var.get").id, add1 = eg.add("math.add").id, setv = eg.add("var.set").id;
        eg.find(get)->name = "presses"; eg.find(setv)->name = "presses";
        eg.find(add1)->set_default("B", Value::integer(1));
        const int sp = eg.add("entity.set_position").id, s3 = eg.add("self").id, mkv = eg.add("vec3.make").id;
        eg.link(kp, "Then", setv, "In"); eg.link(get, "Value", add1, "A"); eg.link(add1, "Result", setv, "Value");
        eg.link(setv, "Then", sp, "In"); eg.link(s3, "Self", sp, "Entity");
        eg.link(setv, "Value", mkv, "X"); eg.link(mkv, "Result", sp, "Position");
        const int ge = eg.add("event.gameplay").id;
        eg.find(ge)->name = "door.open";
        const int sp2 = eg.add("entity.set_position").id, s4 = eg.add("self").id, mkv2 = eg.add("vec3.make").id;
        eg.link(ge, "Then", sp2, "In"); eg.link(s4, "Self", sp2, "Entity");
        eg.link(ge, "Value", mkv2, "Y"); eg.link(mkv2, "Result", sp2, "Position");
        write_file("script_check_logic_ev.lgraph", to_text(es).c_str());
        auto ee = scn->CreateEntity("LogicEv");
        ee->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_ev.lgraph"));
        api.key_down = [](void*, int key) { return key == 32 && g_space_down; };
        api.event_count = [](void*) { return static_cast<int>(g_events.size()); };
        api.event_get = [](void*, int i, char* name, int name_size, uint32_t* inst, uint32_t* tgt, float* value,
                           char* param, int param_size) {
            if (i < 0 || i >= static_cast<int>(g_events.size())) return false;
            std::snprintf(name, static_cast<size_t>(name_size), "%s", g_events[static_cast<size_t>(i)].name);
            if (param_size > 0) param[0] = 0;
            *inst = g_events[static_cast<size_t>(i)].instigator;
            *tgt = g_events[static_cast<size_t>(i)].target;
            *value = g_events[static_cast<size_t>(i)].value;
            return true;
        };
        editor::ScriptSystem evs;
        evs.register_host(".lgraph", editor::make_logic_host());
        evs.update(scn, true, 0.1f, api);                       // start
        g_space_down = true;  evs.update(scn, true, 0.1f, api); // press 1
        evs.update(scn, true, 0.1f, api);                       // held: no second press
        g_space_down = false; evs.update(scn, true, 0.1f, api);
        g_space_down = true;  evs.update(scn, true, 0.1f, api); // press 2
        const float presses_x = ee->GetTransform()->GetWorldPosition().x;
        g_space_down = false;
        g_events = {{"other", 1.0f}, {"door.open", 9.0f}};
        evs.update(scn, true, 0.1f, api);
        g_events.clear();
        const float door_y = ee->GetTransform()->GetWorldPosition().y;
        evs.update(scn, false, 0.1f, api);
        const bool events_ok = std::fabs(presses_x - 2.0f) < 1e-4f && std::fabs(door_y - 9.0f) < 1e-4f;
        std::printf("  logic events: key presses counted %.0f (expected 2), gameplay event value %.0f (expected 9) -> %s\n",
                    presses_x, door_y, events_ok ? "OK" : "FAIL");
        std::remove("script_check_logic_ev.lgraph");

        // A button and a door, the way a level wires them: the button's graph
        // holds a reference to the door (set in the Inspector, by name) and
        // sends it an event from Begin Play; the door's graph multiplies what
        // it is sent by its own Inspector value. The button is created FIRST,
        // so this only works if the door's script exists before any Begin Play.
        bool button_door_ok = false;
        {
        Script bs;
        bs.name = "button";
        Graph& bg = bs.add_graph(GraphKind::Event, "EventGraph");
        bs.add_variable("door", kEntity).exposed = true;
        bs.add_variable("push", kFloat, Value::number(1.0)).exposed = true;
        {
            const int bp = bg.add("event.begin_play").id, send = bg.add("event.send").id;
            const int door = bg.add("var.get").id, push = bg.add("var.get").id;
            bg.find(send)->name = "open";
            bg.find(send)->params = {Param{"amount", kFloat, Value::number(0.0)}};
            bg.find(door)->name = "door"; bg.find(push)->name = "push";
            bg.link(bp, "Then", send, "In"); bg.link(door, "Value", send, "Target"); bg.link(push, "Value", send, "amount");
        }
        write_file("script_check_logic_button.lgraph", to_text(bs).c_str());
        Script ds;
        ds.name = "door";
        Graph& dg = ds.add_graph(GraphKind::Event, "EventGraph");
        ds.add_variable("height", kFloat, Value::number(1.0)).exposed = true;
        ds.add_variable("offset", kVec3).exposed = true;
        ds.add_variable("hidden", kFloat, Value::number(5.0));   // not exposed: not a field
        {
            const int op = dg.add("event.custom").id, mul = dg.add("math.mul").id, h = dg.add("var.get").id;
            const int mk = dg.add("vec3.make").id, off = dg.add("var.get").id, addv = dg.add("math.add").id;
            const int setp = dg.add("entity.set_position").id, self = dg.add("self").id;
            dg.find(op)->name = "open";
            dg.find(op)->params = {Param{"amount", kFloat, Value::number(0.0)}};
            dg.find(h)->name = "height"; dg.find(off)->name = "offset";
            dg.find(mul)->targ = kFloat; dg.find(addv)->targ = kVec3;
            dg.link(op, "amount", mul, "A"); dg.link(h, "Value", mul, "B"); dg.link(mul, "Result", mk, "Y");
            dg.link(mk, "Result", addv, "A"); dg.link(off, "Value", addv, "B");
            dg.link(op, "Then", setp, "In"); dg.link(self, "Self", setp, "Entity"); dg.link(addv, "Result", setp, "Position");
        }
        write_file("script_check_logic_door.lgraph", to_text(ds).c_str());
        auto button = scn->CreateEntity("LogicButton");
        auto btn_sc = button->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_button.lgraph"));
        auto door = scn->CreateEntity("LogicDoor");
        auto dsc = door->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_door.lgraph"));
        btn_sc->SetParam("door", "LogicDoor");
        btn_sc->SetParam("push", "2");
        dsc->SetParam("height", "3");
        dsc->SetParam("offset", "10,0,-4");
        const auto fields = editor::scan_script_params("script_check_logic_door.lgraph");
        const bool fields_ok = fields.size() == 2 && fields[0].name == "height" && fields[0].type == "float" &&
                               fields[0].def == "1.0" && fields[1].name == "offset" && fields[1].type == "vec3";
        const auto bfields = editor::scan_script_params("script_check_logic_button.lgraph");
        const bool bfields_ok = bfields.size() == 2 && bfields[0].type == "entity" && bfields[1].type == "float";
        editor::ScriptSystem bds;
        bds.register_host(".lgraph", editor::make_logic_host());
        bds.update(scn, true, 0.1f, api);
        const glm::vec3 dpos = door->GetTransform()->GetWorldPosition();
        bds.update(scn, false, 0.1f, api);
        const bool door_ok = std::fabs(dpos.x - 10.0f) < 1e-4f && std::fabs(dpos.y - 6.0f) < 1e-4f &&
                             std::fabs(dpos.z + 4.0f) < 1e-4f;
        std::printf("  logic button -> door: door at (%.1f, %.1f, %.1f) (expected 10.0, 6.0, -4.0), "
                    "Inspector fields %s -> %s\n",
                    dpos.x, dpos.y, dpos.z, fields_ok && bfields_ok ? "listed" : "WRONG",
                    door_ok && fields_ok && bfields_ok ? "OK" : "FAIL");
        std::remove("script_check_logic_button.lgraph");
        std::remove("script_check_logic_door.lgraph");
        button_door_ok = door_ok && fields_ok && bfields_ok;
        }

        // The debugger, the way the graph editor uses it: a breakpoint set by
        // FILE before Play, a stop, values read, a step, and Play ending while
        // a script is still stopped.
        bool debugger_ok = false;
        {
            Script cs;
            cs.name = "counter";
            Graph& cg = cs.add_graph(GraphKind::Event, "EventGraph");
            cs.add_variable("count", kInt);
            const int tick = cg.add("event.tick").id, get = cg.add("var.get").id, add1 = cg.add("math.add").id;
            const int setv = cg.add("var.set").id, mk = cg.add("vec3.make").id, setp = cg.add("entity.set_position").id;
            const int self = cg.add("self").id, never = cg.add("print").id;
            cg.find(get)->name = "count"; cg.find(setv)->name = "count";
            cg.find(add1)->targ = kInt;
            cg.find(add1)->set_default("B", Value::integer(1));
            cg.link(tick, "Then", setv, "In"); cg.link(get, "Value", add1, "A"); cg.link(add1, "Result", setv, "Value");
            cg.link(setv, "Then", setp, "In"); cg.link(self, "Self", setp, "Entity");
            cg.link(setv, "Value", mk, "X"); cg.link(mk, "Result", setp, "Position");
            (void)never;
            write_file("script_check_logic_dbg.lgraph", to_text(cs).c_str());
            auto ce = scn->CreateEntity("LogicCounter");
            ce->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_dbg.lgraph"));
            auto ce2 = scn->CreateEntity("LogicCounter2");   // the same file on a second object
            ce2->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_dbg.lgraph"));
            editor::ScriptSystem dss;
            dss.register_host(".lgraph", editor::make_logic_host());
            editor::LogicDebugger* dbg = editor::logic_debugger();
            bool ok = dbg != nullptr;
            const std::string dbg_file = editor::logic_script_key("script_check_logic_dbg.lgraph");
            if (dbg) {
                dbg->set_breakpoints("./script_check_logic_dbg.lgraph", {{0, setp}});   // another spelling of the path
                dss.update(scn, true, 0.1f, api);
                editor::LogicDebugTarget where;
                int pg = -1, pn = 0;
                const bool stopped = dbg->paused(&where, &pg, &pn);
                std::string count_text, out_text, none;
                const bool have_var = dbg->variable_text(ce->GetId(), "count", count_text);
                const bool have_out = dbg->output_text(ce->GetId(), dbg_file, 0, setv, 0, out_text);
                const bool pure_none = !dbg->output_text(ce->GetId(), dbg_file, 0, add1, 0, none);
                const float x_stopped = ce->GetTransform()->GetWorldPosition().x;
                dss.update(scn, true, 0.1f, api);   // stopped: nothing runs
                std::string still;
                dbg->variable_text(ce->GetId(), "count", still);
                ok = ok && stopped && where.entity == ce->GetId() && pg == 0 && pn == setp && have_var && count_text == "1" &&
                     have_out && out_text == "1" && pure_none && std::fabs(x_stopped) < 1e-4f && still == "1";
                // The call it is in, and a value worked out from a variable.
                const auto  calls = dbg->calls();
                std::string watched, wrong;
                ok = ok && calls.size() == 1 && calls[0].entity == ce->GetId() && calls[0].path == dbg_file && calls[0].graph == 0 && calls[0].node == setp &&
                     dbg->watch_text(ce->GetId(), 0, "count * 2 + 1", watched) && watched == "3" &&
                     !dbg->watch_text(ce->GetId(), 0, "nobody", wrong) && !wrong.empty();
                dbg->resume(editor::LogicStep::Continue);
                const float x_after = ce->GetTransform()->GetWorldPosition().x;
                editor::LogicDebugTarget after;
                const uint32_t second_stop_entity = dbg->paused(&after) ? after.entity : 0u;
                ok = ok && std::fabs(x_after - 1.0f) < 1e-4f;
                // Continuing the first object let the frame go on: the second
                // object runs the same file, so it stopped at the same node,
                // in the SAME frame (its Tick was not lost to the breakpoint).
                editor::LogicDebugTarget second;
                const bool stopped2 = stopped && second_stop_entity == ce2->GetId();
                int same_file = 0;
                for (const editor::LogicDebugTarget& tg : dbg->targets())
                    if (tg.path.size() >= 29 && tg.path.compare(tg.path.size() - 29, 29, "script_check_logic_dbg.lgraph") == 0) ++same_file;
                (void)second;
                ok = ok && stopped2 && same_file == 2;
                // Stepping the second object off the end of its Tick ends the frame.
                dbg->resume(editor::LogicStep::Over);
                ok = ok && !dbg->paused() && std::fabs(ce2->GetTransform()->GetWorldPosition().x - 1.0f) < 1e-4f;
                // A new frame stops at the first object again.
                dss.update(scn, true, 0.1f, api);
                ok = ok && dbg->paused(&second) && second.entity == ce->GetId();
                // Stop Play while stopped at a breakpoint: nothing may be left hanging.
                dss.update(scn, false, 0.1f, api);
                ok = ok && !dbg->paused() && dbg->targets().empty();
                // Tracing, with the breakpoint gone.
                dbg->set_breakpoints("script_check_logic_dbg.lgraph", {});
                dbg->want_tracing();
                dss.update(scn, true, 0.1f, api);
                dss.update(scn, true, 0.1f, api);
                const double ran = dbg->seconds_since_run(ce->GetId(), dbg_file, 0, setp);
                const double not_run = dbg->seconds_since_run(ce->GetId(), dbg_file, 0, never);
                ok = ok && !dbg->paused() && ran >= 0.0 && ran < 5.0 && not_run < 0.0;
                dss.update(scn, false, 0.1f, api);
                std::printf("  logic debugger: stopped=%d at node %d (expected %d), count '%s', pin '%s', x %.1f -> %.1f, "
                            "second object stopped=%d, traced %.3fs / %.0f -> %s\n",
                            stopped ? 1 : 0, pn, setp, count_text.c_str(), out_text.c_str(), x_stopped, x_after,
                            stopped2 ? 1 : 0, ran, not_run, ok ? "OK" : "FAIL");
            }
            std::remove("script_check_logic_dbg.lgraph");
            debugger_ok = ok;
        }

        // Events about the object the script is on: a trigger volume hears the
        // actor that enters IT, not the one that enters another volume, and a
        // Timeline it starts moves it over the following frames.
        bool scoped_ok = false;
        {
            Script zs;
            zs.name = "zone";
            Graph& zg = zs.add_graph(GraphKind::Event, "EventGraph");
            zs.add_variable("entered", kInt);
            zs.add_variable("hurt", kFloat);
            const int en = zg.add("event.trigger_enter").id, get = zg.add("var.get").id, add1 = zg.add("math.add").id;
            const int setv = zg.add("var.set").id, tl = zg.add("flow.timeline").id;
            const int mk = zg.add("vec3.make").id, setp = zg.add("entity.set_position").id, self = zg.add("self").id;
            const int mul = zg.add("math.mul").id;
            zg.find(get)->name = "entered"; zg.find(setv)->name = "entered";
            zg.find(add1)->targ = kInt; zg.find(add1)->set_default("B", Value::integer(1));
            zg.find(tl)->set_default("Duration", Value::number(0.4));
            zg.find(mul)->targ = kFloat; zg.find(mul)->set_default("B", Value::number(8.0));
            zg.link(en, "Then", setv, "In"); zg.link(get, "Value", add1, "A"); zg.link(add1, "Result", setv, "Value");
            zg.link(setv, "Then", tl, "Play from Start");
            zg.link(tl, "Update", setp, "In"); zg.link(tl, "Alpha", mul, "A"); zg.link(mul, "Result", mk, "Y");
            zg.link(self, "Self", setp, "Entity"); zg.link(mk, "Result", setp, "Position");
            const int ab = zg.add("event.about_me").id, seth = zg.add("var.set").id;
            zg.find(ab)->name = "damage.dealt"; zg.find(seth)->name = "hurt";
            zg.link(ab, "Then", seth, "In"); zg.link(ab, "Value", seth, "Value");
            write_file("script_check_logic_zone.lgraph", to_text(zs).c_str());
            auto zone = scn->CreateEntity("LogicZone");
            zone->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_zone.lgraph"));
            const uint32_t zid = zone->GetId();
            editor::ScriptSystem zss;
            zss.register_host(".lgraph", editor::make_logic_host());
            editor::LogicDebugger* zd = editor::logic_debugger();
            double script_time = 100.0;
            auto step = [&](float dt) {
                script_time += dt;
                api.time = script_time;   // the host advances waits and timelines once per new time
                zss.update(scn, true, dt, api);
            };
            step(0.1f);
            g_events = {{"trigger.enter", 0.0f, 77u, zid + 1000u},   // someone else's volume
                        {"trigger.enter", 0.0f, 77u, zid},           // this one
                        {"damage.dealt", 3.0f, 5u, 6u},              // not about it
                        {"damage.dealt", 7.0f, 5u, zid}};            // about it
            step(0.1f);
            g_events.clear();
            std::string entered, hurt;
            if (zd) { zd->variable_text(zid, "entered", entered); zd->variable_text(zid, "hurt", hurt); }
            step(0.1f); step(0.1f);
            const float y_mid = zone->GetTransform()->GetWorldPosition().y;
            step(0.1f); step(0.1f); step(0.1f);
            const float y_end = zone->GetTransform()->GetWorldPosition().y;
            zss.update(scn, false, 0.1f, api);
            scoped_ok = entered == "1" && hurt == "7.0" && y_mid > 2.0f && y_mid < 6.5f && std::fabs(y_end - 8.0f) < 1e-3f;
            std::printf("  logic scoped events: entered '%s' (expected 1), hurt '%s' (expected 7.0), timeline y %.2f then %.2f "
                        "(expected 8.00) -> %s\n", entered.c_str(), hurt.c_str(), y_mid, y_end, scoped_ok ? "OK" : "FAIL");
            std::remove("script_check_logic_zone.lgraph");
        }

        // A script with a parent, from files: the child replaces Begin Play
        // and still runs the parent's; a breakpoint set in the PARENT's file
        // stops the child's object and says so; and a parent that changed on
        // disk is what the next Play runs.
        bool inherit_ok = false;
        {
            auto write_parent = [&](double height) {
                Script ps;
                ps.name = "base";
                Graph& pg = ps.add_graph(GraphKind::Event, "EventGraph");
                ps.add_variable("height", kFloat, Value::number(height)).exposed = true;
                const int bp = pg.add("event.begin_play").id, setp = pg.add("entity.set_position").id, self = pg.add("self").id;
                const int mk = pg.add("vec3.make").id, get = pg.add("var.get").id;
                pg.find(get)->name = "height";
                pg.link(bp, "Then", setp, "In"); pg.link(self, "Self", setp, "Entity");
                pg.link(get, "Value", mk, "Y"); pg.link(mk, "Result", setp, "Position");
                write_file("script_check_logic_base.lgraph", to_text(ps).c_str());
                return setp;
            };
            const int parent_setp = write_parent(2.0);
            Script cs;
            cs.name = "child";
            cs.parent = "script_check_logic_base.lgraph";
            Graph& cg = cs.add_graph(GraphKind::Event, "EventGraph");
            cs.add_variable("seen", kInt);
            {
                const int bp = cg.add("event.begin_play").id, setv = cg.add("var.set").id, up = cg.add("event.call").id;
                cg.find(setv)->name = "seen";
                cg.find(setv)->set_default("Value", Value::integer(1));
                cg.find(up)->name = "Parent::event.begin_play";
                cg.link(bp, "Then", setv, "In"); cg.link(setv, "Then", up, "In");
            }
            write_file("script_check_logic_child.lgraph", to_text(cs).c_str());
            // The Inspector lists the parent's exposed variables as the child's fields.
            const auto kid_fields = editor::scan_script_params("script_check_logic_child.lgraph");
            const bool kid_fields_ok = kid_fields.size() == 1 && kid_fields[0].name == "height" && kid_fields[0].def == "2.0";
            auto kid = scn->CreateEntity("LogicChild");
            kid->AddComponent<scene::ScriptComponent>(std::string("script_check_logic_child.lgraph"));
            editor::ScriptSystem iss;
            iss.register_host(".lgraph", editor::make_logic_host());
            editor::LogicDebugger* idb = editor::logic_debugger();
            const std::string base_key = editor::logic_script_key("script_check_logic_base.lgraph");
            const std::string child_key = editor::logic_script_key("script_check_logic_child.lgraph");
            bool ok = idb != nullptr && kid_fields_ok;
            if (idb) {
                idb->set_breakpoints("script_check_logic_base.lgraph", {{0, parent_setp}});
                iss.update(scn, true, 0.1f, api);
                editor::LogicDebugTarget where;
                int g = -1, n = 0;
                const bool stopped = idb->paused(&where, &g, &n);
                std::string seen;
                idb->variable_text(kid->GetId(), "seen", seen);
                bool both_files = false, child_file = false;
                for (const editor::LogicDebugTarget& tg : idb->targets())
                    if (tg.entity == kid->GetId()) {
                        both_files = both_files || tg.path == base_key;
                        child_file = child_file || tg.path == child_key;
                    }
                ok = ok && stopped && where.entity == kid->GetId() && where.path == base_key && g == 0 && n == parent_setp && seen == "1" &&
                     both_files && child_file;
                idb->resume(editor::LogicStep::Continue);
                const float y1 = kid->GetTransform()->GetWorldPosition().y;
                iss.update(scn, false, 0.1f, api);
                idb->set_breakpoints("script_check_logic_base.lgraph", {});
                // The parent changes on disk (a different size, so the change
                // shows whatever the clock's resolution): the next Play uses it.
                write_parent(12.5);
                iss.update(scn, true, 0.1f, api);
                const float y2 = kid->GetTransform()->GetWorldPosition().y;
                iss.update(scn, false, 0.1f, api);
                ok = ok && std::fabs(y1 - 2.0f) < 1e-4f && std::fabs(y2 - 12.5f) < 1e-4f;
                std::printf("  logic parent script: stopped in '%s' graph %d node %d (expected the parent's, 0, %d), child ran first: seen '%s', "
                            "y %.1f then %.1f after the parent changed (expected 2.0, 12.5) -> %s\n",
                            where.path.size() > 30 ? where.path.c_str() + where.path.size() - 30 : where.path.c_str(), g, n, parent_setp,
                            seen.c_str(), y1, y2, ok ? "OK" : "FAIL");
            }
            std::remove("script_check_logic_base.lgraph");
            std::remove("script_check_logic_child.lgraph");
            inherit_ok = ok;
        }
        const bool covered = every_function_has_a_node();
        const bool nodes_ok = script_nodes_work(scn, api);
        const bool old_ok = old_graph_works(scn, api);
        logic_ok = moved_right && status_ok && refused && events_ok && button_door_ok && debugger_ok && scoped_ok && inherit_ok &&
                   covered && nodes_ok && old_ok;
        std::printf("  logic graph: x=%.2f (expected 7.00), status '%s', bad graph '%.50s' -> %s\n",
                    lp.x, lsc->GetStatus().c_str(), bsc->GetStatus().c_str(), logic_ok ? "OK" : "FAIL");
        std::remove("script_check_logic.lgraph");
        std::remove("script_check_logic_bad.lgraph");
    }

    std::remove("script_check_tmp.py");
    std::remove("script_check_bad.py");
    const bool ok = moved && spawned && running && reloaded && errored && torn_down &&
                    sdk_ok && cpp_ok && cs_ok && params_ok && fields_ok && api2_ok && animation_api_ok && logic_ok;
    std::printf("script_check: %s\n", ok ? "ALL OK" : "FAIL");
    return ok ? 0 : 1;
}
