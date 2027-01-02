#include "logic_script_interfaces.h"

#include "logic_nodes.h"
#include "logic_script_tools.h"

#include "vscript/registry.h"

#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <system_error>
#include <utility>

namespace schizo::editor {

using namespace schizo::vs;

namespace {

const ImVec4 kGood(0.45f, 0.85f, 0.5f, 1.0f), kWrong(1.0f, 0.55f, 0.45f, 1.0f);

bool load_near(const std::string& named, const std::string& from, Script& out) {
    const std::string at = resolve_logic_script(named, from);
    return !at.empty() && read_logic_script(at, out, nullptr);
}

/// A script with what its parent and libraries add to it.
Script with_all(const Script& script, const std::string& path) {
    static const Registry* reg = [] {
        auto* r = new Registry();
        register_standard_library(*r);
        return r;
    }();
    Linked l;
    return link(*reg, script, [&](const std::string& n, Script& out) { return load_near(n, path, out); }, l) ? std::move(l.script) : script;
}

std::string shown(const Promise& p) {
    std::string s = p.name + "(";
    for (size_t i = 0; i < p.in.size(); ++i) s += (i ? ", " : "") + p.in[i].name;
    s += ")";
    for (size_t i = 0; i < p.out.size(); ++i) s += (i ? ", " : " gives ") + p.out[i].name;
    return s;
}

/// Lists the project's interfaces; the path of the one that was picked.
std::string pick(const char* label, const char* now, const std::string& not_this) {
    std::string picked;
    if (!ImGui::BeginCombo(label, now)) return picked;
    const auto& all = project_interfaces(ImGui::IsWindowAppearing());
    for (const ProjectInterface& i : all) {
        if (!not_this.empty() && logic_script_key(i.path) == logic_script_key(not_this)) continue;
        if (ImGui::Selectable(i.name.c_str())) picked = i.path;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", i.path.c_str());
    }
    if (all.empty()) ImGui::TextDisabled("no script of the project is an interface yet");
    ImGui::EndCombo();
    return picked;
}

}  // namespace

const std::vector<ProjectInterface>& project_interfaces(bool again) {
    struct File {
        std::filesystem::file_time_type time;
        bool                            is = false;
    };
    static std::vector<ProjectInterface> all;
    static std::map<std::string, File>   files;
    static bool                          read = false;
    if (!again && read) return all;
    read = true;
    std::map<std::string, File> now;
    std::vector<std::string>    of;
    for (const std::string& path : find_logic_scripts()) {
        std::error_code ec;
        File            f{std::filesystem::last_write_time(path, ec), false};
        if (const auto it = files.find(path); it != files.end() && it->second.time == f.time) f.is = it->second.is;
        else if (Script s; read_logic_script(path, s, nullptr)) f.is = s.is_interface;
        now[path] = f;
        if (f.is) of.push_back(path);
    }
    files = std::move(now);
    all.clear();
    for (const std::string& path : of) {
        Script s;
        if (!read_logic_script(path, s, nullptr)) continue;
        ProjectInterface i{path, std::filesystem::path(path).stem().string(), with_all(s, path), {}};
        i.promises = promises_of(i.script);
        all.push_back(std::move(i));
    }
    return all;
}

InterfaceWish draw_interfaces(Script& script, const Script& whole, const std::string& path, const std::function<bool(const std::string&)>& stands_in) {
    InterfaceWish wish;
    if (ImGui::Checkbox("This script is an interface", &script.is_interface)) wish.changed = true;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Its functions and custom events are what other scripts can promise to have.\n"
                          "Every script of the project can then call them on any object.");

    int gone = -1;
    for (int i = 0; i < static_cast<int>(script.interfaces.size()); ++i) {
        const std::string file = script.interfaces[static_cast<size_t>(i)];
        const std::string name = std::filesystem::path(file).stem().string();
        ImGui::PushID(9000 + i);
        if (ImGui::SmallButton("x")) gone = i;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("No longer promise it. The functions stay");
        ImGui::SameLine();
        if (ImGui::TextLink(name.c_str())) wish.open = resolve_logic_script(file, path);
        const auto& all = project_interfaces();
        const auto  it  = std::find_if(all.begin(), all.end(), [&](const ProjectInterface& p) { return logic_script_key(p.path) == logic_script_key(resolve_logic_script(file, path)); });
        if (it == all.end()) {
            ImGui::TextColored(kWrong, "%s", resolve_logic_script(file, path).empty() ? "not found" : "it is not marked as an interface");
            ImGui::PopID();
            continue;
        }
        std::vector<const Promise*> open;
        for (size_t k = 0; k < it->promises.size(); ++k) {
            const Promise& p = it->promises[k];
            std::string    why;
            const Kept     how = kept(whole, it->script, p, why);
            const bool     missing = how == Kept::Missing || (!p.event && stands_in(p.name));
            ImGui::PushID(static_cast<int>(k));
            ImGui::TextColored(missing ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) : how == Kept::Yes ? kGood : kWrong, "%s", missing ? "-" : how == Kept::Yes ? "+" : "!");
            ImGui::SameLine();
            ImGui::TextUnformatted((p.event ? "event " + shown(p) : shown(p)).c_str());
            if (missing || how == Kept::Different) {
                if (missing) open.push_back(&p);
                else ImGui::TextColored(kWrong, "%s", why.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton(missing ? "Add" : "Take its pins")) {
                    wish.show_graph = keep(script, it->script, p);
                    wish.changed    = true;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", !missing ? "The same inputs and outputs as the interface. Wires stay where the type is the same"
                                      : p.event      ? "This script does not hear it yet"
                                                     : "This script has none: what the interface itself does runs");
            }
            ImGui::PopID();
        }
        if (open.size() > 1 && ImGui::SmallButton("Add all")) {
            for (const Promise* p : open) keep(script, it->script, *p);
            wish.changed = true;
        }
        ImGui::PopID();
    }
    if (gone >= 0) {
        script.interfaces.erase(script.interfaces.begin() + gone);
        wish.changed = true;
    }
    ImGui::SetNextItemWidth(-1.0f);
    const std::string picked = pick("##promise", "promise an interface...", path);
    if (!picked.empty() && std::find(script.interfaces.begin(), script.interfaces.end(), picked) == script.interfaces.end()) {
        script.interfaces.push_back(picked);
        wish.changed = true;
    }
    return wish;
}

bool draw_interface_of_node(Node& node, bool& taken) {
    bool changed = false;
    taken        = !node.iface.empty();
    const bool event = node.def == "event.send";
    ImGui::SetNextItemWidth(160.0f);
    const std::string now    = taken ? std::filesystem::path(node.iface).stem().string() : "none";
    const std::string picked = pick("interface", now.c_str(), {});
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Its pins are then always those of the interface");
    if (!picked.empty() && picked != node.iface) {
        node.iface = picked;
        changed    = true;
    }
    if (!taken) return changed;
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) {
        node.iface.clear();
        return true;
    }
    for (const ProjectInterface& i : project_interfaces()) {
        if (i.path != node.iface) continue;
        ImGui::SetNextItemWidth(160.0f);
        if (!ImGui::BeginCombo(event ? "event" : "function", node.name.c_str())) break;
        for (const Promise& p : i.promises) {
            if (p.event != event || !ImGui::Selectable(shown(p).c_str(), p.name == node.name) || p.name == node.name) continue;
            node.name = p.name;
            changed   = true;
        }
        ImGui::EndCombo();
        break;
    }
    return changed;
}

}  // namespace schizo::editor
