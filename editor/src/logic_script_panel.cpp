#include "logic_script_panel.h"

#include "logic_debug.h"
#include "logic_nodes.h"
#include "logic_script_interfaces.h"
#include "logic_script_tools.h"
#include "object_properties.h"
#include "node_canvas.h"   // CanvasView: the pan/zoom arithmetic
#include "save_files.h"

#include "vscript/collapse.h"
#include "vscript/find.h"
#include "vscript/io.h"
#include "vscript/link.h"
#include "vscript/program.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {

using namespace schizo::vs;

struct PinRef {
    int  node = 0;
    int  pin = -1;      // index into the node's shape
    bool input = false;
    bool valid() const { return node != 0 && pin >= 0; }
};

/// What a held left mouse button is doing on the canvas.
enum class Drag { None, Nodes, Band, MoveBox, ResizeBox };

struct PanelState {
    Registry     reg;
    LogicApiSlot slot;            // never pointed at an engine: the editor only needs shapes
    Script       script;
    std::string  path;
    bool         dirty = false;
    int          graph = 0;
    CanvasView   view;
    int          selected = 0;    // the node the side panel shows (the last one picked)
    std::vector<int> sel;         // every selected node
    int          sel_box = 0;     // the selected comment box
    Drag         drag = Drag::None;
    bool         drag_moved = false;
    bool         press_additive = false;
    int          press_node = 0;
    float        band_x = 0.0f, band_y = 0.0f;   // where a box selection started (canvas units)
    std::vector<int> band_base;   // what was selected before it
    std::vector<int> carry;       // nodes a moving comment box takes along

    // Debugging. Breakpoints are (graph index, node id); they belong to the
    // file and are handed to the logic host whenever they change.
    std::set<std::pair<int, int>> bps;
    uint32_t     debug_entity = 0;      // the object whose run is shown while the game plays
    int          want_center = 0;       // a node to bring to the middle of the canvas
    int          looks_at = -1;         // the graph `view` was set for: another one is shown from its top left corner
    // The running game as this script sees it, refreshed every frame.
    LogicDebugger* dbg = nullptr;       // set while an object is running this file
    bool         stopped_here = false;  // ... and that object is stopped at a breakpoint in it
    int          stopped_graph = -1, stopped_node = 0;
    std::string  key_of, key;           // `path` as the logic host spells it, cached
    PinRef       link_from;
    bool         palette_open = false;
    float        palette_x = 0.0f, palette_y = 0.0f;   // canvas position for the new node
    PinRef       palette_for;     // palette opened by dropping a wire: connect the new node to this
    char         search[64] = {};
    char         path_buf[260] = {};
    std::vector<CompileMessage> messages;
    bool         compiled_ok = false;
    std::vector<std::string> undo, redo;
    std::string  last_snapshot;
    std::string  status;
    int          uid = 0;         // names this script's tab for ImGui
    LogicToolsState tools;        // Find and Watch, under the graph
    bool         ask_collapse = false;      // "Collapse to a function" was chosen
    bool         collapse_macro = false;    // ... or "to a macro"
    std::string  show_def, show_name;       // a call or macro that was double-clicked: its graph is to be shown
    char         collapse_name[64] = {};
    std::string  collapse_why;    // why it did not work

    PanelState() {
        static int next_uid = 1;
        uid = next_uid++;
        register_standard_library(reg);
        register_engine_logic_nodes(reg, &slot);
        new_script();
    }
    void new_script() {
        script = Script{};
        script.name = "New Logic Script";
        Graph& g = script.add_graph(GraphKind::Event, "EventGraph");
        g.add("event.begin_play", 60.0f, 60.0f);
        g.add("event.tick", 60.0f, 220.0f);
        graph = 0;
        clear_selection();
        undo.clear();
        redo.clear();
        last_snapshot = to_text(script);
        dirty = false;
        recompile();
    }
    /// The file by the spelling the logic host uses for it.
    const std::string& file_key() {
        if (key_of != path || key.empty()) {
            key = logic_script_key(path);
            key_of = path;
        }
        return key;
    }
    void push_breakpoints() {
        LogicDebugger* d = logic_debugger();
        if (d && !path.empty()) d->set_breakpoints(path, std::vector<std::pair<int, int>>(bps.begin(), bps.end()));
    }
    bool is_selected(int id) const { return std::find(sel.begin(), sel.end(), id) != sel.end(); }
    void clear_selection() {
        sel.clear();
        selected = 0;
        sel_box = 0;
    }
    void select_only(int id) {
        sel.assign(1, id);
        selected = id;
        sel_box = 0;
    }
    void toggle(int id) {
        const auto it = std::find(sel.begin(), sel.end(), id);
        if (it != sel.end()) sel.erase(it);
        else sel.push_back(id);
        selected = sel.empty() ? 0 : sel.back();
        sel_box = 0;
    }
    Graph* cur() {
        if (script.graphs.empty()) return nullptr;
        graph = std::clamp(graph, 0, static_cast<int>(script.graphs.size()) - 1);
        return &script.graphs[static_cast<size_t>(graph)];
    }
    /// The script linked with its parent chain and its libraries: what is
    /// compiled, and what a node's pins are worked out against (a node may
    /// name a variable or a function that only the parent has). Its first
    /// graphs are the script's own, in the same order.
    Linked      linked;
    bool        link_ok = false;
    const Script& whole() const { return link_ok ? linked.script : script; }

    ScriptLoader loader() const {
        return [this](const std::string& named, Script& out) {
            const std::string at = resolve_logic_script(named, path);
            return !at.empty() && read_logic_script(at, out, nullptr);
        };
    }
    void recompile() {
        Program p;
        messages.clear();
        std::string why;
        const ScriptLoader load = loader();
        link_ok = link(reg, script, load, linked, &why);
        if (!link_ok) {
            compiled_ok = false;
            messages.push_back(CompileMessage{true, -1, 0, why});
            return;
        }
        compiled_ok = compile(reg, linked.script, p, messages);
    }
    /// Call after any edit: records an undo step and recompiles.
    void changed() {
        refresh_interface_pins(script, loader());
        const std::string now = to_text(script);
        if (now == last_snapshot) return;
        undo.push_back(last_snapshot);
        if (undo.size() > 200) undo.erase(undo.begin());
        redo.clear();
        last_snapshot = now;
        dirty = true;
        recompile();
    }
    void restore(const std::string& text) {
        Script s;
        if (from_text(text, s)) {
            script = std::move(s);
            last_snapshot = text;
            dirty = true;
            recompile();
        }
    }
    /// The selected nodes become a function or macro called `collapse_name`; false, with the reason in
    /// `collapse_why`, when that is not possible.
    bool collapse() {
        const auto count = [this] { return std::count_if(messages.begin(), messages.end(), [](const CompileMessage& m) { return m.error; }); };
        const auto      before = count();
        const Collapsed c = (collapse_macro ? collapse_to_macro : collapse_to_function)(reg, whole(), script, graph, sel, collapse_name);
        collapse_why = c.why;
        if (!c.why.empty()) return false;
        changed();
        if (count() > before) {
            for (const CompileMessage& m : messages) if (m.error) { collapse_why = m.text; break; }
            do_undo();
            redo.clear();
            return false;
        }
        select_only(c.call);
        return true;
    }
    void do_undo() {
        if (undo.empty()) return;
        redo.push_back(last_snapshot);
        const std::string t = undo.back();
        undo.pop_back();
        restore(t);
    }
    void do_redo() {
        if (redo.empty()) return;
        undo.push_back(last_snapshot);
        const std::string t = redo.back();
        redo.pop_back();
        restore(t);
    }
    /// `copy`: read from there instead, a copy of what was not saved.
    bool load(const std::string& p, const std::string& copy = {}) {
        std::ifstream f(copy.empty() ? p : copy, std::ios::binary);
        if (!f) return false;
        std::stringstream ss;
        ss << f.rdbuf();
        Script      s;
        std::string err;
        if (!from_text(ss.str(), s, &err)) {
            status = "could not read " + p + ": " + err;
            return false;
        }
        script = std::move(s);
        looks_at = -1;
        if (script.graphs.empty()) script.add_graph(GraphKind::Event, "EventGraph");
        path = p;
        refresh_interface_pins(script, loader());      // an interface may have changed since
        graph = 0;
        clear_selection();
        undo.clear();
        redo.clear();
        last_snapshot = to_text(script);
        dirty = !copy.empty();
        status = copy.empty() ? "opened " + p : "from a copy, not saved yet";
        std::snprintf(path_buf, sizeof path_buf, "%s", p.c_str());
        recompile();
        return true;
    }
    bool save() {
        if (path.empty()) {
            status = "give the script a file name first";
            return false;
        }
        std::error_code ec;
        const std::filesystem::path parent = std::filesystem::path(path).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent, ec);
        if (const std::string why = schizo::scene::write_file(path, to_text(script)); !why.empty()) {
            status = "not saved: " + why;
            return false;
        }
        dirty = false;
        status = "saved " + path;
        project_interfaces(true);      // this may be one, or not be one any more
        push_breakpoints();   // the file may have just got its name
        return true;
    }
    std::string tab_name() const {
        return path.empty() ? std::string("untitled") : std::filesystem::path(path).filename().string();
    }
    /// The tab the panel starts with, before anything was done in it.
    bool untouched() const { return path.empty() && !dirty && undo.empty(); }
};

/// Every script open in the panel, one tab each.
struct Docs {
    std::vector<std::unique_ptr<PanelState>> list;
    int  active = 0;
    int  select = -1;    // tab to bring forward on the next frame
    int  closing = -1;   // tab whose close waits for "save the changes?"
    std::vector<std::string> found;   // .lgraph files offered by Open
    char open_buf[260] = {};
};

Docs& docs() {
    static Docs d;
    if (d.list.empty()) d.list.push_back(std::make_unique<PanelState>());
    d.active = std::clamp(d.active, 0, static_cast<int>(d.list.size()) - 1);
    return d;
}

bool same_file(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ea, eb;
    const std::filesystem::path pa = std::filesystem::weakly_canonical(a, ea);
    const std::filesystem::path pb = std::filesystem::weakly_canonical(b, eb);
    return ea || eb ? a == b : pa == pb;
}

/// Bring `path` up in a tab: the one that already has it, or a new one. A
/// path with no file behind it becomes a new script that will be saved there.
PanelState& open_doc(const std::string& path) {
    Docs& d = docs();
    for (size_t i = 0; i < d.list.size(); ++i)
        if (same_file(d.list[i]->path, path)) {
            d.select = static_cast<int>(i);
            return *d.list[i];
        }
    int at = d.active;
    if (!d.list[static_cast<size_t>(at)]->untouched()) {
        d.list.push_back(std::make_unique<PanelState>());
        at = static_cast<int>(d.list.size()) - 1;
    }
    PanelState&     st = *d.list[static_cast<size_t>(at)];
    std::error_code ec;
    const bool      exists = std::filesystem::exists(path, ec);
    if (!st.load(path) && !exists) {
        st.new_script();
        st.path = path;
        st.script.name = std::filesystem::path(path).stem().string();
        st.last_snapshot = to_text(st.script);
        st.status = "new script: " + path;
        st.dirty = true;   // not on disk until it is saved
        std::snprintf(st.path_buf, sizeof st.path_buf, "%s", path.c_str());
    }
    // A file that is there but cannot be read stays untouched on disk: the tab
    // keeps no path, so Save cannot write an empty script over it.
    d.select = at;
    return st;
}

void close_doc(int index) {
    Docs& d = docs();
    if (index < 0 || index >= static_cast<int>(d.list.size())) return;
    d.list.erase(d.list.begin() + index);
    if (d.list.empty()) d.list.push_back(std::make_unique<PanelState>());
    if (d.active >= index && d.active > 0) --d.active;
    d.active = std::clamp(d.active, 0, static_cast<int>(d.list.size()) - 1);
    d.select = d.active;
}

/// The script whose enums and structs the type lists and the literal editors
/// offer: the one being drawn. Set at the top of each frame's draw.
const Script* g_types = nullptr;
const Registry* g_reg = nullptr;   // ... and its node kinds, for naming a parent's event

/// "Parent::event.begin_play" -> "parent's Begin Play"; "Parent::open" -> "parent's open"; anything else as it is.
std::string friendly_name(const std::string& name) {
    const std::string up = parent_name("");
    if (name.rfind(up, 0) != 0) return name;
    std::string rest = friendly_name(name.substr(up.size()));
    if (rest.rfind("parent's ", 0) != 0 && g_reg) {
        const size_t colon = rest.find(':');
        if (const NodeDef* d = g_reg->find(rest.substr(0, colon)))
            rest = d->title + (colon == std::string::npos ? std::string() : ": " + rest.substr(colon + 1));
    }
    return "parent's " + rest;
}

std::function<std::string(uint32_t)>& entity_namer() {
    static std::function<std::string(uint32_t)> f;
    return f;
}
std::string entity_label(uint32_t e) {
    const std::string n = entity_namer() ? entity_namer()(e) : std::string();
    return (n.empty() ? std::string("object") : n) + "  #" + std::to_string(e);
}

ImU32 type_color(Type t) {
    switch (t.kind) {
        case Kind::Exec: return IM_COL32(240, 240, 240, 255);
        case Kind::Bool: return IM_COL32(200, 60, 60, 255);
        case Kind::Int: return IM_COL32(60, 200, 170, 255);
        case Kind::Float: return IM_COL32(130, 220, 80, 255);
        case Kind::String: return IM_COL32(230, 80, 200, 255);
        case Kind::Vec2:
        case Kind::Vec3:
        case Kind::Vec4: return IM_COL32(240, 200, 60, 255);
        case Kind::Quat: return IM_COL32(150, 160, 250, 255);
        case Kind::Color: return IM_COL32(250, 140, 60, 255);
        case Kind::Transform: return IM_COL32(240, 130, 50, 255);
        case Kind::Entity: return IM_COL32(60, 150, 250, 255);
        case Kind::Enum: return IM_COL32(40, 150, 130, 255);
        case Kind::Struct: return IM_COL32(60, 90, 200, 255);
        default: return IM_COL32(150, 150, 150, 255);
    }
}

ImU32 title_color(const NodeDef& d) {
    if (d.builtin == Builtin::Event || d.builtin == Builtin::CustomEvent || d.builtin == Builtin::FnEntry)
        return IM_COL32(150, 40, 40, 255);
    if (d.pure) return IM_COL32(50, 110, 60, 255);
    if (d.category.rfind("Flow", 0) == 0) return IM_COL32(90, 90, 100, 255);
    return IM_COL32(40, 80, 140, 255);
}

std::string node_title(const NodeDef& d, const Node& n) {
    switch (d.builtin) {
        case Builtin::VarGet: return "Get " + n.name;
        case Builtin::VarSet: return "Set " + n.name;
        case Builtin::LocalGet: return "Get local " + n.name;
        case Builtin::LocalSet: return "Set local " + n.name;
        case Builtin::FnCall:
        case Builtin::MacroUse: return friendly_name(n.name);
        case Builtin::CustomEvent: return "Event " + n.name;
        case Builtin::CallEvent: return "Call " + friendly_name(n.name);
        case Builtin::Timeline: return n.name.empty() ? d.title : d.title + " (" + n.name + ")";
        case Builtin::SwitchEnum: {
            const EnumDef* e = g_types ? g_types->enum_of(n.targ) : nullptr;
            return e ? "Switch on " + e->name : d.title;
        }
        case Builtin::StructMake:
        case Builtin::StructBreak:
        case Builtin::StructSet: {
            const StructDef* sd = g_types ? g_types->struct_of(n.targ) : nullptr;
            if (!sd) return d.title;
            if (d.builtin == Builtin::StructMake) return "Make " + sd->name;
            if (d.builtin == Builtin::StructBreak) return "Break " + sd->name;
            return n.name.empty() ? "Set member of " + sd->name : "Set " + n.name + " in " + sd->name;
        }
        case Builtin::DispatchCall: return "Call " + n.name;
        case Builtin::DispatchBind: return n.name.empty() ? d.title : "Bind to " + n.name;
        case Builtin::DispatchUnbind: return n.name.empty() ? d.title : "Unbind from " + n.name;
        case Builtin::RemoteCall: return n.name.empty() ? d.title : "Call " + n.name + " of";
        case Builtin::SendEvent: return n.name.empty() ? d.title : "Send " + n.name;
        case Builtin::RemoteGet: return n.name.empty() ? d.title : "Get " + n.name + " of";
        case Builtin::RemoteSet: return n.name.empty() ? d.title : "Set " + n.name + " of";
        default: return d.named && !n.name.empty() ? d.title + ": " + n.name : d.title;
    }
}

bool contains_ci(const std::string& hay, const char* needle) {
    if (!needle[0]) return true;
    std::string h = hay, n = needle;
    for (char& c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return h.find(n) != std::string::npos;
}

const char* kTypeNames[] = {"bool", "int", "float", "string", "vec2", "vec3", "vec4", "quat", "color", "transform", "entity"};
const Type  kTypes[] = {kBool, kInt, kFloat, kString, kVec2, kVec3, kVec4, kQuat, kColor, kTransform, kEntity};

/// A combo to pick a type (scalar or array): the built-in types, then the
/// script's own enums and structs. Returns true when it changed.
/// `macro`: for a pin of a macro, which can also be one for flow, or of any type.
bool type_combo(const char* label, Type& t, bool macro = false) {
    std::vector<std::pair<std::string, Type>> all;
    if (macro) all = {{"flow", kExec}, {"any type", kAny}};
    for (int i = 0; i < IM_ARRAYSIZE(kTypes); ++i) all.emplace_back(kTypeNames[i], kTypes[i]);
    if (g_types) {
        for (size_t i = 0; i < g_types->enums.size(); ++i)
            all.emplace_back("enum " + g_types->enums[i].name, Type(Kind::Enum, false, static_cast<uint16_t>(i + 1)));
        for (size_t i = 0; i < g_types->structs.size(); ++i)
            all.emplace_back("struct " + g_types->structs[i].name, Type(Kind::Struct, false, static_cast<uint16_t>(i + 1)));
    }
    bool changed = false;
    int  cur = macro ? 4 : 2;
    for (int i = 0; i < static_cast<int>(all.size()); ++i)
        if (all[static_cast<size_t>(i)].second.kind == t.kind && all[static_cast<size_t>(i)].second.sub == t.sub) cur = i;
    ImGui::SetNextItemWidth(110.0f);
    if (ImGui::BeginCombo(label, all[static_cast<size_t>(cur)].first.c_str())) {
        for (int i = 0; i < static_cast<int>(all.size()); ++i)
            if (ImGui::Selectable(all[static_cast<size_t>(i)].first.c_str(), i == cur)) {
                const Type pick = all[static_cast<size_t>(i)].second;
                t = pick.is_exec() ? pick : Type(pick.kind, t.array, pick.sub, t.form);
                changed = true;
            }
        ImGui::EndCombo();
    }
    if (t.is_exec()) return changed;
    ImGui::SameLine();
    // One of it, or a collection of several.
    static const struct { const char* name; const char* tip; bool many; Form form; } kHow[] = {
        {"one", "One value", false, Form::List},
        {"array", "Several, in the order they were added", true, Form::List},
        {"set", "Several, each only once", true, Form::Set},
        {"map by text", "Each under a name: map[\"iron\"]", true, Form::MapString},
        {"map by number", "Each under a whole number", true, Form::MapInt},
        {"map by object", "Each under an object of the scene", true, Form::MapEntity},
    };
    int how = 0;
    for (int i = 0; i < IM_ARRAYSIZE(kHow); ++i) if (kHow[i].many == t.array && kHow[i].form == t.form) how = i;
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(96.0f);
    if (ImGui::BeginCombo("##how", kHow[how].name)) {
        for (int i = 0; i < IM_ARRAYSIZE(kHow); ++i) {
            if (ImGui::Selectable(kHow[i].name, i == how)) {
                t = Type(t.kind, kHow[i].many, t.sub, kHow[i].form);
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", kHow[i].tip);
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

/// Edit a literal in place. Returns true when it changed.
bool value_editor(const char* id, Type type, Value& v, float width) {
    if (v.type != type) v = Value::default_of(type);
    ImGui::PushID(id);
    ImGui::SetNextItemWidth(width);
    bool changed = false;
    if (type.array) {
        ImGui::TextDisabled("[%d]", static_cast<int>(v.items().size()));
    } else switch (type.kind) {
        case Kind::Bool: {
            bool b = v.as_bool();
            if (ImGui::Checkbox("##v", &b)) { v = Value::boolean(b); changed = true; }
            break;
        }
        case Kind::Int: {
            int i = static_cast<int>(v.as_int());
            if (ImGui::DragInt("##v", &i, 0.2f)) { v = Value::integer(i); changed = true; }
            break;
        }
        case Kind::Float: {
            float f = static_cast<float>(v.as_float());
            if (ImGui::DragFloat("##v", &f, 0.01f)) { v = Value::number(f); changed = true; }
            break;
        }
        case Kind::String: {
            char buf[256];
            std::snprintf(buf, sizeof buf, "%s", v.str().c_str());
            if (ImGui::InputText("##v", buf, sizeof buf)) { v = Value::string(buf); changed = true; }
            break;
        }
        case Kind::Vec2: changed = ImGui::DragFloat2("##v", v.u.v, 0.01f); break;
        case Kind::Vec3: changed = ImGui::DragFloat3("##v", v.u.v, 0.01f); break;
        case Kind::Vec4:
        case Kind::Quat: changed = ImGui::DragFloat4("##v", v.u.v, 0.01f); break;
        case Kind::Color: changed = ImGui::ColorEdit4("##v", v.u.v, ImGuiColorEditFlags_NoInputs); break;
        case Kind::Enum: {
            const EnumDef* e = g_types ? g_types->enum_of(type) : nullptr;
            if (!e || e->entries.empty()) {
                ImGui::TextDisabled("-");
                break;
            }
            const int64_t cur = v.as_int();
            const char*   shown = cur >= 0 && cur < static_cast<int64_t>(e->entries.size()) ? e->entries[static_cast<size_t>(cur)].c_str() : "?";
            if (ImGui::BeginCombo("##v", shown)) {
                for (size_t i = 0; i < e->entries.size(); ++i)
                    if (ImGui::Selectable(e->entries[i].c_str(), static_cast<int64_t>(i) == cur)) {
                        v = Value::enumeration(type.sub, static_cast<int64_t>(i));
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            break;
        }
        default: ImGui::TextDisabled("-"); break;
    }
    ImGui::PopID();
    return changed;
}

/// A default of any type: a value in one line, or a struct's members and a collection's entries
/// one below the other.
bool default_editor(const char* id, Type type, Value& v, float width, int depth = 0) {
    const StructDef* sd = !type.array && g_types ? g_types->struct_of(type) : nullptr;
    if (!type.array && !sd) return value_editor(id, type, v, width);
    if (v.type != type) v = Value::default_of(type);
    if (depth > 6) return false;
    v = clone(v);               // (a copy of a value shares what is inside it)
    bool changed = false;
    ImGui::PushID(id);
    const std::string head = sd ? sd->name : std::to_string(v.items().size()) + (v.items().size() == 1 ? " entry" : " entries");
    if (ImGui::TreeNodeEx("##parts", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", head.c_str())) {
        if (sd) {
            // What was not filled in shows, and is, what the definition gives it.
            auto& fields = v.fields();
            for (size_t i = 0; i < sd->fields.size(); ++i) {
                const Param& f = sd->fields[i];
                Value now = i < fields.size() && fields[i].type == f.type ? fields[i] : f.def;
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(f.name.c_str());
                ImGui::SameLine(90.0f + ImGui::GetTreeNodeToLabelSpacing());
                if (default_editor(f.name.c_str(), f.type, now, width, depth + 1)) {
                    for (size_t k = fields.size(); k < sd->fields.size(); ++k) fields.push_back(sd->fields[k].def);
                    fields[i] = std::move(now);
                    changed = true;
                }
            }
        } else {
            static std::string s_key;       // the key that is being typed
            static ImGuiID     s_key_of = 0;
            Value gone, renamed;
            int   gone_at = -1;
            for (size_t i = 0; i < v.items().size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                if (type.is_map()) {
                    const std::string old = literal_text(v.keys()[i]);
                    char              kb[128];
                    const ImGuiID     me = ImGui::GetID("##key");
                    std::snprintf(kb, sizeof kb, "%s", s_key_of == me ? s_key.c_str() : old.c_str());
                    ImGui::SetNextItemWidth(80.0f);
                    if (ImGui::InputText("##key", kb, sizeof kb)) { s_key = kb; s_key_of = me; }
                    if (ImGui::IsItemDeactivated() && s_key_of == me) {
                        Value to;
                        if (s_key != old && parse_literal(type.key(), s_key, to) && v.find(to) < 0) { gone = v.keys()[i]; renamed = to; gone_at = static_cast<int>(i); }
                        s_key_of = 0;
                    }
                    ImGui::SameLine();
                }
                Value now = v.items()[i];
                if (default_editor("##item", type.element(), now, width, depth + 1)) {
                    if (type.is_set()) {
                        if (v.find(now) < 0) { v.take(v.items()[i]); v.put(now); changed = true; ImGui::PopID(); break; }
                    } else {
                        v.items()[i] = now;
                        changed = true;
                    }
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) { gone_at = static_cast<int>(i); if (type.is_map()) gone = v.keys()[i]; }
                ImGui::PopID();
            }
            if (gone_at >= 0) {
                const Value kept = v.items()[static_cast<size_t>(gone_at)];
                if (type.is_list()) v.items().erase(v.items().begin() + gone_at);
                else v.take(type.is_map() ? gone : kept);
                if (!renamed.type.is_none()) v.put(renamed, kept);
                changed = true;
            }
            if (type.element().kind == Kind::Entity || (type.is_map() && type.key().kind == Kind::Entity)) ImGui::TextDisabled("objects are put in while the game runs");
            else if (ImGui::SmallButton("+ entry")) {
                // A new key, or a thing that is not in the set yet.
                const Type of = type.is_map() ? type.key() : type.element();
                Value      fresh = Value::default_of(type.element()), key = Value::default_of(of);
                for (int n = 1; !type.is_list() && v.find(key) >= 0 && n < 10000; ++n) {
                    if (of.kind == Kind::String) key = Value::string("new" + std::to_string(n));
                    else if (of.kind == Kind::Int) key = Value::integer(n);
                    else if (of.kind == Kind::Float) key = Value::number(n);
                    else if (of.kind == Kind::Enum) key = Value::enumeration(of.sub, n);
                    else break;
                }
                if (type.is_list()) v.items().push_back(fresh), changed = true;
                else if (v.put(key, fresh)) changed = true;
            }
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
    return changed;
}

bool pins_compatible(const Pin& out, const Pin& in) {
    if (out.type.is_exec() != in.type.is_exec()) return false;
    if (out.type.is_exec()) return true;
    Type t;
    if (in.type.is_any() && !out.type.is_any()) return node_type_from(in.type, out.type, t);
    if (out.type.is_any() && !in.type.is_any()) return node_type_from(out.type, in.type, t);
    if (out.type.is_any()) return true;
    return can_convert(out.type, in.type);
}

/// Connect an output to an input, applying the pin rules: one wire into a
/// data input, one wire out of a flow output. Also settles a wildcard node's
/// type from the pin it is being wired to.
void connect(PanelState& st, Graph& g, PinRef a, PinRef b) {
    if (a.input == b.input || a.node == b.node) return;
    const PinRef out = a.input ? b : a, in = a.input ? a : b;
    Node* on = g.find(out.node);
    Node* in_n = g.find(in.node);
    Shape os, is;
    if (!on || !in_n || !shape_of(st.reg, st.whole(), g, *on, os) || !shape_of(st.reg, st.whole(), g, *in_n, is)) return;
    const Pin& op = os.pins[static_cast<size_t>(out.pin)];
    const Pin& ip = is.pins[static_cast<size_t>(in.pin)];
    if (!pins_compatible(op, ip)) {
        st.status = "cannot connect " + type_name(op.type) + " to " + type_name(ip.type);
        return;
    }
    if (op.type.is_exec()) {
        g.links.erase(std::remove_if(g.links.begin(), g.links.end(),
                                     [&](const Link& l) { return l.from == out.node && l.from_pin == op.name; }),
                      g.links.end());
    } else {
        g.unlink_input(in.node, ip.name);
        if (ip.type.is_any() && !op.type.is_any()) node_type_from(ip.type, op.type, in_n->targ);
        if (op.type.is_any() && !ip.type.is_any()) node_type_from(op.type, ip.type, on->targ);
    }
    g.link(out.node, op.name, in.node, ip.name);
    st.changed();
}

/// What the palette offers: registry nodes plus the script's own variables,
/// functions and custom events.
struct PaletteEntry {
    std::string label, category, def, name;
    Type        targ{};   // the type a new node of this entry starts with
    std::string iface{};  // the interface its pins are from
};

std::vector<PaletteEntry> palette_entries(PanelState& st, const Graph& g) {
    std::vector<PaletteEntry> out;
    const Script& all = st.whole();
    const std::string up = parent_name("");   // "Parent::"
    for (const Variable& v : all.variables) {
        out.push_back({"Get " + v.name, "Variables", "var.get", v.name});
        out.push_back({"Set " + v.name, "Variables", "var.set", v.name});
    }
    for (const Variable& v : g.locals) {
        out.push_back({"Get local " + v.name, "Variables", "local.get", v.name});
        out.push_back({"Set local " + v.name, "Variables", "local.set", v.name});
    }
    for (const Graph& f : all.graphs) {
        if (f.kind == GraphKind::Function) out.push_back({"Call " + friendly_name(f.name), "Functions", "fn.call", f.name});
        if (f.kind == GraphKind::Macro && f.name != g.name) out.push_back({friendly_name(f.name), "Macros", "macro.use", f.name});
    }
    // What the project's interfaces offer: to be called on any object that has it.
    for (const ProjectInterface& i : project_interfaces())
        for (const Promise& p : i.promises)
            out.push_back({(p.event ? "Send " : "Call ") + p.name + " of an object", "Interface " + i.name, p.event ? "event.send" : "fn.call_remote", p.name, {}, i.path});
    for (const Graph& eg : all.graphs)
        if (eg.kind == GraphKind::Event)
            for (const Node& n : eg.nodes)
                if (n.def == "event.custom" && !n.name.empty()) {
                    const bool parents = n.name.rfind(up, 0) == 0;
                    out.push_back({parents ? "Call " + friendly_name(n.name) : "Call event " + n.name, "Events", "event.call", n.name});
                }
    for (const Dispatcher& dp : all.dispatchers)
        if (!dp.name.empty()) out.push_back({"Call dispatcher " + dp.name, "Events", "dispatch.call", dp.name});
    for (size_t i = 0; i < st.script.enums.size(); ++i) {
        const Type et(Kind::Enum, false, static_cast<uint16_t>(i + 1));
        if (g.kind == GraphKind::Event || true) out.push_back({"Switch on " + st.script.enums[i].name, "Flow", "flow.switch_enum", "", et});
    }
    for (size_t i = 0; i < st.script.structs.size(); ++i) {
        const Type        ty(Kind::Struct, false, static_cast<uint16_t>(i + 1));
        const std::string& sn = st.script.structs[i].name;
        out.push_back({"Make " + sn, "Struct", "struct.make", "", ty});
        out.push_back({"Break " + sn, "Struct", "struct.break", "", ty});
        const std::string first = st.script.structs[i].fields.empty() ? std::string() : st.script.structs[i].fields[0].name;
        out.push_back({"Set member of " + sn, "Struct", "struct.set", first, ty});
    }
    for (const auto& d : st.reg.all()) {
        switch (d->builtin) {
            case Builtin::VarGet: case Builtin::VarSet: case Builtin::LocalGet: case Builtin::LocalSet:
            case Builtin::FnCall: case Builtin::MacroUse: case Builtin::CallEvent: case Builtin::DispatchCall:
            case Builtin::SwitchEnum: case Builtin::StructMake: case Builtin::StructBreak: case Builtin::StructSet:
                continue;   // offered per variable / function / dispatcher / type above
            case Builtin::FnEntry: case Builtin::FnReturn:
                // (A macro has one of each: offered when it was deleted.)
                if (g.kind == GraphKind::Macro) {
                    if (std::none_of(g.nodes.begin(), g.nodes.end(), [&](const Node& n) { return n.def == d->id; }))
                        out.push_back({d->builtin == Builtin::FnEntry ? "Inputs" : "Outputs", "Macros", d->id, ""});
                    continue;
                }
                if (g.kind != GraphKind::Function) continue;
                break;
            case Builtin::Event: case Builtin::CustomEvent:
                if (g.kind != GraphKind::Event) continue;
                break;
            default: break;
        }
        out.push_back({d->title, d->category, d->id, ""});
    }
    return out;
}

/// A list of named, typed values: a custom event's parameters, what a node
/// sends, what a call expects back, a dispatcher's parameters.
void edit_param_list(PanelState& st, std::vector<Param>& list, int id_base, const char* add_label, const char* prefix, bool defaults = false) {
    int rm = -1;
    for (int i = 0; i < static_cast<int>(list.size()); ++i) {
        Param& p = list[static_cast<size_t>(i)];
        ImGui::PushID(id_base + i);
        char pb[64];
        std::snprintf(pb, sizeof pb, "%s", p.name.c_str());
        ImGui::SetNextItemWidth(90.0f);
        if (ImGui::InputText("##n", pb, sizeof pb) && pb[0]) { p.name = pb; st.changed(); }
        ImGui::SameLine();
        if (type_combo("##t", p.type)) { p.def = Value::default_of(p.type); st.changed(); }
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) rm = i;
        if (defaults && default_editor("##default", p.type, p.def, 160.0f)) st.changed();
        ImGui::PopID();
    }
    if (rm >= 0) { list.erase(list.begin() + rm); st.changed(); }
    ImGui::PushID(id_base);
    if (ImGui::SmallButton(add_label)) {
        list.push_back(Param{prefix + std::to_string(list.size()), kFloat, Value::number(0.0)});
        st.changed();
    }
    ImGui::PopID();
}
void edit_params(PanelState& st, Node& node) { edit_param_list(st, node.params, 2000, "+ parameter", "p"); }

void draw_side_panel(PanelState& st) {
    ImGui::TextUnformatted("Graphs");
    for (int i = 0; i < static_cast<int>(st.script.graphs.size()); ++i) {
        Graph& g = st.script.graphs[static_cast<size_t>(i)];
        ImGui::PushID(i);
        const std::string label = (g.kind == GraphKind::Function ? "f  " : g.kind == GraphKind::Macro ? "m  " : "ev ") + g.name;
        if (ImGui::Selectable(label.c_str(), st.graph == i)) {
            st.graph = i;
            st.clear_selection();
        }
        ImGui::PopID();
    }
    if (ImGui::SmallButton("+ Function")) {
        int n = 1;
        std::string name;
        do name = "Function" + std::to_string(n++); while (st.script.find_graph(name));
        Graph& f = st.script.add_graph(GraphKind::Function, name);
        f.add("fn.entry", 60.0f, 80.0f);
        f.add("fn.return", 420.0f, 80.0f);
        st.graph = static_cast<int>(st.script.graphs.size()) - 1;
        st.changed();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("+ Macro")) {
        int n = 1;
        std::string name;
        do name = "Macro" + std::to_string(n++); while (st.script.find_graph(name));
        Graph& m = st.script.add_graph(GraphKind::Macro, name);
        m.inputs = {Param{"In", kExec, Value::default_of(kExec)}};
        m.outputs = {Param{"Then", kExec, Value::default_of(kExec)}};
        m.add("fn.entry", 60.0f, 80.0f);
        m.add("fn.return", 420.0f, 80.0f);
        st.graph = static_cast<int>(st.script.graphs.size()) - 1;
        st.changed();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Nodes under one name, put in wherever it is used. Unlike a function it can have\n"
                          "several flow pins in and out, and what is in it can wait.");
    ImGui::SameLine();
    if (ImGui::SmallButton("+ Event Graph")) {
        int n = 2;
        std::string name;
        do name = "EventGraph" + std::to_string(n++); while (st.script.find_graph(name));
        st.script.add_graph(GraphKind::Event, name);
        st.graph = static_cast<int>(st.script.graphs.size()) - 1;
        st.changed();
    }

    Graph* g = st.cur();
    if (g) {
        ImGui::SeparatorText(g->kind == GraphKind::Function ? "Function" : g->kind == GraphKind::Macro ? "Macro" : "Graph");
        char nb[96];
        std::snprintf(nb, sizeof nb, "%s", g->name.c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputText("##gname", nb, sizeof nb, ImGuiInputTextFlags_EnterReturnsTrue) && nb[0] &&
            !st.script.find_graph(nb)) {
            // Calls refer to a function by name: keep them pointing at it.
            for (Graph& og : st.script.graphs)
                for (Node& n : og.nodes)
                    if (n.def == (g->kind == GraphKind::Macro ? "macro.use" : "fn.call") && n.name == g->name) n.name = nb;
            g->name = nb;
            st.changed();
        }
        if (g->kind != GraphKind::Event) {
            const bool macro = g->kind == GraphKind::Macro;
            if (!macro && ImGui::Checkbox("Pure (no flow pins)", &g->pure)) st.changed();
            auto params = [&](const char* title, std::vector<Param>& ps, const char* prefix, bool input) {
                ImGui::TextUnformatted(title);
                int remove = -1;
                for (int i = 0; i < static_cast<int>(ps.size()); ++i) {
                    Param& p = ps[static_cast<size_t>(i)];
                    ImGui::PushID(title);
                    ImGui::PushID(i);
                    char pb[64];
                    std::snprintf(pb, sizeof pb, "%s", p.name.c_str());
                    ImGui::SetNextItemWidth(90.0f);
                    // Its pins go by that name: the wires on them move along.
                    if (ImGui::InputText("##n", pb, sizeof pb) && rename_param(st.reg, st.script, st.graph, input, p.name, pb)) st.changed();
                    ImGui::SameLine();
                    if (type_combo("##t", p.type, macro)) { p.def = Value::default_of(p.type); st.changed(); }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("x")) remove = i;
                    ImGui::PopID();
                    ImGui::PopID();
                }
                if (remove >= 0) { ps.erase(ps.begin() + remove); st.changed(); }
                ImGui::PushID(title);
                if (ImGui::SmallButton("+ add")) {
                    std::string name;
                    for (size_t k = ps.size();; ++k) {
                        name = prefix + std::to_string(k);
                        if (std::none_of(ps.begin(), ps.end(), [&](const Param& q) { return q.name == name; })) break;
                    }
                    ps.push_back(Param{name, kFloat, Value::number(0.0)});
                    st.changed();
                }
                ImGui::PopID();
            };
            params("Inputs", g->inputs, "in", true);
            params("Outputs", g->outputs, "out", false);

            // Its own variables: there while it runs, and seen by no other graph.
            ImGui::TextUnformatted("Local variables");
            int gone = -1;
            for (int i = 0; i < static_cast<int>(g->locals.size()); ++i) {
                Variable& v = g->locals[static_cast<size_t>(i)];
                ImGui::PushID(6000 + i);
                char vb[64];
                std::snprintf(vb, sizeof vb, "%s", v.name.c_str());
                ImGui::SetNextItemWidth(90.0f);
                if (ImGui::InputText("##n", vb, sizeof vb) && vb[0] && !g->find_local(vb)) {
                    for (Node& n : g->nodes) if ((n.def == "local.get" || n.def == "local.set") && n.name == v.name) n.name = vb;
                    v.name = vb;
                    st.changed();
                }
                ImGui::SameLine();
                if (type_combo("##t", v.type)) { v.def = Value::default_of(v.type); st.changed(); }
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) gone = i;
                if (default_editor("def", v.type, v.def, 160.0f)) st.changed();
                ImGui::PopID();
            }
            if (gone >= 0) { g->locals.erase(g->locals.begin() + gone); st.changed(); }
            if (ImGui::SmallButton("+ local variable")) {
                int         n = 1;
                std::string name;
                do name = "Local" + std::to_string(n++); while (g->find_local(name));
                Variable v;
                v.name = name;
                v.type = kFloat;
                v.def  = Value::number(0.0);
                g->locals.push_back(std::move(v));
                st.changed();
            }
            if (ImGui::SmallButton("Find uses")) st.tools.find_uses_of(macro ? NameOf::Macro : NameOf::Function, g->name);
        }
        if (st.script.graphs.size() > 1 && ImGui::SmallButton("Delete this graph")) {
            st.script.graphs.erase(st.script.graphs.begin() + st.graph);
            st.graph = 0;
            st.clear_selection();
            st.changed();
            return;
        }
    }

    ImGui::SeparatorText("Parent and libraries");
    {
        // The parent: this script has everything it has, and replaces what it
        // defines again. A library: its functions can be called from here.
        static char pbuf[260];
        static int  pbuf_for = 0;
        if (pbuf_for != st.uid || !ImGui::IsAnyItemActive()) {
            std::snprintf(pbuf, sizeof pbuf, "%s", st.script.parent.c_str());
            pbuf_for = st.uid;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##parent", "parent script (a .lgraph path)", pbuf, sizeof pbuf)) st.script.parent = pbuf;
        if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SCRIPT_ASSET")) {
                const char* sp = static_cast<const char*>(pl->Data);
                if (sp && sp[0]) {
                    st.script.parent = sp;
                    st.changed();
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (!st.script.parent.empty()) {
            const std::string at = resolve_logic_script(st.script.parent, st.path);
            if (at.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "not found");
            else if (ImGui::SmallButton("Open parent")) open_doc(at);
        }
        int rm = -1;
        for (int i = 0; i < static_cast<int>(st.script.imports.size()); ++i) {
            ImGui::PushID(8000 + i);
            char lb[260];
            std::snprintf(lb, sizeof lb, "%s", st.script.imports[static_cast<size_t>(i)].c_str());
            ImGui::SetNextItemWidth(190.0f);
            if (ImGui::InputTextWithHint("##lib", "library (a .lgraph path)", lb, sizeof lb)) st.script.imports[static_cast<size_t>(i)] = lb;
            if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) rm = i;
            ImGui::PopID();
        }
        if (rm >= 0) {
            st.script.imports.erase(st.script.imports.begin() + rm);
            st.changed();
        }
        if (ImGui::SmallButton("+ Library")) {
            st.script.imports.emplace_back();
            st.changed();
        }
    }

    ImGui::SeparatorText("Interfaces");
    {
        const InterfaceWish w = draw_interfaces(st.script, st.whole(), st.path, [&](const std::string& fn) {
            const auto& all = st.whole().graphs;
            for (size_t i = 0; st.link_ok && i < all.size(); ++i)
                if (all[i].kind == GraphKind::Function && all[i].name == fn) {
                    const std::string& from = st.linked.origins[i].file;
                    return std::find(st.script.interfaces.begin(), st.script.interfaces.end(), from) != st.script.interfaces.end();
                }
            return false;
        });
        if (w.show_graph >= 0) {
            st.graph = w.show_graph;
            st.clear_selection();
        }
        if (w.changed) {
            st.changed();
            g = st.cur();
        }
        if (!w.open.empty()) open_doc(w.open);
    }

    ImGui::SeparatorText("Variables");
    // What the parent declares is here to be seen, and is changed in the parent.
    for (const Variable& iv : st.whole().variables) {
        if (st.script.find_variable(iv.name)) continue;
        ImGui::TextDisabled("%s : %s  (parent's)", iv.name.c_str(), type_name(iv.type).c_str());
        if (st.dbg) {
            std::string live;
            if (st.dbg->variable_text(st.debug_entity, iv.name, live)) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), "= %s", live.c_str());
            }
        }
    }
    int remove = -1;
    for (int i = 0; i < static_cast<int>(st.script.variables.size()); ++i) {
        Variable& v = st.script.variables[static_cast<size_t>(i)];
        ImGui::PushID(1000 + i);
        char vb[64];
        std::snprintf(vb, sizeof vb, "%s", v.name.c_str());
        ImGui::SetNextItemWidth(100.0f);
        if (ImGui::InputText("##n", vb, sizeof vb, ImGuiInputTextFlags_EnterReturnsTrue) && vb[0] &&
            !st.script.find_variable(vb)) {
            for (Graph& og : st.script.graphs)
                for (Node& n : og.nodes)
                    if ((n.def == "var.get" || n.def == "var.set") && n.name == v.name) n.name = vb;
            v.name = vb;
            st.changed();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("uses")) st.tools.find_uses_of(NameOf::Variable, v.name);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Every node that reads or sets it");
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = i;
        if (type_combo("##t", v.type)) { v.def = Value::default_of(v.type); st.changed(); }
        if (default_editor("def", v.type, v.def, 160.0f)) st.changed();
        if (st.dbg) {
            std::string live;
            if (st.dbg->variable_text(st.debug_entity, v.name, live)) ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), "now: %s", live.c_str());
        }
        if (ImGui::Checkbox("show in Inspector", &v.exposed)) st.changed();
        ImGui::Separator();
        ImGui::PopID();
    }
    if (remove >= 0) {
        st.script.variables.erase(st.script.variables.begin() + remove);
        st.changed();
    }
    if (ImGui::SmallButton("+ Variable")) {
        int n = 1;
        std::string name;
        do name = "Var" + std::to_string(n++); while (st.script.find_variable(name));
        st.script.add_variable(name, kFloat);
        st.changed();
    }

    ImGui::SeparatorText("Types");
    {
        // Enums and structs are told apart by their place in the list, so only
        // the last one can be removed, and only when nothing is of that type.
        auto used = [&](Type ty) {
            auto is = [&](Type x) { return x.kind == ty.kind && x.sub == ty.sub; };
            for (const Variable& v : st.script.variables) if (is(v.type)) return true;
            for (const StructDef& sd : st.script.structs) for (const Param& p : sd.fields) if (is(p.type)) return true;
            for (const Dispatcher& dp : st.script.dispatchers) for (const Param& p : dp.params) if (is(p.type)) return true;
            for (const Graph& og : st.script.graphs) {
                for (const Param& p : og.inputs) if (is(p.type)) return true;
                for (const Param& p : og.outputs) if (is(p.type)) return true;
                for (const Variable& v : og.locals) if (is(v.type)) return true;
                for (const Node& n : og.nodes) {
                    if (is(n.targ)) return true;
                    for (const Param& p : n.params) if (is(p.type)) return true;
                    for (const Param& p : n.results) if (is(p.type)) return true;
                }
            }
            return false;
        };
        for (int i = 0; i < static_cast<int>(st.script.enums.size()); ++i) {
            EnumDef& e = st.script.enums[static_cast<size_t>(i)];
            ImGui::PushID(6000 + i);
            ImGui::TextDisabled("enum");
            ImGui::SameLine();
            char nb[64];
            std::snprintf(nb, sizeof nb, "%s", e.name.c_str());
            ImGui::SetNextItemWidth(120.0f);
            if (ImGui::InputText("##n", nb, sizeof nb) && nb[0]) e.name = nb;
            if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
            const bool last = i + 1 == static_cast<int>(st.script.enums.size());
            if (last) {
                ImGui::SameLine();
                const bool in_use = used(Type(Kind::Enum, false, static_cast<uint16_t>(i + 1)));
                ImGui::BeginDisabled(in_use);
                if (ImGui::SmallButton("x")) {
                    {
                        const size_t own = st.script.enums.size();
                        for_each_type(st.script, [&](Type& ty) { if (ty.kind == Kind::Enum && ty.sub > own) --ty.sub; });
                    }
                    st.script.enums.pop_back();
                    st.changed();
                    ImGui::EndDisabled();
                    ImGui::PopID();
                    break;
                }
                ImGui::EndDisabled();
                if (in_use && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("something is still of this type");
            }
            int rm = -1;
            for (int k = 0; k < static_cast<int>(e.entries.size()); ++k) {
                ImGui::PushID(k);
                char eb[64];
                std::snprintf(eb, sizeof eb, "%s", e.entries[static_cast<size_t>(k)].c_str());
                ImGui::SetNextItemWidth(140.0f);
                // A choice's name is also the name of a Switch output, so it
                // cannot be empty or repeat another one.
                if (ImGui::InputText("##e", eb, sizeof eb, ImGuiInputTextFlags_EnterReturnsTrue) && eb[0] &&
                    std::find(e.entries.begin(), e.entries.end(), std::string(eb)) == e.entries.end()) {
                    const std::string old = e.entries[static_cast<size_t>(k)];
                    const Type        et(Kind::Enum, false, static_cast<uint16_t>(i + 1));
                    for (Graph& og : st.script.graphs) {
                        std::vector<int> switches;
                        for (const Node& n : og.nodes)
                            if (n.def == "flow.switch_enum" && n.targ == et) switches.push_back(n.id);
                        for (Link& l : og.links)
                            if (l.from_pin == old && std::find(switches.begin(), switches.end(), l.from) != switches.end()) l.from_pin = eb;
                    }
                    e.entries[static_cast<size_t>(k)] = eb;
                    st.changed();
                }
                if (k + 1 == static_cast<int>(e.entries.size())) {   // choices are numbered: only the last can go
                    ImGui::SameLine();
                    if (ImGui::SmallButton("x")) rm = k;
                }
                ImGui::PopID();
            }
            if (rm >= 0) { e.entries.erase(e.entries.begin() + rm); st.changed(); }
            if (ImGui::SmallButton("+ choice")) {
                int n = static_cast<int>(e.entries.size());
                std::string name;
                do name = "Choice" + std::to_string(n++); while (std::find(e.entries.begin(), e.entries.end(), name) != e.entries.end());
                e.entries.push_back(name);
                st.changed();
            }
            ImGui::Separator();
            ImGui::PopID();
        }
        for (int i = 0; i < static_cast<int>(st.script.structs.size()); ++i) {
            StructDef& sd = st.script.structs[static_cast<size_t>(i)];
            ImGui::PushID(7000 + i);
            ImGui::TextDisabled("struct");
            ImGui::SameLine();
            char nb[64];
            std::snprintf(nb, sizeof nb, "%s", sd.name.c_str());
            ImGui::SetNextItemWidth(120.0f);
            if (ImGui::InputText("##n", nb, sizeof nb) && nb[0]) sd.name = nb;
            if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
            const bool last = i + 1 == static_cast<int>(st.script.structs.size());
            if (last) {
                ImGui::SameLine();
                const bool in_use = used(Type(Kind::Struct, false, static_cast<uint16_t>(i + 1)));
                ImGui::BeginDisabled(in_use);
                if (ImGui::SmallButton("x")) {
                    {
                        const size_t own = st.script.structs.size();
                        for_each_type(st.script, [&](Type& ty) { if (ty.kind == Kind::Struct && ty.sub > own) --ty.sub; });
                    }
                    st.script.structs.pop_back();
                    st.changed();
                    ImGui::EndDisabled();
                    ImGui::PopID();
                    break;
                }
                ImGui::EndDisabled();
                if (in_use && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("something is still of this type");
            }
            const size_t members = sd.fields.size();
            const std::vector<Param> had = sd.fields;
            edit_param_list(st, sd.fields, 7100 + i * 40, "+ member", "member", true);
            if (sd.fields.size() < members) {        // one was taken out: out of every value of this struct as well
                size_t at = 0;
                while (at < sd.fields.size() && sd.fields[at].name == had[at].name) ++at;
                drop_member(st.script, Type(Kind::Struct, false, static_cast<uint16_t>(i + 1)), at);
                st.last_snapshot = to_text(st.script);      // (one step back takes both back)
                st.recompile();
            }
            ImGui::Separator();
            ImGui::PopID();
        }
        if (ImGui::SmallButton("+ Enum")) {
            EnumDef e;
            e.name = "Enum" + std::to_string(st.script.enums.size() + 1);
            e.entries = {"First", "Second"};
            // The parent's enums are numbered after this script's own.
            const size_t own = st.script.enums.size();
            for_each_type(st.script, [&](Type& ty) { if (ty.kind == Kind::Enum && ty.sub > own) ++ty.sub; });
            st.script.enums.push_back(std::move(e));
            st.changed();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Struct")) {
            StructDef sd;
            sd.name = "Struct" + std::to_string(st.script.structs.size() + 1);
            sd.fields = {Param{"member0", kFloat, Value::number(0.0)}};
            const size_t own = st.script.structs.size();
            for_each_type(st.script, [&](Type& ty) { if (ty.kind == Kind::Struct && ty.sub > own) ++ty.sub; });
            st.script.structs.push_back(std::move(sd));
            st.changed();
        }
    }

    ImGui::SeparatorText("Dispatchers");
    {
        int rm = -1;
        for (int i = 0; i < static_cast<int>(st.script.dispatchers.size()); ++i) {
            Dispatcher& dp = st.script.dispatchers[static_cast<size_t>(i)];
            ImGui::PushID(5000 + i);
            char db[64];
            std::snprintf(db, sizeof db, "%s", dp.name.c_str());
            ImGui::SetNextItemWidth(130.0f);
            if (ImGui::InputText("##n", db, sizeof db, ImGuiInputTextFlags_EnterReturnsTrue) && db[0] && !st.script.find_dispatcher(db)) {
                // The nodes of THIS script that name it follow the rename;
                // other scripts that bind to it by name have to be changed by hand.
                for (Graph& og : st.script.graphs)
                    for (Node& n : og.nodes)
                        if (n.def == "dispatch.call" && n.name == dp.name) n.name = db;
                dp.name = db;
                st.changed();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) rm = i;
            edit_param_list(st, dp.params, 5100 + i * 40, "+ parameter", "p");
            ImGui::Separator();
            ImGui::PopID();
        }
        if (rm >= 0) {
            st.script.dispatchers.erase(st.script.dispatchers.begin() + rm);
            st.changed();
        }
        if (ImGui::SmallButton("+ Dispatcher")) {
            int n = 1;
            std::string name;
            do name = "OnSomething" + std::to_string(n++); while (st.script.find_dispatcher(name));
            st.script.dispatchers.push_back(Dispatcher{name, {}});
            st.changed();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("An event this script announces. Other scripts bind one of their events to it;\nCall runs them all.");
    }

    if (CommentBox* box = g ? g->find_box(st.sel_box) : nullptr) {
        ImGui::SeparatorText("Comment box");
        char cb[512];
        std::snprintf(cb, sizeof cb, "%s", box->text.c_str());
        if (ImGui::InputTextMultiline("##boxtext", cb, sizeof cb, ImVec2(-1.0f, 60.0f))) box->text = cb;
        if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
        ImGui::ColorEdit3("colour", box->color, ImGuiColorEditFlags_NoInputs);
        if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
    }

    // Details of the selected node: the things that are not pins.
    Node* sel = g ? g->find(st.selected) : nullptr;
    if (sel) {
        const NodeDef* d = st.reg.find(sel->def);
        ImGui::SeparatorText(st.sel.size() > 1 ? "Selected nodes" : "Selected node");
        if (st.sel.size() > 1) ImGui::TextDisabled("%d selected; showing the last one", static_cast<int>(st.sel.size()));
        ImGui::TextUnformatted(d ? d->title.c_str() : sel->def.c_str());
        if (d && !d->tooltip.empty()) ImGui::TextWrapped("%s", d->tooltip.c_str());
        {
            char nb[256];
            std::snprintf(nb, sizeof nb, "%s", sel->comment.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputTextWithHint("##nodecomment", "a note shown above the node", nb, sizeof nb)) sel->comment = nb;
            if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
        }
        if (d && d->named) {
            char eb[64];
            std::snprintf(eb, sizeof eb, "%s", sel->name.c_str());
            if (ImGui::InputText(d->name_label.empty() ? "name" : d->name_label.c_str(), eb, sizeof eb)) sel->name = eb;
            if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
        }
        if (d && d->builtin == Builtin::CustomEvent) {
            char eb[64];
            std::snprintf(eb, sizeof eb, "%s", sel->name.c_str());
            if (ImGui::InputText("name", eb, sizeof eb, ImGuiInputTextFlags_EnterReturnsTrue) && eb[0]) {
                for (Graph& og : st.script.graphs)
                    for (Node& n : og.nodes)
                        if (n.def == "event.call" && n.name == sel->name) n.name = eb;
                sel->name = eb;
                st.changed();
            }
            edit_params(st, *sel);
        }
        if (d && d->builtin == Builtin::SendEvent) {
            char eb[64];
            std::snprintf(eb, sizeof eb, "%s", sel->name.c_str());
            if (sel->iface.empty() && ImGui::InputText("event", eb, sizeof eb)) sel->name = eb;
            if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
            bool taken = false;
            if (draw_interface_of_node(*sel, taken)) st.changed();
            if (!taken) {
                ImGui::TextDisabled("what it sends (same order as the event's parameters)");
                edit_params(st, *sel);
            }
            // Fill the list in from a custom event of this script with that name.
            for (const Graph& og : st.script.graphs)
                for (const Node& n : og.nodes)
                    if (n.def == "event.custom" && n.name == sel->name && !n.params.empty() && n.id != sel->id &&
                        sel->params.empty() && ImGui::SmallButton("use this script's parameters")) {
                        sel->params = n.params;
                        st.changed();
                    }
        }
        if (d && d->builtin == Builtin::StructSet) {
            if (const StructDef* sd = st.script.struct_of(sel->targ)) {
                ImGui::SetNextItemWidth(140.0f);
                if (ImGui::BeginCombo("member", sel->name.c_str())) {
                    for (const Param& f : sd->fields)
                        if (ImGui::Selectable(f.name.c_str(), f.name == sel->name) && f.name != sel->name) {
                            g->unlink_input(sel->id, sel->name);   // the old member's wire has nowhere to go
                            sel->name = f.name;
                            st.changed();
                        }
                    ImGui::EndCombo();
                }
            }
        }
        if (d && (sel->def == "entity.get_property" || sel->def == "entity.set_property")) {
            const Value* now = sel->find_default("Property");
            const std::string chosen = now ? now->str() : "Light.Intensity";
            static char filter[64] = {};
            ImGui::SetNextItemWidth(-60.0f);
            if (ImGui::BeginCombo("property", chosen.c_str(), ImGuiComboFlags_HeightLarge)) {
                if (ImGui::IsWindowAppearing()) { filter[0] = 0; ImGui::SetKeyboardFocusHere(); }
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputTextWithHint("##find", "find", filter, sizeof filter);
                const auto lower = [](std::string s) {
                    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    return s;
                };
                const std::string wanted = lower(filter);
                for (const ObjectProperty& p : object_properties()) {
                    if (!wanted.empty() && lower(p.name).find(wanted) == std::string::npos) continue;
                    if (!ImGui::Selectable(p.name.c_str(), p.name == chosen)) continue;
                    sel->set_default("Property", Value::string(p.name));
                    const Type is = p.kind == PropertyKind::YesNo ? kBool : p.kind == PropertyKind::Vector ? kVec3 :
                                    p.kind == PropertyKind::Color ? kColor : p.kind == PropertyKind::Text ? kString : kFloat;
                    if (!(sel->targ == is)) { sel->targ = is; if (sel->def == "entity.set_property") sel->set_default("Value", Value::default_of(is)); }
                    st.changed();
                }
                ImGui::EndCombo();
            }
        }
        if (d && d->builtin == Builtin::RemoteCall) {
            char eb[64];
            std::snprintf(eb, sizeof eb, "%s", sel->name.c_str());
            if (sel->iface.empty() && ImGui::InputText("function", eb, sizeof eb)) sel->name = eb;
            if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
            bool taken = false;
            if (draw_interface_of_node(*sel, taken)) st.changed();
            if (!taken) {
                ImGui::TextDisabled("what it hands over");
                edit_params(st, *sel);
                ImGui::TextDisabled("what it expects back");
                edit_param_list(st, sel->results, 2400, "+ result", "r");
            }
        }
        if (d && d->builtin == Builtin::Timeline) {
            static const char* const kCurves[] = {"linear", "ease in", "ease out", "ease in out"};
            int cur = 0;
            for (int i = 0; i < IM_ARRAYSIZE(kCurves); ++i)
                if (sel->name == kCurves[i]) cur = i;
            ImGui::SetNextItemWidth(140.0f);
            if (ImGui::Combo("curve", &cur, kCurves, IM_ARRAYSIZE(kCurves))) {
                sel->name = cur == 0 ? "" : kCurves[cur];
                st.changed();
            }
        }
        if (d && (d->builtin == Builtin::RemoteGet || d->builtin == Builtin::RemoteSet)) {
            char eb[64];
            std::snprintf(eb, sizeof eb, "%s", sel->name.c_str());
            if (ImGui::InputText("variable", eb, sizeof eb)) sel->name = eb;
            if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
        }
        if (d && (d->builtin == Builtin::Sequence || d->builtin == Builtin::MultiGate || d->builtin == Builtin::Select ||
                  d->builtin == Builtin::MakeArray)) {
            int n = std::max(d->builtin == Builtin::MakeArray ? 1 : 2, sel->extra);
            if (ImGui::InputInt("pins", &n) && n >= 1 && n <= 32) { sel->extra = n; st.changed(); }
        }
        if (d && (d->builtin == Builtin::SwitchInt || d->builtin == Builtin::SwitchString)) {
            int rm = -1;
            for (int i = 0; i < static_cast<int>(sel->cases.size()); ++i) {
                ImGui::PushID(3000 + i);
                char cb[64];
                std::snprintf(cb, sizeof cb, "%s", sel->cases[static_cast<size_t>(i)].c_str());
                ImGui::SetNextItemWidth(120.0f);
                if (ImGui::InputText("##c", cb, sizeof cb) && cb[0]) { sel->cases[static_cast<size_t>(i)] = cb; st.changed(); }
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) rm = i;
                ImGui::PopID();
            }
            if (rm >= 0) { sel->cases.erase(sel->cases.begin() + rm); st.changed(); }
            if (ImGui::SmallButton("+ case")) {
                sel->cases.push_back(std::to_string(sel->cases.size()));
                st.changed();
            }
        }
        Shape sh;
        if (sel->targ.is_exec()) {
            // a knot on a flow wire: nothing to pick
        } else if ((shape_of(st.reg, st.whole(), *g, *sel, sh) && sh.has_wildcard()) || !sel->targ.is_none()) {
            Type t = sel->targ.is_none() ? kFloat : sel->targ;
            if (type_combo("type", t)) { sel->targ = t; st.changed(); }
        }
        for (const CompileMessage& m : st.messages)
            if (m.graph == st.graph && m.node == sel->id)
                ImGui::TextColored(m.error ? ImVec4(1, 0.4f, 0.4f, 1) : ImVec4(1, 0.8f, 0.3f, 1), "%s", m.text.c_str());
    }
}

struct NodeRect {
    int    id;
    ImVec2 a, b;   // screen corners
};

void draw_canvas(PanelState& st) {
    Graph* gp = st.cur();
    if (!gp) return;
    Graph& g = *gp;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2       size = ImGui::GetContentRegionAvail();
    size.x = std::max(size.x, 100.0f);
    size.y = std::max(size.y, 100.0f);
    ImGui::BeginChild("##canvas", size, false, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    if (st.looks_at != st.graph) {
        st.looks_at = st.graph;
        float left = 0.0f, top = 0.0f;
        bool  any = false;
        auto corner = [&](float x, float y) {
            left = any ? std::min(left, x) : x;
            top  = any ? std::min(top, y) : y;
            any  = true;
        };
        for (const Node& n : g.nodes) corner(n.x, n.y);
        for (const CommentBox& b : g.boxes) corner(b.x, b.y);
        st.view.pan_x = 40.0f - left;
        st.view.pan_y = 40.0f - top;
    }
    const float  z = st.view.zoom;
    dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(28, 28, 32, 255));
    const float grid = 32.0f * z;
    for (float x = std::fmod(st.view.pan_x * z, grid); x < size.x; x += grid)
        dl->AddLine(ImVec2(origin.x + x, origin.y), ImVec2(origin.x + x, origin.y + size.y), IM_COL32(40, 40, 46, 255));
    for (float y = std::fmod(st.view.pan_y * z, grid); y < size.y; y += grid)
        dl->AddLine(ImVec2(origin.x, origin.y + y), ImVec2(origin.x + size.x, origin.y + y), IM_COL32(40, 40, 46, 255));

    const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    if (hovered && io.MouseWheel != 0.0f)
        st.view.zoom_at(io.MousePos.x, io.MousePos.y, origin.x, origin.y, io.MouseWheel > 0 ? 1.1f : 1.0f / 1.1f, 0.3f, 2.0f);
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        st.view.pan_x += io.MouseDelta.x / z;
        st.view.pan_y += io.MouseDelta.y / z;
    }
    ImGui::SetWindowFontScale(z);

    const float row = ImGui::GetTextLineHeight() + 6.0f * z;
    const float pin_r = 5.0f * z;
    auto sx = [&](float world_x) { return st.view.to_screen_x(world_x, origin.x); };
    auto sy = [&](float world_y) { return st.view.to_screen_y(world_y, origin.y); };
    auto wx = [&](float screen_x) { return st.view.to_world_x(screen_x, origin.x); };
    auto wy = [&](float screen_y) { return st.view.to_world_y(screen_y, origin.y); };
    auto mouse_in = [&](ImVec2 a, ImVec2 b) {
        return io.MousePos.x >= a.x && io.MousePos.x <= b.x && io.MousePos.y >= a.y && io.MousePos.y <= b.y;
    };
    std::unordered_map<uint64_t, ImVec2> pin_pos;   // (node, pin) -> screen centre
    auto key = [](int node, int pin) { return (static_cast<uint64_t>(static_cast<uint32_t>(node)) << 32) | static_cast<uint32_t>(pin); };
    std::unordered_map<int, Shape> shapes;
    std::vector<NodeRect>          rects;
    PinRef hover_pin;
    int    hover_node = 0;
    bool   widget_active = false;
    std::set<int> ran;   // nodes that ran a moment ago on the watched object

    // ---- comment boxes, behind everything ----------------------------------
    // Only the title bar and the corner grip take the mouse: the body is
    // canvas, so a box selection can start inside a comment.
    int  hover_box = 0;
    bool hover_grip = false;
    for (const CommentBox& b : g.boxes) {
        const ImVec2 a(sx(b.x), sy(b.y)), c(a.x + b.w * z, a.y + b.h * z);
        const ImU32  fill = ImGui::ColorConvertFloat4ToU32(ImVec4(b.color[0], b.color[1], b.color[2], 0.16f));
        const ImU32  bar = ImGui::ColorConvertFloat4ToU32(ImVec4(b.color[0], b.color[1], b.color[2], 0.80f));
        dl->AddRectFilled(a, c, fill, 4.0f * z);
        dl->AddRectFilled(a, ImVec2(c.x, a.y + row), bar, 4.0f * z, ImDrawFlags_RoundCornersTop);
        dl->PushClipRect(a, ImVec2(c.x, a.y + row), true);
        dl->AddText(ImVec2(a.x + 8.0f * z, a.y + 3.0f * z), IM_COL32(255, 255, 255, 255), b.text.c_str());
        dl->PopClipRect();
        dl->AddRect(a, c, b.id == st.sel_box ? IM_COL32(255, 200, 60, 255) : bar, 4.0f * z, 0, b.id == st.sel_box ? 2.0f : 1.0f);
        const float gs = 14.0f * z;
        dl->AddTriangleFilled(ImVec2(c.x - gs, c.y), ImVec2(c.x, c.y - gs), c, bar);
        if (hovered && mouse_in(ImVec2(c.x - gs, c.y - gs), c)) {
            hover_box = b.id;
            hover_grip = true;
        } else if (hovered && mouse_in(a, ImVec2(c.x, a.y + row))) {
            hover_box = b.id;
            hover_grip = false;
        }
    }

    // ---- nodes -------------------------------------------------------------
    for (Node& n : g.nodes) {
        Shape sh;
        std::string why;
        const bool ok = shape_of(st.reg, st.whole(), g, n, sh, &why);
        const NodeDef* def = st.reg.find(n.def);
        const bool knot = ok && def && def->builtin == Builtin::Reroute;   // drawn as a knot on the wire
        std::string title = ok && def ? node_title(*def, n) : ("? " + n.def);
        if (def && g.kind == GraphKind::Macro && (def->builtin == Builtin::FnEntry || def->builtin == Builtin::FnReturn))
            title = def->builtin == Builtin::FnEntry ? "Inputs" : "Outputs";
        std::vector<int> ins, outs;
        if (ok)
            for (int i = 0; i < static_cast<int>(sh.pins.size()); ++i) (sh.pins[static_cast<size_t>(i)].input ? ins : outs).push_back(i);
        auto has_editor = [&](const Pin& p) {
            const bool linked = std::any_of(g.links.begin(), g.links.end(), [&](const Link& l) { return l.to == n.id && l.to_pin == p.name; });
            return !knot && !linked && !p.type.is_exec() && !p.type.is_any() && !p.type.array && p.type.kind != Kind::Entity &&
                   p.type.kind != Kind::Transform && p.type.kind != Kind::Struct;
        };
        // Width: title, or the widest input label + widest output label.
        float w = 26.0f * z, h = row;
        if (!knot) {
            float w_in = 0.0f, w_out = 0.0f;
            for (int i : ins) {
                const Pin& p = sh.pins[static_cast<size_t>(i)];
                float pw = ImGui::CalcTextSize(p.name.c_str()).x + 22.0f * z;
                if (has_editor(p))
                    pw += (p.type.kind == Kind::Bool ? 26.0f : p.type.kind == Kind::Vec3 ? 150.0f : p.type.kind == Kind::String || p.type.kind == Kind::Enum ? 100.0f : 64.0f) * z;
                w_in = std::max(w_in, pw);
            }
            for (int i : outs) w_out = std::max(w_out, ImGui::CalcTextSize(sh.pins[static_cast<size_t>(i)].name.c_str()).x + 22.0f * z);
            w = std::max(ImGui::CalcTextSize(title.c_str()).x + 20.0f * z, w_in + w_out + 12.0f * z);
            h = row * (1.0f + static_cast<float>(std::max(ins.size(), outs.size()))) + 6.0f * z;
        }
        const ImVec2 p0(sx(n.x), sy(n.y));
        const ImVec2 p1(p0.x + w, p0.y + h);
        rects.push_back(NodeRect{n.id, p0, p1});

        bool has_error = !ok;
        std::string err_text = why;
        for (const CompileMessage& m : st.messages)
            if (m.graph == st.graph && m.node == n.id && m.error) { has_error = true; err_text = m.text; }

        const bool  is_sel = st.is_selected(n.id);
        const ImU32 edge = has_error ? IM_COL32(255, 70, 70, 255) : is_sel ? IM_COL32(255, 200, 60, 255) : IM_COL32(20, 20, 20, 255);
        const float edge_w = has_error || is_sel ? 2.0f : 1.0f;
        if (knot) {
            dl->AddRectFilled(p0, p1, IM_COL32(62, 62, 70, 240), h * 0.5f);
            dl->AddRect(p0, p1, edge, h * 0.5f, 0, edge_w);
        } else {
            dl->AddRectFilled(p0, p1, IM_COL32(48, 48, 54, 240), 5.0f * z);
            dl->AddRectFilled(p0, ImVec2(p1.x, p0.y + row), def ? title_color(*def) : IM_COL32(120, 40, 40, 255), 5.0f * z, ImDrawFlags_RoundCornersTop);
            dl->AddText(ImVec2(p0.x + 8.0f * z, p0.y + 3.0f * z), IM_COL32(255, 255, 255, 255), title.c_str());
            dl->AddRect(p0, p1, edge, 5.0f * z, 0, edge_w);
        }
        if (!n.comment.empty()) {   // the node's own note, above it
            const ImVec2 ts = ImGui::CalcTextSize(n.comment.c_str());
            const ImVec2 c0(p0.x, p0.y - ts.y - 10.0f * z), c1(p0.x + ts.x + 12.0f * z, p0.y - 4.0f * z);
            dl->AddRectFilled(c0, c1, IM_COL32(74, 70, 40, 235), 4.0f * z);
            dl->AddText(ImVec2(c0.x + 6.0f * z, c0.y + 3.0f * z), IM_COL32(255, 240, 180, 255), n.comment.c_str());
        }
        // The running game: a glow on what just ran, a marker where it is stopped.
        if (st.dbg) {
            const double since = st.dbg->seconds_since_run(st.debug_entity, st.file_key(), st.graph, n.id);
            if (since >= 0.0 && since < 0.6) {
                ran.insert(n.id);
                const int alpha = static_cast<int>(255.0 * (1.0 - since / 0.6));
                dl->AddRect(ImVec2(p0.x - 3.0f, p0.y - 3.0f), ImVec2(p1.x + 3.0f, p1.y + 3.0f), IM_COL32(110, 215, 255, alpha),
                            (knot ? h * 0.5f : 5.0f * z) + 3.0f, 0, 3.0f);
            }
        }
        if (st.stopped_here && st.stopped_graph == st.graph && st.stopped_node == n.id) {
            dl->AddRect(ImVec2(p0.x - 4.0f, p0.y - 4.0f), ImVec2(p1.x + 4.0f, p1.y + 4.0f), IM_COL32(255, 150, 40, 255), 5.0f * z + 4.0f, 0, 4.0f);
            const float ay = p0.y + row * 0.5f, as = 9.0f * z;
            dl->AddTriangleFilled(ImVec2(p0.x - 8.0f - as * 1.6f, ay - as), ImVec2(p0.x - 8.0f, ay), ImVec2(p0.x - 8.0f - as * 1.6f, ay + as),
                                  IM_COL32(255, 150, 40, 255));
        }
        if (st.bps.count({st.graph, n.id})) {
            const ImVec2 c(p0.x + 1.0f, p0.y + 1.0f);
            dl->AddCircleFilled(c, 7.0f * z, IM_COL32(225, 45, 45, 255));
            dl->AddCircle(c, 7.0f * z, IM_COL32(20, 20, 20, 255), 0, 1.5f);
        }
        const bool over_node = hovered && mouse_in(p0, p1);
        if (over_node) hover_node = n.id;
        if (over_node && has_error && !err_text.empty()) ImGui::SetTooltip("%s", err_text.c_str());

        auto draw_pin = [&](int idx, bool input, int slot) {
            const Pin& p = sh.pins[static_cast<size_t>(idx)];
            const float cy = knot ? p0.y + h * 0.5f : p0.y + row * (1.5f + static_cast<float>(slot));
            const ImVec2 c(input ? p0.x : p1.x, cy);
            pin_pos[key(n.id, idx)] = c;
            const ImU32 col = type_color(p.type);
            if (p.type.is_exec()) dl->AddTriangleFilled(ImVec2(c.x - pin_r, c.y - pin_r), ImVec2(c.x + pin_r, c.y), ImVec2(c.x - pin_r, c.y + pin_r), col);
            else if (p.type.array) dl->AddRectFilled(ImVec2(c.x - pin_r, c.y - pin_r), ImVec2(c.x + pin_r, c.y + pin_r), col);
            else dl->AddCircleFilled(c, pin_r, col);
            const float dx = io.MousePos.x - c.x, dy = io.MousePos.y - c.y;
            if (hovered && dx * dx + dy * dy <= (pin_r * 2.2f) * (pin_r * 2.2f)) hover_pin = PinRef{n.id, idx, input};
            if (knot) return;
            const ImVec2 ts = ImGui::CalcTextSize(p.name.c_str());
            if (input) {
                dl->AddText(ImVec2(c.x + 10.0f * z, cy - ts.y * 0.5f), IM_COL32(220, 220, 220, 255), p.name.c_str());
                if (has_editor(p)) {
                    Value v = p.def;
                    // The editor's frame is sized to the row, whatever the theme's padding is.
                    const float pad_y = 2.0f * z;
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * z, pad_y));
                    ImGui::SetCursorScreenPos(ImVec2(c.x + 14.0f * z + ts.x, cy - ImGui::GetTextLineHeight() * 0.5f - pad_y));
                    const float ww = (p.type.kind == Kind::Vec3 ? 140.0f : p.type.kind == Kind::String || p.type.kind == Kind::Enum ? 92.0f : 56.0f) * z;
                    const std::string wid = std::to_string(n.id) + ":" + p.name;
                    if (value_editor(wid.c_str(), p.type, v, ww)) n.set_default(p.name, v);
                    if (ImGui::IsItemActive()) widget_active = true;
                    if (ImGui::IsItemDeactivatedAfterEdit()) st.changed();
                    ImGui::PopStyleVar();
                }
            } else {
                dl->AddText(ImVec2(c.x - 10.0f * z - ts.x, cy - ts.y * 0.5f), IM_COL32(220, 220, 220, 255), p.name.c_str());
            }
        };
        for (size_t i = 0; i < ins.size(); ++i) draw_pin(ins[i], true, static_cast<int>(i));
        for (size_t i = 0; i < outs.size(); ++i) draw_pin(outs[i], false, static_cast<int>(i));
        if (ok) shapes.emplace(n.id, std::move(sh));
    }

    // ---- wires -------------------------------------------------------------
    auto wire = [&](ImVec2 a, ImVec2 b, ImU32 col, float thick) {
        const float d = std::max(40.0f * z, std::fabs(b.x - a.x) * 0.5f);
        dl->AddBezierCubic(a, ImVec2(a.x + d, a.y), ImVec2(b.x - d, b.y), b, col, thick);
    };
    // How near the mouse is to a wire: the curve is walked in short pieces.
    auto near_wire = [&](ImVec2 a, ImVec2 b) {
        const float  d = std::max(40.0f * z, std::fabs(b.x - a.x) * 0.5f);
        const ImVec2 c1(a.x + d, a.y), c2(b.x - d, b.y);
        ImVec2       prev = a;
        for (int s = 1; s <= 24; ++s) {
            const float  t = static_cast<float>(s) / 24.0f, u = 1.0f - t;
            const float  k0 = u * u * u, k1 = 3.0f * u * u * t, k2 = 3.0f * u * t * t, k3 = t * t * t;
            const ImVec2 q(k0 * a.x + k1 * c1.x + k2 * c2.x + k3 * b.x, k0 * a.y + k1 * c1.y + k2 * c2.y + k3 * b.y);
            const float  ex = q.x - prev.x, ey = q.y - prev.y, len2 = ex * ex + ey * ey;
            float        f = len2 > 0.0f ? ((io.MousePos.x - prev.x) * ex + (io.MousePos.y - prev.y) * ey) / len2 : 0.0f;
            f = std::clamp(f, 0.0f, 1.0f);
            const float  mx = io.MousePos.x - (prev.x + ex * f), my = io.MousePos.y - (prev.y + ey * f);
            if (mx * mx + my * my <= 36.0f) return true;
            prev = q;
        }
        return false;
    };
    int hover_wire = -1;
    for (size_t li = 0; li < g.links.size(); ++li) {
        const Link& l = g.links[li];
        const auto fs = shapes.find(l.from), ts = shapes.find(l.to);
        if (fs == shapes.end() || ts == shapes.end()) continue;
        const int fp = fs->second.find(l.from_pin, false), tp = ts->second.find(l.to_pin, true);
        if (fp < 0 || tp < 0) continue;
        const Type   t = fs->second.pins[static_cast<size_t>(fp)].type;
        const ImVec2 a = pin_pos[key(l.from, fp)], b = pin_pos[key(l.to, tp)];
        const bool   hot = hovered && !hover_pin.valid() && !hover_node && hover_wire < 0 && st.drag == Drag::None &&
                           !st.link_from.valid() && near_wire(a, b);
        if (hot) hover_wire = static_cast<int>(li);
        // A flow wire whose two ends both just ran is the path the run took.
        const bool taken = t.is_exec() && ran.count(l.from) && ran.count(l.to);
        wire(a, b, taken ? IM_COL32(110, 215, 255, 255) : type_color(t), (t.is_exec() ? 3.0f : 2.0f) * z + (hot ? 2.0f : 0.0f) + (taken ? 1.5f : 0.0f));
    }
    if (hover_wire >= 0) ImGui::SetTooltip("double-click: add a knot   Alt-click: cut");

    // What is on a pin, while the game runs: an output's own value, an input's
    // source. A pure node keeps nothing (it is computed where it is used).
    if (st.dbg && hover_pin.valid() && !st.link_from.valid()) {
        int         src_node = hover_pin.node, src_pin = hover_pin.pin;
        const auto  hs = shapes.find(hover_pin.node);
        std::string label = hs != shapes.end() ? hs->second.pins[static_cast<size_t>(hover_pin.pin)].name : std::string();
        bool        have = hs != shapes.end() && !hs->second.pins[static_cast<size_t>(hover_pin.pin)].type.is_exec();
        if (have && hover_pin.input) {
            have = false;
            for (const Link& l : g.links)
                if (l.to == hover_pin.node && l.to_pin == label) {
                    const auto ss = shapes.find(l.from);
                    const int  sp = ss != shapes.end() ? ss->second.find(l.from_pin, false) : -1;
                    if (sp >= 0) { src_node = l.from; src_pin = sp; have = true; }
                }
        }
        if (have) {
            const Shape& ss = shapes[src_node];
            int          slot = 0;
            for (int i = 0; i < src_pin; ++i)
                if (!ss.pins[static_cast<size_t>(i)].input && !ss.pins[static_cast<size_t>(i)].type.is_exec()) ++slot;
            std::string text;
            if (st.dbg->output_text(st.debug_entity, st.file_key(), st.graph, src_node, slot, text)) ImGui::SetTooltip("%s = %s", label.c_str(), text.c_str());
            else if (ss.pure) ImGui::SetTooltip("%s: worked out each time it is used", label.c_str());
        }
    }
    if (st.want_center) {
        for (const NodeRect& r : rects)
            if (r.id == st.want_center) {
                st.view.pan_x += (origin.x + size.x * 0.5f - (r.a.x + r.b.x) * 0.5f) / z;
                st.view.pan_y += (origin.y + size.y * 0.5f - (r.a.y + r.b.y) * 0.5f) / z;
            }
        st.want_center = 0;
    }

    // ---- what the keys and menus do ----------------------------------------
    auto world_rect = [&](const NodeRect& r, float& x0, float& y0, float& x1, float& y1, bool& any) {
        const float ax = wx(r.a.x), ay = wy(r.a.y), bx = wx(r.b.x), by = wy(r.b.y);
        if (!any) { x0 = ax; y0 = ay; x1 = bx; y1 = by; any = true; return; }
        x0 = std::min(x0, ax); y0 = std::min(y0, ay); x1 = std::max(x1, bx); y1 = std::max(y1, by);
    };
    auto do_delete = [&]() {
        bool any = false;
        for (int id : st.sel) { g.remove(id); any = true; }
        if (st.sel_box) {
            g.boxes.erase(std::remove_if(g.boxes.begin(), g.boxes.end(), [&](const CommentBox& b) { return b.id == st.sel_box; }), g.boxes.end());
            any = true;
        }
        st.clear_selection();
        if (any) st.changed();
    };
    auto toggle_breakpoints = [&]() {
        // A stop happens where a node with flow pins starts to run; a pure
        // node has no such moment.
        bool any = false;
        for (int id : st.sel) {
            const auto s = shapes.find(id);
            if (s == shapes.end() || s->second.pure) continue;
            const std::pair<int, int> k{st.graph, id};
            if (!st.bps.erase(k)) st.bps.insert(k);
            any = true;
        }
        if (any) st.push_breakpoints();
        else if (!st.sel.empty()) st.status = "a breakpoint needs a node with flow pins";
    };
    auto do_copy = [&]() {
        if (st.sel.empty()) return;
        ImGui::SetClipboardText(selection_text(g, st.sel).c_str());
        st.status = std::to_string(st.sel.size()) + (st.sel.size() == 1 ? " node copied" : " nodes copied");
    };
    auto do_paste_text = [&](const std::string& text, float x, float y) {
        const std::vector<int> made = paste_selection(g, text, x, y);
        if (made.empty()) return false;
        st.sel = made;
        st.selected = made.back();
        st.sel_box = 0;
        st.changed();
        return true;
    };
    auto do_paste = [&](float x, float y) {
        const char* clip = ImGui::GetClipboardText();
        if (!clip || !do_paste_text(clip, x, y)) st.status = "nothing to paste (copy some nodes first)";
    };
    auto do_duplicate = [&]() {
        if (st.sel.empty()) return;
        float minx = 0.0f, miny = 0.0f;
        bool  any = false;
        for (int id : st.sel)
            if (const Node* n = g.find(id)) {
                minx = any ? std::min(minx, n->x) : n->x;
                miny = any ? std::min(miny, n->y) : n->y;
                any = true;
            }
        if (any) do_paste_text(selection_text(g, st.sel), minx + 30.0f, miny + 30.0f);
    };
    auto add_comment = [&](float at_x, float at_y) {
        CommentBox b;
        b.id = g.next_id++;
        b.text = "Comment";
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        bool  any = false;
        for (const NodeRect& r : rects)
            if (st.is_selected(r.id)) world_rect(r, x0, y0, x1, y1, any);
        if (any) {   // wrap the selection, with room for the title
            const float bar = row / z;
            b.x = x0 - 24.0f;
            b.y = y0 - 24.0f - bar;
            b.w = (x1 - x0) + 48.0f;
            b.h = (y1 - y0) + 48.0f + bar;
        } else {
            b.x = at_x;
            b.y = at_y;
        }
        g.boxes.push_back(b);
        st.clear_selection();
        st.sel_box = b.id;
        st.changed();
    };
    auto frame = [&](bool only_selected) {
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        bool  any = false;
        for (const NodeRect& r : rects)
            if (!only_selected || st.is_selected(r.id)) world_rect(r, x0, y0, x1, y1, any);
        if (!only_selected)
            for (const CommentBox& b : g.boxes) world_rect(NodeRect{0, ImVec2(sx(b.x), sy(b.y)), ImVec2(sx(b.x + b.w), sy(b.y + b.h))}, x0, y0, x1, y1, any);
        if (!any) return;
        const float bw = std::max(1.0f, x1 - x0), bh = std::max(1.0f, y1 - y0);
        const float nz = std::clamp(std::min(size.x / (bw + 120.0f), size.y / (bh + 120.0f)), 0.3f, 1.0f);
        st.view.zoom = nz;
        st.view.pan_x = (size.x / nz - bw) * 0.5f - x0;
        st.view.pan_y = (size.y / nz - bh) * 0.5f - y0;
    };

    // ---- mouse -------------------------------------------------------------
    const bool additive = io.KeyShift || io.KeyCtrl;
    const bool lmb_click = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !widget_active && !ImGui::IsAnyItemActive();
    if (lmb_click) {
        if (hover_pin.valid()) {
            if (io.KeyAlt) {   // Alt-click a pin: cut its wires
                const Shape& sh = shapes[hover_pin.node];
                const std::string& pn = sh.pins[static_cast<size_t>(hover_pin.pin)].name;
                g.links.erase(std::remove_if(g.links.begin(), g.links.end(), [&](const Link& l) {
                                  return hover_pin.input ? (l.to == hover_pin.node && l.to_pin == pn) : (l.from == hover_pin.node && l.from_pin == pn);
                              }), g.links.end());
                st.changed();
            } else {
                st.link_from = hover_pin;
            }
        } else if (hover_node) {
            if (additive) st.toggle(hover_node);
            else if (!st.is_selected(hover_node)) st.select_only(hover_node);
            else { st.selected = hover_node; st.sel_box = 0; }   // keeps the group, for dragging it
            if (const Node* n = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) ? g.find(hover_node) : nullptr; n && (n->def == "fn.call" || n->def == "macro.use"))
                st.show_def = n->def, st.show_name = n->name;
            st.drag = Drag::Nodes;
            st.drag_moved = false;
            st.press_additive = additive;
            st.press_node = hover_node;
        } else if (hover_wire >= 0 && io.KeyAlt) {
            g.links.erase(g.links.begin() + hover_wire);
            st.changed();
        } else if (hover_wire >= 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            // A knot on the wire, to route it around something.
            const Link l = g.links[static_cast<size_t>(hover_wire)];
            const auto fs = shapes.find(l.from);
            const int  fp = fs != shapes.end() ? fs->second.find(l.from_pin, false) : -1;
            if (fp >= 0) {
                const Type t = fs->second.pins[static_cast<size_t>(fp)].type;
                Node& kn = g.add("flow.reroute", wx(io.MousePos.x) - 13.0f, wy(io.MousePos.y) - row / z * 0.5f);
                kn.targ = t;
                const int kid = kn.id;
                g.links.erase(g.links.begin() + hover_wire);
                g.link(l.from, l.from_pin, kid, "In");
                g.link(kid, "Out", l.to, l.to_pin);
                st.select_only(kid);
                st.changed();
            }
        } else if (hover_box) {
            st.clear_selection();
            st.sel_box = hover_box;
            st.drag = hover_grip ? Drag::ResizeBox : Drag::MoveBox;
            st.drag_moved = false;
            st.carry.clear();
            if (const CommentBox* b = g.find_box(hover_box))
                for (const Node& n : g.nodes)
                    if (n.x >= b->x && n.x <= b->x + b->w && n.y >= b->y && n.y <= b->y + b->h) st.carry.push_back(n.id);
        } else {
            if (!additive) st.clear_selection();
            st.sel_box = 0;
            st.drag = Drag::Band;
            st.band_x = wx(io.MousePos.x);
            st.band_y = wy(io.MousePos.y);
            st.band_base = st.sel;
        }
    }

    const bool  lmb_down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const float mdx = io.MouseDelta.x / z, mdy = io.MouseDelta.y / z;
    const bool  moved_now = mdx != 0.0f || mdy != 0.0f;
    switch (st.drag) {
        case Drag::None: break;
        case Drag::Nodes:
            if (lmb_down) {
                if (moved_now) {
                    st.drag_moved = true;
                    for (int id : st.sel)
                        if (Node* n = g.find(id)) { n->x += mdx; n->y += mdy; }
                }
            } else {
                // A plain click on one node of a group picks just that node.
                if (!st.drag_moved && !st.press_additive && st.sel.size() > 1) st.select_only(st.press_node);
                st.drag = Drag::None;
                if (st.drag_moved) st.changed();
            }
            break;
        case Drag::MoveBox:
        case Drag::ResizeBox:
            if (lmb_down) {
                CommentBox* b = g.find_box(st.sel_box);
                if (b && moved_now) {
                    st.drag_moved = true;
                    if (st.drag == Drag::MoveBox) {
                        b->x += mdx;
                        b->y += mdy;
                        for (int id : st.carry)
                            if (Node* n = g.find(id)) { n->x += mdx; n->y += mdy; }
                    } else {
                        b->w = std::max(120.0f, b->w + mdx);
                        b->h = std::max(60.0f, b->h + mdy);
                    }
                }
            } else {
                st.drag = Drag::None;
                if (st.drag_moved) st.changed();
            }
            break;
        case Drag::Band:
            if (lmb_down) {
                const ImVec2 s0(sx(st.band_x), sy(st.band_y));
                const ImVec2 a(std::min(s0.x, io.MousePos.x), std::min(s0.y, io.MousePos.y));
                const ImVec2 b(std::max(s0.x, io.MousePos.x), std::max(s0.y, io.MousePos.y));
                if (b.x - a.x > 3.0f || b.y - a.y > 3.0f) {
                    dl->AddRectFilled(a, b, IM_COL32(255, 200, 60, 30));
                    dl->AddRect(a, b, IM_COL32(255, 200, 60, 200));
                    st.sel = st.band_base;
                    for (const NodeRect& r : rects)
                        if (r.a.x <= b.x && r.b.x >= a.x && r.a.y <= b.y && r.b.y >= a.y && !st.is_selected(r.id)) st.sel.push_back(r.id);
                    st.selected = st.sel.empty() ? 0 : st.sel.back();
                }
            } else {
                st.drag = Drag::None;
            }
            break;
    }

    if (st.link_from.valid()) {
        const ImVec2 a = pin_pos[key(st.link_from.node, st.link_from.pin)];
        if (st.link_from.input) wire(io.MousePos, a, IM_COL32(255, 255, 255, 180), 2.0f * z);
        else wire(a, io.MousePos, IM_COL32(255, 255, 255, 180), 2.0f * z);
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (hover_pin.valid()) {
                connect(st, g, st.link_from, hover_pin);
            } else if (hovered && !hover_node) {
                // Dropped on empty canvas: offer nodes, and wire the chosen one up.
                st.palette_for = st.link_from;
                st.palette_x = wx(io.MousePos.x);
                st.palette_y = wy(io.MousePos.y);
                st.search[0] = 0;
                ImGui::OpenPopup("##palette");
            }
            st.link_from = PinRef{};
        }
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        st.palette_x = wx(io.MousePos.x);
        st.palette_y = wy(io.MousePos.y);
        if (hover_node) {
            if (!st.is_selected(hover_node)) st.select_only(hover_node);
            ImGui::OpenPopup("##nodemenu");
        } else if (hover_box) {
            st.clear_selection();
            st.sel_box = hover_box;
            ImGui::OpenPopup("##boxmenu");
        } else {
            st.palette_for = PinRef{};
            st.search[0] = 0;
            ImGui::OpenPopup("##palette");
        }
    }

    // ---- keys --------------------------------------------------------------
    if (hovered && !ImGui::IsAnyItemActive()) {
        if (ImGui::IsKeyPressed(ImGuiKey_Delete)) do_delete();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D)) do_duplicate();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C)) do_copy();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X)) { do_copy(); do_delete(); }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V)) do_paste(wx(io.MousePos.x), wy(io.MousePos.y));
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A)) {
            st.sel.clear();
            for (const Node& n : g.nodes) st.sel.push_back(n.id);
            st.selected = st.sel.empty() ? 0 : st.sel.back();
            st.sel_box = 0;
        }
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C)) add_comment(wx(io.MousePos.x), wy(io.MousePos.y));
        if (ImGui::IsKeyPressed(ImGuiKey_F9)) toggle_breakpoints();
        if (ImGui::IsKeyPressed(ImGuiKey_Home)) frame(false);
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F)) frame(!st.sel.empty());
    }

    ImGui::SetWindowFontScale(1.0f);
    if (ImGui::BeginPopup("##nodemenu")) {
        const bool many = st.sel.size() > 1;
        if (ImGui::MenuItem(many ? "Delete nodes" : "Delete node", "Del")) do_delete();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D")) do_duplicate();
        if (ImGui::MenuItem("Copy", "Ctrl+C")) do_copy();
        if (ImGui::MenuItem("Cut", "Ctrl+X")) { do_copy(); do_delete(); }
        ImGui::Separator();
        if (ImGui::MenuItem("Break all wires")) {
            g.links.erase(std::remove_if(g.links.begin(), g.links.end(), [&](const Link& l) { return st.is_selected(l.from) || st.is_selected(l.to); }),
                          g.links.end());
            st.changed();
        }
        if (ImGui::MenuItem("Comment box around", "C")) add_comment(st.palette_x, st.palette_y);
        if (ImGui::MenuItem("Collapse to a function...")) st.ask_collapse = true, st.collapse_macro = false;
        if (ImGui::MenuItem("Collapse to a macro...")) st.ask_collapse = true, st.collapse_macro = true;
        ImGui::Separator();
        if (const Node* n = g.find(st.selected)) {
            const NodeDef* d = st.reg.find(n->def);
            const Builtin  b = d ? d->builtin : Builtin::None;
            const int      of = b == Builtin::VarGet || b == Builtin::VarSet ? static_cast<int>(NameOf::Variable)
                                : b == Builtin::FnCall || b == Builtin::RemoteCall ? static_cast<int>(NameOf::Function)
                                : b == Builtin::MacroUse ? static_cast<int>(NameOf::Macro)
                                : b == Builtin::CustomEvent || b == Builtin::CallEvent || b == Builtin::SendEvent ? static_cast<int>(NameOf::Event)
                                : b == Builtin::DispatchCall || b == Builtin::DispatchBind || b == Builtin::DispatchUnbind ? static_cast<int>(NameOf::Dispatcher) : -1;
            if ((b == Builtin::FnCall || b == Builtin::MacroUse) && ImGui::MenuItem("Open it", "double-click")) st.show_def = n->def, st.show_name = n->name;
            if (of >= 0 && !n->name.empty() && ImGui::MenuItem(("Find uses of " + n->name).c_str())) st.tools.find_uses_of(static_cast<NameOf>(of), n->name);
        }
        if (ImGui::MenuItem("Watch its values")) {
            for (const int id : st.sel) st.tools.nodes.push_back({st.graph, id});
            st.tools.open = true, st.tools.show = 1;
        }
        if (ImGui::MenuItem("Toggle breakpoint", "F9")) toggle_breakpoints();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##boxmenu")) {
        if (ImGui::MenuItem("Delete comment box", "Del")) do_delete();
        ImGui::TextDisabled("its text and colour are in the side panel");
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##palette")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(260.0f);
        ImGui::InputTextWithHint("##search", "search nodes", st.search, sizeof st.search);
        ImGui::BeginChild("##list", ImVec2(280.0f, 320.0f));
        // When a wire is being dropped, only offer nodes it can connect to.
        Pin from_pin;
        bool filter_pin = false;
        if (st.palette_for.valid()) {
            const auto it = shapes.find(st.palette_for.node);
            if (it != shapes.end()) { from_pin = it->second.pins[static_cast<size_t>(st.palette_for.pin)]; filter_pin = true; }
        }
        if (!filter_pin && !st.search[0]) {
            if (ImGui::Selectable("  Paste")) {
                do_paste(st.palette_x, st.palette_y);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::Selectable("  Comment box")) {
                add_comment(st.palette_x, st.palette_y);
                ImGui::CloseCurrentPopup();
            }
            ImGui::Separator();
        }
        std::string last_cat;
        if (ImGui::IsWindowAppearing()) project_interfaces(true);
        std::vector<PaletteEntry> entries = palette_entries(st, g);
        std::stable_sort(entries.begin(), entries.end(), [](const PaletteEntry& a, const PaletteEntry& b) { return a.category < b.category; });
        for (const PaletteEntry& e : entries) {
            if (!contains_ci(e.label, st.search) && !contains_ci(e.category, st.search)) continue;
            Node probe;
            probe.def = e.def;
            probe.name = e.name;
            probe.targ = e.targ;
            probe.iface = e.iface;
            Shape ps;
            int   match = -1;
            if (filter_pin) {
                if (!shape_of(st.reg, st.whole(), g, probe, ps)) continue;
                for (int i = 0; i < static_cast<int>(ps.pins.size()) && match < 0; ++i) {
                    const Pin& q = ps.pins[static_cast<size_t>(i)];
                    if (q.input == from_pin.input) continue;
                    if (from_pin.input ? pins_compatible(q, from_pin) : pins_compatible(from_pin, q)) match = i;
                }
                if (match < 0) continue;
            }
            if (e.category != last_cat) {
                ImGui::TextDisabled("%s", e.category.c_str());
                last_cat = e.category;
            }
            ImGui::PushID(&e);
            if (ImGui::Selectable(("  " + e.label).c_str())) {
                Node& nn = g.add(e.def, st.palette_x, st.palette_y);
                nn.name = e.name;
                nn.targ = e.targ;
                nn.iface = e.iface;
                if (e.def == "event.custom") nn.name = "MyEvent" + std::to_string(nn.id);
                if (e.def == "flow.switch_int") nn.cases = {"0", "1"};
                if (e.def == "flow.switch_string") nn.cases = {"a", "b"};
                const int new_id = nn.id;
                st.select_only(new_id);
                if (filter_pin && match >= 0) connect(st, g, st.palette_for, PinRef{new_id, match, !from_pin.input});
                st.changed();
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    ImGui::EndChild();
}

}  // namespace

std::string new_logic_script_text(const std::string& name) {
    Script s;
    s.name = name;
    Graph& g = s.add_graph(GraphKind::Event, "EventGraph");
    g.add("event.begin_play", 60.0f, 60.0f);
    g.add("event.tick", 60.0f, 220.0f);
    return to_text(s);
}

void open_logic_script(const std::string& path, bool* open_flag) {
    open_doc(path);
    if (open_flag) *open_flag = true;
}

void set_logic_entity_namer(std::function<std::string(uint32_t)> name_of) { entity_namer() = std::move(name_of); }

void add_logic_script_breakpoint(const std::string& path, int graph, int node) {
    PanelState& st = open_doc(path);
    st.bps.insert({graph, node});
    st.push_breakpoints();
}

bool open_logic_script_copy(const std::string& path, const std::string& copy, bool* open_flag) {
    Docs& d = docs();
    auto  st = std::make_unique<PanelState>();
    if (!st->load(path, copy)) return false;
    if (d.list.size() == 1 && d.list.front()->untouched()) d.list.clear();
    d.list.push_back(std::move(st));
    d.select = static_cast<int>(d.list.size()) - 1;
    if (open_flag) *open_flag = true;
    return true;
}

void close_logic_scripts() { docs() = Docs{}; }

std::vector<UnsavedWork> unsaved_logic_scripts() {
    std::vector<UnsavedWork> out;
    for (const auto& s : docs().list) {
        if (!s->dirty) continue;
        const std::string text = to_text(s->script);
        out.push_back({s->tab_name(), [uid = s->uid] {
            Docs& d = docs();
            for (size_t i = 0; i < d.list.size(); ++i) {
                if (d.list[i]->uid != uid) continue;
                if (d.list[i]->save()) return true;
                d.select = static_cast<int>(i);   // its tab says why: no name yet, or not written
                return false;
            }
            return true;
        }, kLogicScriptKind, s->path, std::hash<std::string>{}(text),
           [text](const std::string& file) { return schizo::scene::write_file(file, text); }});
    }
    return out;
}

namespace {
/// The graph of a call or macro that was double-clicked: in this script, or in the file it is from.
void show_called(PanelState& st) {
    const std::string name = std::exchange(st.show_name, {});
    const GraphKind   kind = st.show_def == "macro.use" ? GraphKind::Macro : GraphKind::Function;
    const auto&       all  = st.whole().graphs;
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].kind != kind || all[i].name != name) continue;
        const GraphOrigin from = st.link_ok && i < st.linked.origins.size() ? st.linked.origins[i] : GraphOrigin{{}, static_cast<int>(i)};
        const std::string at = from.file.empty() ? std::string() : resolve_logic_script(from.file, st.path);
        PanelState&       in = at.empty() ? st : open_doc(at);
        if (from.graph >= 0 && from.graph < static_cast<int>(in.script.graphs.size())) in.graph = from.graph;
        in.clear_selection();
        return;
    }
}
}  // namespace

void draw_logic_script_panel(bool* open) {
    Docs& d = docs();
    ImGui::SetNextWindowSize(ImVec2(1100.0f, 680.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Logic Script", open, ImGuiWindowFlags_NoScrollbar)) {
        ImGui::End();
        return;
    }

    // A script that stops at a breakpoint is brought up, at the node it stopped at.
    LogicDebugger*   dbg = logic_debugger();
    LogicDebugTarget stop_at;
    int              stop_graph = -1, stop_node = 0;
    const bool       stopped = dbg && dbg->paused(&stop_at, &stop_graph, &stop_node);
    static bool      s_shown_stop = false;
    if (stopped && !s_shown_stop && !stop_at.path.empty()) {
        PanelState& ps = open_doc(stop_at.path);
        if (stop_graph >= 0 && stop_graph < static_cast<int>(ps.script.graphs.size())) ps.graph = stop_graph;
        ps.select_only(stop_node);
        ps.want_center = stop_node;
        ps.debug_entity = stop_at.entity;
        ps.tools.open = true, ps.tools.show = 1, ps.tools.call = 0;      // the calls that led here
    }
    s_shown_stop = stopped;

    // One tab per open script.
    int close = -1;
    const int want = d.select;
    d.select = -1;
    if (ImGui::BeginTabBar("##lg_docs", ImGuiTabBarFlags_FittingPolicyScroll)) {
        for (int i = 0; i < static_cast<int>(d.list.size()); ++i) {
            PanelState&       s = *d.list[static_cast<size_t>(i)];
            bool              keep = true;
            ImGuiTabItemFlags f = s.dirty ? ImGuiTabItemFlags_UnsavedDocument : 0;
            if (want == i) f |= ImGuiTabItemFlags_SetSelected;
            const std::string label = s.tab_name() + "###lgdoc" + std::to_string(s.uid);
            if (ImGui::BeginTabItem(label.c_str(), &keep, f)) {
                d.active = i;
                ImGui::EndTabItem();
            }
            if (!s.path.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.path.c_str());
            if (!keep) close = i;
        }
        if (ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) {
            d.list.push_back(std::make_unique<PanelState>());
            d.select = static_cast<int>(d.list.size()) - 1;
        }
        ImGui::EndTabBar();
    }
    if (want >= 0 && want < static_cast<int>(d.list.size())) d.active = want;
    if (close >= 0) {
        if (d.list[static_cast<size_t>(close)]->dirty) {
            d.closing = close;
            ImGui::OpenPopup("Unsaved changes##lg");
        } else {
            close_doc(close);
        }
    }
    if (ImGui::BeginPopupModal("Unsaved changes##lg", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        PanelState* c = d.closing >= 0 && d.closing < static_cast<int>(d.list.size()) ? d.list[static_cast<size_t>(d.closing)].get() : nullptr;
        if (!c) {
            ImGui::CloseCurrentPopup();
        } else {
            ImGui::Text("%s has changes that are not saved.", c->tab_name().c_str());
            if (ImGui::Button("Save")) {
                if (c->path.empty()) {
                    c->status = "give the script a file name, then save";
                    d.select = d.closing;
                } else if (c->save()) {
                    close_doc(d.closing);
                }
                d.closing = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Discard")) {
                close_doc(d.closing);
                d.closing = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) {
                d.closing = -1;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    d.active = std::clamp(d.active, 0, static_cast<int>(d.list.size()) - 1);
    PanelState& st = *d.list[static_cast<size_t>(d.active)];
    g_types = &st.whole();
    g_reg = &st.reg;
    ImGui::PushID(st.uid);
    if (ImGui::Button("Open...")) {
        d.found = find_logic_scripts();
        d.open_buf[0] = 0;
        ImGui::OpenPopup("##lg_open");
    }
    if (ImGui::BeginPopup("##lg_open")) {
        ImGui::SetNextItemWidth(300.0f);
        const bool enter = ImGui::InputTextWithHint("##p", "a path, or pick one below", d.open_buf, sizeof d.open_buf,
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((ImGui::Button("Open") || enter) && d.open_buf[0]) {
            open_doc(d.open_buf);
            ImGui::CloseCurrentPopup();
        }
        ImGui::Separator();
        if (d.found.empty()) ImGui::TextDisabled("no .lgraph files under assets/ yet");
        for (const std::string& f : d.found)
            if (ImGui::Selectable(f.c_str())) open_doc(f);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(320.0f);
    ImGui::InputTextWithHint("##path", "assets/scripts/my_script.lgraph", st.path_buf, sizeof st.path_buf);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The file this script is saved to.");
    ImGui::SameLine();
    const bool ctrl_s = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S);
    if (ImGui::Button(st.dirty ? "Save*" : "Save") || ctrl_s) {
        st.path = st.path_buf;
        if (!st.path.empty() && st.path.find('.') == std::string::npos) st.path += ".lgraph";
        if (st.save())
            for (auto& other : d.list) other->recompile();   // a script open in another tab may have this one as its parent
    }
    ImGui::SameLine();
    if (ImGui::Button("Undo") || (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z) && !ImGui::IsAnyItemActive())) st.do_undo();
    ImGui::SameLine();
    if (ImGui::Button("Redo") || (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y) && !ImGui::IsAnyItemActive())) st.do_redo();
    ImGui::SameLine();
    if (ImGui::Button("Find") || (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F))) {
        st.tools.use_of.clear();
        st.tools.open = true, st.tools.show = 0, st.tools.focus = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Find in this script, or in all of the project's (Ctrl+F)");
    ImGui::SameLine();
    if (ImGui::Button("Watch")) st.tools.open = true, st.tools.show = 1, st.tools.focus = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Values while the game plays, and the calls that led to a breakpoint");
    ImGui::SameLine();
    int errors = 0;
    for (const CompileMessage& m : st.messages) errors += m.error ? 1 : 0;
    if (errors == 0) ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.5f, 1), "compiles");
    else ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%d error%s", errors, errors == 1 ? "" : "s");
    if (!st.status.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", st.status.c_str());
    }

    // ---- the running game ------------------------------------------------
    st.dbg = nullptr;
    st.stopped_here = false;
    std::vector<uint32_t> running;   // the objects that run this file right now
    if (dbg && !st.path.empty()) {
        const std::string& fk = st.file_key();
        for (const LogicDebugTarget& tg : dbg->targets())
            if (tg.path == fk) running.push_back(tg.entity);
        if (!running.empty()) {
            dbg->want_tracing();
            if (std::find(running.begin(), running.end(), st.debug_entity) == running.end()) st.debug_entity = running.front();
            st.dbg = dbg;
            if (stopped && stop_at.path == fk && stop_at.entity == st.debug_entity) {
                st.stopped_here = true;
                st.stopped_graph = stop_graph;
                st.stopped_node = stop_node;
            }
        }
    }
    if (st.dbg || stopped) {
        auto go = [&](LogicStep how) {
            dbg->resume(how);
            s_shown_stop = false;   // the next stop is brought up again, wherever it is
        };
        if (st.dbg) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Running on");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::BeginCombo("##dbgobj", entity_label(st.debug_entity).c_str())) {
                for (uint32_t e : running)
                    if (ImGui::Selectable(entity_label(e).c_str(), e == st.debug_entity)) st.debug_entity = e;
                ImGui::EndCombo();
            }
            ImGui::SameLine();
        }
        if (stopped) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), st.stopped_here ? "Stopped at a breakpoint" : "Stopped in another script or object");
            ImGui::SameLine();
            const bool keys = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && !ImGui::IsAnyItemActive();
            if (ImGui::Button("Continue")) go(LogicStep::Continue);
            ImGui::SameLine();
            if (ImGui::Button("Step") || (keys && ImGui::IsKeyPressed(ImGuiKey_F10))) go(LogicStep::Over);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Run this node and stop at the next one (F10)");
            ImGui::SameLine();
            if (ImGui::Button("Step Into") || (keys && !ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_F11))) go(LogicStep::Into);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Like Step, but goes into a function or an event this node calls (F11)");
            ImGui::SameLine();
            if (ImGui::Button("Step Out") || (keys && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_F11))) go(LogicStep::Out);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Run to the end of this function or event (Shift+F11)");
        } else {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("F9 on a node: breakpoint.  Hover a pin: its value.");
        }
    }

    ImGui::BeginChild("##side", ImVec2(330.0f, 0.0f), true);
    draw_side_panel(st);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginGroup();
    const float msg_h = errors ? std::min(90.0f, 22.0f * static_cast<float>(errors) + 8.0f) : 0.0f;
    const float tools_h = st.tools.open ? std::clamp(ImGui::GetContentRegionAvail().y * 0.35f, 120.0f, 260.0f) : 0.0f;
    ImGui::BeginChild("##graph", ImVec2(0.0f, -msg_h - (errors ? 4.0f : 0.0f) - (st.tools.open ? tools_h + 4.0f : 0.0f)), false, ImGuiWindowFlags_NoScrollbar);
    draw_canvas(st);
    ImGui::EndChild();
    if (!st.show_name.empty()) show_called(st);
    if (st.ask_collapse) {
        st.ask_collapse = false;
        st.collapse_why.clear();
        std::snprintf(st.collapse_name, sizeof st.collapse_name, "%s", st.collapse_macro ? "NewMacro" : "NewFunction");
        ImGui::OpenPopup("##collapse");
    }
    if (ImGui::BeginPopup("##collapse")) {
        ImGui::TextUnformatted(st.collapse_macro ? "The selected nodes become a macro" : "The selected nodes become a function");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(260.0f);
        const bool enter = ImGui::InputTextWithHint("##name", "its name", st.collapse_name, sizeof st.collapse_name, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::SameLine();
        if ((ImGui::Button("Make it") || enter) && st.collapse_name[0] && st.collapse()) ImGui::CloseCurrentPopup();
        if (!st.collapse_why.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 360.0f);
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f), "Not possible: %s.", st.collapse_why.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::EndPopup();
    }
    LogicPlace place;
    if (st.tools.open) {
        ImGui::BeginChild("##tools", ImVec2(0.0f, tools_h), true);
        draw_logic_tools(st.tools, LogicToolsView{st.reg, st.script, st.whole(), st.path, st.path.empty() ? std::string() : st.file_key(), st.dbg, st.debug_entity, stopped}, place);
        ImGui::EndChild();
    }
    if (errors) {
        ImGui::BeginChild("##messages", ImVec2(0.0f, msg_h), true);
        for (const CompileMessage& m : st.messages) {
            if (!m.error) continue;
            const bool own = m.graph >= 0 && m.graph < static_cast<int>(st.script.graphs.size());
            std::string where = "script";
            if (own) where = st.script.graphs[static_cast<size_t>(m.graph)].name;
            else if (m.graph >= 0 && m.graph < static_cast<int>(st.whole().graphs.size()))
                where = st.whole().graphs[static_cast<size_t>(m.graph)].name + " (in " +
                        (st.link_ok ? st.linked.origins[static_cast<size_t>(m.graph)].file : std::string("?")) + ")";
            ImGui::PushID(&m);
            if (ImGui::Selectable((where + ": " + m.text).c_str()) && own) {
                st.graph = m.graph;
                st.select_only(m.node);
                st.want_center = m.node;
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    ImGui::EndGroup();
    ImGui::PopID();
    g_types = nullptr;
    g_reg = nullptr;
    ImGui::End();
    if (place.go) {
        PanelState& to = place.path.empty() ? st : open_doc(place.path);
        if (place.graph >= 0 && place.graph < static_cast<int>(to.script.graphs.size())) {
            to.graph = place.graph;
            to.clear_selection();
            if (place.node) to.select_only(place.node), to.want_center = place.node;
            if (const CommentBox* b = place.box ? to.cur()->find_box(place.box) : nullptr) {
                to.sel_box    = b->id;
                to.view.pan_x = 200.0f - b->x;
                to.view.pan_y = 150.0f - b->y;
            }
        }
        if (place.entity) to.debug_entity = place.entity;
        if (&to != &st) {       // the strip goes along
            to.tools.open = true;
            to.tools.show = place.entity ? 1 : 0;
            to.tools.call = place.entity ? st.tools.call : 0;
            if (!place.entity) {
                std::snprintf(to.tools.words, sizeof to.tools.words, "%s", st.tools.words);
                to.tools.use_of     = st.tools.use_of;
                to.tools.use_kind   = st.tools.use_kind;
                to.tools.everywhere = true;
                to.tools.read_others = true;
            }
        }
    }
}

}  // namespace schizo::editor
