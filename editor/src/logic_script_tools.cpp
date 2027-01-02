#include "logic_script_tools.h"

#include "logic_nodes.h"

#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {

using namespace schizo::vs;

const ImVec4 kLive(0.45f, 0.85f, 1.0f, 1.0f);
const ImVec4 kWrong(1.0f, 0.55f, 0.45f, 1.0f);

std::string graph_name(const Script& s, int graph) {
    return graph >= 0 && graph < static_cast<int>(s.graphs.size()) ? s.graphs[static_cast<std::size_t>(graph)].name : std::string("declared");
}

void read_others(LogicToolsState& t, const LogicToolsView& v) {
    t.read_others = false;
    t.others.clear();
    for (const std::string& path : find_logic_scripts()) {
        LogicToolsState::Other o{path, {}};
        if (logic_script_key(path) != v.key && read_logic_script(path, o.script, nullptr)) t.others.push_back(std::move(o));
    }
}

void draw_find(LogicToolsState& t, const LogicToolsView& v, LogicPlace& place) {
    if (t.focus) ImGui::SetKeyboardFocusHere();
    t.focus = false;
    if (t.use_of.empty()) {
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint("##words", "find: a node, a value, a comment", t.words, sizeof t.words);
        if (ImGui::IsItemActivated()) t.read_others = true;      // the files may have changed since
    } else {
        ImGui::AlignTextToFramePadding();
        const char* kind = t.use_kind == NameOf::Variable ? "variable" : t.use_kind == NameOf::Function ? "function" : t.use_kind == NameOf::Event ? "event" : t.use_kind == NameOf::Macro ? "macro" : "dispatcher";
        ImGui::Text("Uses of the %s %s", kind, t.use_of.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) t.use_of.clear();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to finding words");
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("In all scripts of the project", &t.everywhere)) t.read_others = true;
    if (t.everywhere && t.read_others) read_others(t, v);

    const auto look = [&](const Script& s) { return t.use_of.empty() ? find_in_script(v.reg, s, t.words) : find_uses(v.reg, s, t.use_kind, t.use_of); };
    int        shown = 0;
    const auto list = [&](const Script& s, const std::string& path) {
        for (const Found& f : look(s)) {
            if (++shown > 500) return;
            ImGui::PushID(shown);
            std::string where = graph_name(s, f.graph);
            if (!path.empty()) where = std::filesystem::path(path).stem().string() + " / " + where;
            const float x = ImGui::GetCursorPosX();
            if (ImGui::Selectable("##hit", false, f.graph < 0 && path.empty() ? ImGuiSelectableFlags_Disabled : 0))
                place = LogicPlace{true, path, f.graph, f.node, f.box, 0};
            ImGui::SameLine(x);
            ImGui::TextDisabled("%s", where.c_str());
            ImGui::SameLine(x + 220.0f);
            ImGui::TextUnformatted(f.text.c_str());
            ImGui::PopID();
        }
    };
    ImGui::BeginChild("##hits");
    list(v.script, {});
    if (t.everywhere) for (const LogicToolsState::Other& o : t.others) list(o.script, o.path);
    if (shown > 500) ImGui::TextDisabled("more than 500: type another word");
    else if (!shown && (t.words[0] || !t.use_of.empty())) ImGui::TextDisabled("nothing found");
    ImGui::EndChild();
}

/// What stands on the node a call is at.
std::string call_node(LogicToolsState& t, const LogicToolsView& v, const LogicCall& c) {
    const Script* s = c.path == v.key ? &v.script : nullptr;
    if (!s) {
        auto it = std::find_if(t.called.begin(), t.called.end(), [&](const LogicToolsState::Other& o) { return o.path == c.path; });
        if (it == t.called.end()) {
            t.called.push_back({c.path, {}});
            it = t.called.end() - 1;
            read_logic_script(c.path, it->script, nullptr);
        }
        s = &it->script;
    }
    const Node* n = c.graph >= 0 && c.graph < static_cast<int>(s->graphs.size()) ? s->graphs[static_cast<std::size_t>(c.graph)].find(c.node) : nullptr;
    return n ? node_label(v.reg, *n) : std::string("?");
}

void draw_calls(LogicToolsState& t, const LogicToolsView& v, const std::vector<LogicCall>& calls, LogicPlace& place) {
    ImGui::TextDisabled("Calls");
    if (calls.empty()) {
        t.called.clear();
        ImGui::TextDisabled("seen while a script is stopped (F9)");
    }
    for (int i = 0; i < static_cast<int>(calls.size()); ++i) {
        const LogicCall& c = calls[static_cast<std::size_t>(i)];
        ImGui::PushID(i);
        std::string text = c.name + ": " + call_node(t, v, c);
        if (c.path != v.key) text += "  (" + std::filesystem::path(c.path).stem().string() + ")";
        if (ImGui::Selectable(text.c_str(), t.call == i)) {
            t.call = i;
            place  = LogicPlace{true, c.path == v.key ? std::string() : c.path, c.graph, c.node, 0, c.entity};
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", i ? "It waits here for the call above" : "It stopped here");
        ImGui::PopID();
    }
}

void draw_watches(LogicToolsState& t, const LogicToolsView& v) {
    if (t.focus) ImGui::SetKeyboardFocusHere();
    t.focus = false;
    ImGui::SetNextItemWidth(320.0f);
    const bool enter = ImGui::InputTextWithHint("##typed", "watch: health / max_health", t.typed, sizeof t.typed, ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The script's variables, and the parameters and local variables of the function it stopped in.\n"
                          "+ - * / %%   == != < <= > >=   and or not   position.x   bag[0]   bag.count\n"
                          "count, length, distance, abs, min, max, round");
    ImGui::SameLine();
    if ((ImGui::Button("Watch") || enter) && t.typed[0]) {
        if (std::find(t.watches.begin(), t.watches.end(), t.typed) == t.watches.end()) t.watches.emplace_back(t.typed);
        t.typed[0] = 0;
        t.focus    = enter;      // the next one can be typed right away
    }
    if (!v.dbg) ImGui::TextDisabled("values are seen while the game plays");
    if (!ImGui::BeginTable("##watches", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY)) return;
    ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 1.6f);
    ImGui::TableSetupColumn("remove", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, 24.0f);
    int        row = 0;
    const auto line = [&](const std::string& what, bool known, const std::string& value) {
        ImGui::PushID(row++);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(what.c_str());
        ImGui::TableNextColumn();
        if (v.dbg) {
            ImGui::PushStyleColor(ImGuiCol_Text, known ? kLive : kWrong);
            ImGui::TextWrapped("%s", value.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::TableNextColumn();
        const bool gone = ImGui::SmallButton("x");
        ImGui::PopID();
        return gone;
    };
    for (std::size_t i = 0; i < t.watches.size();) {
        std::string value;
        const bool  known = v.dbg && v.dbg->watch_text(v.entity, t.call, t.watches[i], value);
        if (line(t.watches[i], known, value)) t.watches.erase(t.watches.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }
    for (std::size_t i = 0; i < t.nodes.size();) {
        const auto   w = t.nodes[i];
        const Graph* g = w.graph >= 0 && w.graph < static_cast<int>(v.script.graphs.size()) ? &v.script.graphs[static_cast<std::size_t>(w.graph)] : nullptr;
        const Node*  n = g ? g->find(w.node) : nullptr;
        Shape        shape;
        if (!n || !shape_of(v.reg, v.whole, *g, *n, shape)) {      // the node was deleted
            t.nodes.erase(t.nodes.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        std::string value;
        int         slot = 0;
        for (const Pin& p : shape.pins) {
            if (p.input || p.type.is_exec()) continue;
            std::string one;
            if (v.dbg && v.dbg->output_text(v.entity, v.key, w.graph, w.node, slot, one)) value += (value.empty() ? "" : "   ") + p.name + " = " + one;
            ++slot;
        }
        const bool known = !value.empty();
        if (!known) value = shape.pure ? "worked out each time it is used: nothing is kept" : slot ? "not now" : "it gives no values";
        if (line(node_label(v.reg, *n) + "  (" + g->name + ")", known, value)) t.nodes.erase(t.nodes.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }
    ImGui::EndTable();
}

}  // namespace

void draw_logic_tools(LogicToolsState& t, const LogicToolsView& v, LogicPlace& place) {
    const int show = std::exchange(t.show, -1);
    if (!ImGui::BeginTabBar("##lg_tools")) return;
    if (ImGui::BeginTabItem("Find", nullptr, show == 0 ? ImGuiTabItemFlags_SetSelected : 0)) {
        draw_find(t, v, place);
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Watch", nullptr, show == 1 ? ImGuiTabItemFlags_SetSelected : 0)) {
        LogicDebugger* const         d     = logic_debugger();
        const std::vector<LogicCall> calls = v.stopped && d ? d->calls() : std::vector<LogicCall>{};
        if (t.call >= static_cast<int>(calls.size())) t.call = 0;
        ImGui::BeginChild("##calls", ImVec2(300.0f, 0.0f), ImGuiChildFlags_ResizeX);
        draw_calls(t, v, calls, place);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##watch");
        draw_watches(t, v);
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    if (ImGui::TabItemButton("x", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) t.open = false;
    ImGui::EndTabBar();
}

std::vector<std::string> find_logic_scripts() {
    std::vector<std::string> out;
    std::error_code          ec;
    std::filesystem::recursive_directory_iterator it("assets", std::filesystem::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end && out.size() < 500; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        if (it->path().extension() == ".lgraph") out.push_back(it->path().generic_string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace schizo::editor
