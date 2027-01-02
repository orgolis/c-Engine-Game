#include "extension_windows.h"

#include "asset_browser_panel.h"
#include "editor_state.h"
#include "entity.h"
#include "extension_edits.h"
#include "number_field.h"
#include "object_properties.h"
#include "script_api_editor.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {

const ImVec4 kWarning{1.0f, 0.5f, 0.45f, 1.0f};

// ---- the parts ------------------------------------------------------------------------------
//
// Each of them is complete in itself: a script that stops in the middle with an error leaves
// nothing open. What holds other parts (a window, a section) is opened and closed here.

bool may(void* ctx, const char* part) {
    ExtensionSystem* sys = static_cast<EditorScriptCtx*>(ctx)->extensions;
    if (sys && sys->drawing()) return true;
    if (sys) sys->note_error(std::string(part) + " only works in a function that draws a window or a section (register_panel, register_section)");
    return false;
}

const char* text_or(const char* s) { return s ? s : ""; }

std::vector<std::string_view> lines_of(const char* text) {
    std::vector<std::string_view> out;
    std::string_view all = text_or(text);
    while (!all.empty()) {
        const auto at = all.find('\n');
        out.push_back(all.substr(0, at));
        if (at == std::string_view::npos) break;
        all.remove_prefix(at + 1);
    }
    return out;
}

void panel_text(void* ctx, const char* text, const char* style) {
    if (!may(ctx, "panel_text")) return;
    const std::string_view how = text_or(style);
    if (how == "title") { ImGui::SeparatorText(text_or(text)); return; }
    const ImVec4 colour = how == "warning" ? kWarning : ImGui::GetStyleColorVec4(how == "quiet" ? ImGuiCol_TextDisabled : ImGuiCol_Text);
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text_or(text));
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

bool panel_button(void* ctx, const char* label) { return may(ctx, "panel_button") && ImGui::Button(text_or(label)); }

bool panel_checkbox(void* ctx, const char* label, bool* value) {
    return value && may(ctx, "panel_checkbox") && ImGui::Checkbox(text_or(label), value);
}

bool panel_number(void* ctx, const char* label, float* value, float lowest, float highest) {
    if (!value || !may(ctx, "panel_number")) return false;
    if (lowest < highest) return field::Number(text_or(label), value, lowest, highest);
    return ImGui::DragFloat(text_or(label), value, std::max(0.01f, std::abs(*value) * 0.01f));
}

bool panel_whole(void* ctx, const char* label, int* value, int lowest, int highest) {
    if (!value || !may(ctx, "panel_whole")) return false;
    if (lowest < highest) return field::Number(text_or(label), value, lowest, highest);
    return ImGui::DragInt(text_or(label), value, 0.2f);
}

bool panel_input(void* ctx, const char* label, char* text, int size) {
    return text && size > 0 && may(ctx, "panel_input") && ImGui::InputText(text_or(label), text, static_cast<std::size_t>(size));
}

bool panel_color(void* ctx, const char* label, float rgb[3]) { return rgb && may(ctx, "panel_color") && ImGui::ColorEdit3(text_or(label), rgb); }

bool panel_choice(void* ctx, const char* label, int* index, const char* lines) {
    if (!index || !may(ctx, "panel_choice")) return false;
    std::string all;
    for (const auto line : lines_of(lines)) all.append(line).push_back('\0');
    all.push_back('\0');
    return ImGui::Combo(text_or(label), index, all.c_str());
}

bool panel_list(void* ctx, const char* label, int* index, const char* lines, int shown) {
    if (!index || !may(ctx, "panel_list")) return false;
    const auto all = lines_of(lines);
    bool picked = false;
    const float high = ImGui::GetTextLineHeightWithSpacing() * (static_cast<float>(std::clamp(shown, 1, 60)) + 0.25f) + ImGui::GetStyle().FramePadding.y * 2.0f;
    if (!ImGui::BeginListBox(text_or(label), {text_or(label)[0] == '#' ? -1.0f : 0.0f, high})) return false;
    ImGuiListClipper some;
    some.Begin(static_cast<int>(all.size()));
    while (some.Step())
        for (int i = some.DisplayStart; i < some.DisplayEnd; ++i) {
            ImGui::PushID(i);
            const std::string line(all[static_cast<std::size_t>(i)]);
            // (Without "##": what stands in a line is not a name of the editor's.)
            if (ImGui::Selectable("##line", *index == i)) { *index = i; picked = true; }
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextUnformatted(line.c_str());
            ImGui::PopID();
        }
    ImGui::EndListBox();
    return picked;
}

bool panel_fold(void* ctx, const char* label) { return may(ctx, "panel_fold") && ImGui::CollapsingHeader(text_or(label)); }
void panel_same_line(void* ctx) { if (may(ctx, "panel_same_line")) ImGui::SameLine(); }
void panel_line(void* ctx) { if (may(ctx, "panel_line")) ImGui::Separator(); }
void panel_hint(void* ctx, const char* text) { if (may(ctx, "panel_hint")) ImGui::SetItemTooltip("%s", text_or(text)); }

// ---------------------------------------------------------------------------------------------

/// Draws one of an extension's functions, or what went wrong with it. One that has failed is not
/// called again before its file is saved: sixty times a second the same error helps nobody.
void draw(ExtensionSystem& sys, std::size_t ext, const std::string& token, std::string& error, const std::string& what) {
    if (error.empty()) sys.draw(ext, token, what, error);
    if (error.empty()) return;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(kWarning, "%s", error.c_str());
    ImGui::TextDisabled("It is tried again when its file is saved.");
    ImGui::PopTextWrapPos();
}

/// The entries whose path begins with `above` ("Level/"), those deeper in it as menus.
void menu_level(ExtensionSystem& sys, const std::string& above) {
    std::vector<std::string> deeper;
    for (std::size_t x = 0; x < sys.extensions().size(); ++x) {
        // (By number: an entry may load the extensions anew, and that waits until it has run.)
        for (std::size_t i = 0; i < sys.extensions()[x].menus.size(); ++i) {
            const auto& m = sys.extensions()[x].menus[i];
            if (m.path.compare(0, above.size(), above) != 0) continue;
            const std::string rest = m.path.substr(above.size());
            if (const auto at = rest.find('/'); at != std::string::npos) {
                const std::string name = rest.substr(0, at);
                if (std::find(deeper.begin(), deeper.end(), name) != deeper.end()) continue;
                deeper.push_back(name);
                if (ImGui::BeginMenu(name.c_str())) {
                    menu_level(sys, above + name + "/");
                    ImGui::EndMenu();
                }
            } else {
                ImGui::PushID(static_cast<int>(x * 1000 + i));
                if (ImGui::MenuItem(rest.c_str())) sys.run(x, std::string(m.token), rest);
                ImGui::PopID();
            }
        }
    }
}

/// Whether the object has this component. `first`: the first of its properties, looked up once.
bool has_component(const ScriptApi& api, uint32_t object, const std::string& component, std::string& error) {
    for (const ObjectProperty& p : object_properties()) {
        if (p.name.size() <= component.size() + 1 || p.name[component.size()] != '.' || p.name.compare(0, component.size(), component) != 0) continue;
        float v[4];
        char  text[8];
        return api.get_property(api.ctx, object, p.name.c_str(), v, text, sizeof text) != 0;
    }
    error = "no component is called \"" + component + "\" (they are called as in get_property: \"Light\", \"Health\")";
    return false;
}

}  // namespace

void BindExtensionParts(ScriptApi& api) {
    api.panel_text      = &panel_text;
    api.panel_button    = &panel_button;
    api.panel_checkbox  = &panel_checkbox;
    api.panel_number    = &panel_number;
    api.panel_whole     = &panel_whole;
    api.panel_input     = &panel_input;
    api.panel_color     = &panel_color;
    api.panel_choice    = &panel_choice;
    api.panel_list      = &panel_list;
    api.panel_fold      = &panel_fold;
    api.panel_same_line = &panel_same_line;
    api.panel_line      = &panel_line;
    api.panel_hint      = &panel_hint;
}

void ShowExtensionWindows(EditorState& st) {
    ExtensionSystem& sys = st.extensions;
    for (std::size_t x = 0; x < sys.extensions().size(); ++x)
        for (std::size_t i = 0; i < sys.extensions()[x].panels.size(); ++i) {
            if (!sys.extensions()[x].panels[i].open) continue;
            const std::string name = sys.extensions()[x].name, title = sys.extensions()[x].panels[i].title;
            bool open = true;
            ImGui::SetNextWindowSize({360, 420}, ImGuiCond_FirstUseEver);
            if (ImGui::Begin((title + "###extension " + name + " " + title).c_str(), &open)) {
                auto& panel = sys.panel(x, i);
                draw(sys, x, panel.token, panel.error, title);
            }
            ImGui::End();
            if (!open) sys.show(x, i, false);
        }
    extension_edits().frame();
}

void ShowExtensionsMenu(EditorState& st) {
    ExtensionSystem& sys = st.extensions;
    const bool any = std::any_of(sys.extensions().begin(), sys.extensions().end(), [](const LoadedExtension& e) { return !e.menus.empty() || !e.panels.empty(); });
    if (!any || !ImGui::BeginMenu("Extensions")) return;
    menu_level(sys, "");
    bool first = true;
    for (std::size_t x = 0; x < sys.extensions().size(); ++x)
        for (std::size_t i = 0; i < sys.extensions()[x].panels.size(); ++i) {
            if (std::exchange(first, false)) ImGui::SeparatorText("Windows");
            ImGui::PushID(static_cast<int>(x * 1000 + i));
            const auto& panel = sys.extensions()[x].panels[i];
            if (ImGui::MenuItem(panel.title.c_str(), nullptr, panel.open)) sys.show(x, i, !panel.open);
            ImGui::PopID();
        }
    ImGui::EndMenu();
}

bool ShowExtensionSections(EditorState& st, const scene::Entity& object) {
    ExtensionSystem& sys = st.extensions;
    bool changed = false;
    for (std::size_t x = 0; x < sys.extensions().size(); ++x)
        for (std::size_t i = 0; i < sys.extensions()[x].sections.size(); ++i) {
            auto& s = sys.section(x, i);
            if (!s.component.empty() && s.error.empty() && !has_component(st.extension_api, object.GetId(), s.component, s.error) && s.error.empty()) continue;
            ImGui::PushID(static_cast<int>(x * 1000 + i));
            ImGui::PushID(sys.extensions()[x].name.c_str());
            if (ImGui::CollapsingHeader(s.title.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                draw(sys, x, s.token, s.error, s.title);
                changed |= extension_edits().changed(object);
            }
            ImGui::PopID();
            ImGui::PopID();
        }
    return changed;
}

bool ImportWithExtension(EditorState& st, const std::string& file) {
    std::string error;
    if (!st.extensions.import_file(file, error)) return false;
    if (!error.empty()) st.set_status("Not imported: " + error);
    if (st.asset_browser) st.asset_browser->RefreshAssets();
    return true;
}

void ImportDroppedFiles(EditorState& st) {
    std::erase_if(st.dropped_files, [&](const std::string& file) { return ImportWithExtension(st, file); });
}

}  // namespace schizo::editor
