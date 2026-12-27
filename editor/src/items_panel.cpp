#include "items_panel.h"
#include "definition_form.h"
#include "items_templates.h"
#include "ecs/gameplay_definition_files.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>

namespace schizo::editor {

namespace ecs = schizo::ecs;

bool load_items_doc(const std::string& path, ecs::ItemsDoc& out) {
    std::string text;
    if (!ecs::read_definition_file(ecs::path_of(path), text)) return false;
    out = ecs::parse_items_doc(text);
    return true;
}

namespace {

const ImVec4 kRed{1.0f, 0.45f, 0.4f, 1.0f}, kWarn{1.0f, 0.75f, 0.4f, 1.0f};

// A multi-line text field on a std::string (it grows as it is typed into).
bool input_multiline(const char* label, std::string& s, const ImVec2& size) {
    auto grow = [](ImGuiInputTextCallbackData* data) -> int {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* str = static_cast<std::string*>(data->UserData);
            str->resize(static_cast<size_t>(data->BufTextLen));
            data->Buf = str->data();
        }
        return 0;
    };
    return ImGui::InputTextMultiline(label, s.data(), s.capacity() + 1, size, ImGuiInputTextFlags_CallbackResize, grow, &s);
}

std::string unique_id(const ecs::ItemsDoc& d, const std::string& base) {
    auto taken = [&](const std::string& id) {
        for (const auto& e : d.entries) if (e.id() == id) return true;
        return false;
    };
    if (!taken(base)) return base;
    for (int i = 2;; ++i) {
        const std::string id = base + "_" + std::to_string(i);
        if (!taken(id)) return id;
    }
}

/// Two of the same kind with one id, or one without.
bool id_clashes(const ecs::ItemsDoc& d, size_t index) {
    const std::string id = d.entries[index].id();
    if (id.empty()) return true;
    for (size_t i = 0; i < d.entries.size(); ++i)
        if (i != index && d.entries[i].kind == d.entries[index].kind && d.entries[i].id() == id) return true;
    return false;
}

/// What a weapon's numbers add up to.
void draw_weapon_sum(const ecs::WeaponDef& w) {
    if (w.melee) return;
    const float per_s = w.rpm / 60.0f;
    ImGui::TextDisabled("%.0f damage a second, a magazine lasts %.1f s",
                        w.damage * std::max(1, w.pellets) * per_s,
                        per_s > 0.0f ? static_cast<float>(w.mag_size) / per_s : 0.0f);
}

/// Puts the things of a text into the file, behind the others, and shows the first.
void add_text(ItemsPanelState& st, const std::string& text) {
    st.selected = static_cast<int>(st.doc.entries.size());
    for (ecs::ItemsDoc::Entry& e : ecs::parse_items_doc(text).entries) st.doc.insert(st.doc.entries.size(), std::move(e));
}

/// A new skill for the open tree.
void add_part(ItemsPanelState& st, const ecs::DefinitionType& whole) {
    const auto list = whole.list();
    list->read(st.doc.entries.front().text);
    ecs::ItemsDoc::Entry e = ecs::parse_items_doc(ecs::new_definition_text(whole, list->size() ? list->id(0) : whole.whole_unnamed)).entries.front();
    e.set_id(unique_id(st.doc, std::string("new_") + whole.word));
    st.selected = static_cast<int>(st.doc.entries.size());
    st.doc.insert(st.doc.entries.size(), std::move(e));
}

/// What an .items file can get.
void draw_add_buttons(ItemsPanelState& st) {
    if (ImGui::Button("+ New...")) ImGui::OpenPopup("##new");
    if (ImGui::BeginPopup("##new")) {
        for (const ecs::DefinitionType& t : ecs::definition_types())
            if (ImGui::MenuItem(t.label)) add_text(st, ecs::new_definition_text(t, unique_id(st.doc, std::string("new_") + t.word)));
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("+ From template...")) ImGui::OpenPopup("##templates");
    ImGui::SetItemTooltip("Abilities, statuses and perks to start from: they go into this file to rename and tune.");
    if (ImGui::BeginPopup("##templates")) {
        const char* last_group = "";
        for (const auto& t : items_templates()) {
            if (std::strcmp(last_group, t.group) != 0) {
                if (*last_group) ImGui::Separator();
                ImGui::TextDisabled("%s", t.group);
                last_group = t.group;
            }
            if (ImGui::MenuItem(t.title)) {
                std::string base = t.title;
                std::transform(base.begin(), base.end(), base.begin(), [](unsigned char c) {
                    return static_cast<char>(std::isalnum(c) ? std::tolower(c) : '_');
                });
                add_text(st, items_template_text(t, unique_id(st.doc, base)));
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", t.about);
        }
        ImGui::EndPopup();
    }
}

/// What is in the file, and the buttons for it. `one`: what a file of its own holds.
void draw_list(ItemsPanelState& st, const ecs::DefinitionType* one) {
    ecs::ItemsDoc& d = st.doc;
    ImGui::BeginChild("##items_list", ImVec2(250.0f, 0.0f), ImGuiChildFlags_Borders);
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##filter", "Filter", st.filter, sizeof st.filter);
    if (one) {
        if (one->whole && !d.entries.empty() && ImGui::Button((std::string("+ ") + one->word).c_str())) add_part(st, *one);
    } else {
        draw_add_buttons(st);
    }
    const bool has_sel = !d.entries.empty();
    ImGui::BeginDisabled(!has_sel);
    if (ImGui::Button("Duplicate") && has_sel) {
        ecs::ItemsDoc::Entry e = d.entries[st.selected];
        e.set_id(unique_id(d, e.id() + "_copy"));
        d.insert(static_cast<size_t>(++st.selected), std::move(e));
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete") && has_sel) {
        d.erase(static_cast<size_t>(st.selected));
        st.selected = std::max(0, st.selected - 1);
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##up", ImGuiDir_Up) && has_sel && st.selected > 0) {
        d.swap(static_cast<size_t>(st.selected - 1), static_cast<size_t>(st.selected));
        --st.selected;
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##down", ImGuiDir_Down) && has_sel && st.selected + 1 < static_cast<int>(d.entries.size())) {
        d.swap(static_cast<size_t>(st.selected), static_cast<size_t>(st.selected + 1));
        ++st.selected;
    }
    ImGui::EndDisabled();
    ImGui::Separator();
    std::string f = st.filter;
    std::transform(f.begin(), f.end(), f.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (size_t i = 0; i < d.entries.size(); ++i) {
        const auto& e = d.entries[i];
        std::string label = e.name().empty() ? e.id() : e.name();
        if (!f.empty()) {
            std::string hay = label + " " + e.id();
            std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (hay.find(f) == std::string::npos) continue;
        }
        ImGui::PushID(static_cast<int>(i));
        const bool clash = id_clashes(d, i);
        if (clash) ImGui::PushStyleColor(ImGuiCol_Text, kRed);
        const std::string row = (one ? std::string() : "[" + std::string(e.type().word) + "] ") + label;
        if (ImGui::Selectable(row.c_str(), st.selected == static_cast<int>(i))) st.selected = static_cast<int>(i);
        if (clash) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s%s", e.id().c_str(), clash ? "  (id empty or used twice)" : "");
        ImGui::PopID();
    }
    ImGui::EndChild();
}

}  // namespace

void draw_items_panel(bool& open, ItemsPanelState& st, DocumentFile* doc) {
    ImGui::SetNextWindowSize(ImVec2(760.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Items", &open)) { ImGui::End(); return; }
    if (doc) draw_document_bar(*doc, "items file");
    ecs::ItemsDoc& d = st.doc;
    const std::filesystem::path file = doc ? ecs::path_of(doc->path) : std::filesystem::path();
    const ecs::DefinitionType*  one  = ecs::definition_type_of(file);
    // The names a field can choose from: read again now and then, and after a change here.
    if (const double now = ImGui::GetTime(); st.names_at < 0.0 || now > st.names_at + 1.0) {
        st.names    = ecs::DefinitionNames(&st.doc);
        st.names_at = now;
    }
    if (d.entries.empty()) st.selected = 0;
    else st.selected = std::clamp(st.selected, 0, static_cast<int>(d.entries.size()) - 1);

    if (doc && ecs::is_items_file(file)) {
        ImGui::BeginDisabled(doc->dirty);
        if (ImGui::Button("Split into single files")) st.split_requested = true;
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(doc->dirty ? "Save it first." : "Every item, weapon, ability ... gets a file of its own.\nThis file is kept as .items.bak.");
    }
    if (!one || one->whole || d.entries.size() > 1) {
        draw_list(st, one);
        ImGui::SameLine();
    }

    // ---- the selected one --------------------------------------------------
    ImGui::BeginChild("##items_form", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    if (d.entries.empty()) {
        if (!one) ImGui::TextDisabled("Nothing in this file yet. Add something with + New...");
        else {
            ImGui::TextDisabled("Nothing in this file reads as `%s <id>` ... `end`.", one->word);
            if (ImGui::Button("Write a new one")) add_text(st, ecs::new_definition_text(*one, ecs::id_for_file(file)));
        }
    } else {
        auto& e = d.entries[st.selected];
        ImGui::PushID(st.selected);
        ImGui::PushItemWidth(-150.0f);
        ImGui::Checkbox("as text", &st.as_text);
        ImGui::SetItemTooltip("The block as it is in the file. Its words are in docs/systems:\nWEAPONS_AND_GEAR, ABILITIES, STATUSES_AND_PERKS, MELEE, EFFECTS.");
        if (!e.now) ImGui::TextColored(kWarn, "It does not read as a %s: it needs `%s <id>` ... `end`.", e.type().label, e.type().word);
        if (st.as_text || !e.now) {
            std::string text = e.text;
            if (input_multiline("##text", text, ImVec2(-1.0f, ImGui::GetTextLineHeight() * 24.0f))) {
                if (!text.empty() && text.back() != '\n') text += "\n";
                e.set_text(text);
                st.names_at = -1.0;
            }
        } else {
            std::string id = e.id();
            if (input_text("id", id)) {
                for (char& c : id) if (std::isspace(static_cast<unsigned char>(c))) c = '_';
                if (!id.empty()) e.set_id(id);
                st.names_at = -1.0;
            }
            if (draw_definition_form(e.type().fields(), e.now.get(), st.names)) {
                e.edited();
                st.names_at = -1.0;
            }
            if (e.is("weapon")) draw_weapon_sum(e.as<ecs::WeaponDef>());
        }
        if (e.now) {
            const auto missing = ecs::missing_names(e.type(), e.now.get(), st.names);
            for (const std::string& m : missing) ImGui::TextColored(kRed, "Not there: %s", m.c_str());
        }
        ImGui::PopItemWidth();
        if (id_clashes(d, static_cast<size_t>(st.selected)))
            ImGui::TextColored(kRed, "The id is empty or used by another entry in this file.");
        if (one && !one->whole && !e.id().empty()) {
            std::string name = ecs::shown_path(file.filename());
            if (name != ecs::file_name_for_id(e.id()) + one->ending)
                ImGui::TextDisabled("The file stays %s: the id is what counts, not the name of the file.", name.c_str());
            if (d.entries.size() > 1)
                ImGui::TextColored(kWarn, "This file should hold one %s only.", one->word);
        }
        ImGui::PopID();
    }
    ImGui::Separator();
    ImGui::TextDisabled("Saving changes only the lines that say something else now. Comments stay.");
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace schizo::editor
