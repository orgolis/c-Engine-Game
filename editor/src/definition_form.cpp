#include "definition_form.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace schizo::editor {

bool input_text(const char* label, std::string& s, const char* hint) {
    auto grow = [](ImGuiInputTextCallbackData* data) -> int {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* str = static_cast<std::string*>(data->UserData);
            str->resize(static_cast<std::size_t>(data->BufTextLen));
            data->Buf = str->data();
        }
        return 0;
    };
    return ImGui::InputTextWithHint(label, hint, s.data(), s.capacity() + 1, ImGuiInputTextFlags_CallbackResize, grow, &s);
}

namespace {

using def::Field;
using def::Fields;

const ImVec4 kRed{1.0f, 0.45f, 0.4f, 1.0f};

/// What the whole form shares.
struct Form {
    ecs::DefinitionNames& names;
    const void* moveset = nullptr;    // the one its moves are of
};

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// The files of the project a field of this kind can name, read when its list opens.
const std::set<std::string>& project_files(const std::string& kind, bool again) {
    static std::map<std::string, std::set<std::string>> found;
    std::set<std::string>& out = found[kind];
    if (!again) return out;
    out.clear();
    const std::vector<const char*> endings = kind == "image" ? std::vector<const char*>{".png", ".jpg", ".jpeg", ".tga", ".bmp", ".webp"}
                                           : kind == "model" ? std::vector<const char*>{".glb", ".gltf", ".fbx", ".obj"}
                                           : kind == "sound" ? std::vector<const char*>{".wav", ".mp3", ".flac"}
                                           : kind == "scene" ? std::vector<const char*>{".scene"} : std::vector<const char*>{".prefab"};
    std::error_code ec, one;
    for (const char* folder : {"assets", "scenes"}) {
        if (folder == std::string("scenes") && kind != "scene") continue;
        for (std::filesystem::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string e = ecs::lower_ending(it->path());
            if (std::any_of(endings.begin(), endings.end(), [&](const char* x) { return e == x; }) && it->is_regular_file(one)) out.insert(ecs::shown_path(it->path()));
        }
    }
    return out;
}

/// The name of another thing: chosen from what there is.
bool name_combo(Form& form, const char* label, std::string& s, const Field& f) {
    const std::string kind = f.names_a;
    const bool file = kind == "image" || kind == "model" || kind == "prefab" || kind == "scene" || kind == "sound";
    const bool only_these = kind == "move" || ecs::DefinitionNames::is_type(kind);
    const bool wrong = form.names.missing(kind, s, form.moveset) || (f.needed && s.empty());
    const std::string shown = !s.empty() ? s : f.needed ? std::string("(choose: ") + f.name + ")" : f.none_text ? f.none_text : "(none)";
    if (wrong) ImGui::PushStyleColor(ImGuiCol_Text, kRed);
    const bool open = ImGui::BeginCombo(label, shown.c_str(), ImGuiComboFlags_HeightLarge);
    if (wrong) ImGui::PopStyleColor();
    if (!open) {
        if (wrong && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", s.empty() ? "Not saved until something is chosen." : file ? "There is no such file in the project." : ("There is no " + kind + " with this id.").c_str());
        return false;
    }
    static std::string search;          // one list is open at a time
    const bool appearing = ImGui::IsWindowAppearing();
    if (appearing) { search.clear(); ImGui::SetKeyboardFocusHere(); }
    ImGui::SetNextItemWidth(-1.0f);
    input_text("##search", search, only_these || file ? "Search" : "Search, or a new word");
    bool changed = false;
    auto choice = [&](const std::string& name, const char* text) {
        if (!ImGui::Selectable(text, s == name)) return;
        changed = s != name;
        s = name;
    };
    const std::string like = lower(search);
    if (!f.needed && like.empty()) choice("", f.none_text ? f.none_text : "(none)");
    const std::set<std::string>& all = file ? project_files(kind, appearing) : form.names.of(kind, form.moveset);
    bool there = false, any = false;
    for (const std::string& name : all) {
        there = there || name == search;
        if (!like.empty() && lower(name).find(like) == std::string::npos) continue;
        any = true;
        ImGui::PushID(name.c_str());
        choice(name, name.c_str());
        ImGui::PopID();
    }
    if (!only_these && !file && !search.empty() && !there) {
        std::string word = search;
        for (char& c : word) if (std::isspace(static_cast<unsigned char>(c))) c = '_';
        choice(word, ("Use \"" + word + "\"").c_str());
        any = true;
    }
    if (!any) ImGui::TextDisabled(all.empty() ? "There is none yet." : "None is called that.");
    ImGui::EndCombo();
    return changed;
}

std::string number_format(const Field& f, float v) {
    if (f.zero_text && v == 0.0f) return f.zero_text;
    std::string s = f.type == Field::Type::Whole ? "%d" : f.step > 0.0f && f.step < 0.05f ? "%.3f" : "%.2f";
    for (const char* u = f.unit_text; *u; ++u) {
        if (u == f.unit_text) s += " ";
        s += *u;
        if (*u == '%') s += '%';
    }
    return s;
}

const char* label_of(const def::Choice& c) { return c.label && *c.label ? c.label : c.word; }

bool draw_list(Form& form, const Field& f, void* thing);

/// One value with its label. `inside`: one of several in a row, the label is its hint.
bool draw_value(Form& form, const Fields& F, std::size_t i, void* thing, bool inside) {
    const Field& f = F.all[i];
    void* p = f.at ? f.at(thing) : nullptr;
    const std::string label = (inside ? "##" : "") + std::string(f.name) + (inside ? "" : "##") + std::to_string(i);
    const char* l = label.c_str();
    const bool set_elsewhere = F.worked_out && F.worked_out(thing, f);
    bool changed = false;
    ImGui::BeginDisabled(set_elsewhere);
    switch (f.type) {
        case Field::Type::Number: {
            float& v = *static_cast<float*>(p);
            changed = ImGui::DragFloat(l, &v, f.step > 0.0f ? f.step : 0.1f, f.low, f.high, number_format(f, v).c_str());
            break;
        }
        case Field::Type::Whole: {
            int& v = *static_cast<int*>(p);
            if (f.special_word) {
                bool special = v == f.special;
                if (ImGui::Checkbox((std::string(f.special_word) + "##" + label).c_str(), &special)) { v = special ? f.special : static_cast<int>(f.low); changed = true; }
                if (special) break;
                ImGui::SameLine();
                ImGui::SetNextItemWidth(ImGui::CalcItemWidth() * 0.5f);
            }
            if (ImGui::DragInt(l, &v, f.step > 0.0f ? f.step : 0.1f, static_cast<int>(f.low), static_cast<int>(f.high), number_format(f, static_cast<float>(v)).c_str())) changed = true;
            break;
        }
        case Field::Type::Switch: changed = ImGui::Checkbox(l, static_cast<bool*>(p)); break;
        case Field::Type::Text:
        case Field::Type::Word: {
            std::string s = def::get_string(f, thing);
            if (f.names_a) changed = name_combo(form, l, s, f);
            else if (!f.choices.empty()) {
                const auto at = std::find_if(f.choices.begin(), f.choices.end(), [&](const def::Choice& c) { return s == c.word; });
                if (ImGui::BeginCombo(l, at != f.choices.end() ? label_of(*at) : s.c_str())) {
                    for (const def::Choice& c : f.choices)
                        if (ImGui::Selectable(label_of(c), s == c.word)) { changed = s != c.word; s = c.word; }
                    ImGui::EndCombo();
                }
            } else {
                changed = input_text(l, s);
                if (f.type == Field::Type::Word) for (char& c : s) if (std::isspace(static_cast<unsigned char>(c))) c = '_';
            }
            if (changed) def::set_string(f, thing, s);
            break;
        }
        case Field::Type::Choice: {
            const int v = def::get_choice(f, p);
            const char* none = "(by itself)";
            if (ImGui::BeginCombo(l, v >= 0 && v < static_cast<int>(f.choices.size()) ? label_of(f.choices[static_cast<std::size_t>(v)]) : none)) {
                for (int c = f.unknown < 0 ? f.unknown : 0; c < static_cast<int>(f.choices.size()); ++c)
                    if (ImGui::Selectable(c < 0 ? none : label_of(f.choices[static_cast<std::size_t>(c)]), c == v)) { changed = c != v; def::set_choice(f, p, c); }
                ImGui::EndCombo();
            }
            break;
        }
        case Field::Type::Vector:
            changed = f.is_color ? ImGui::ColorEdit3(l, static_cast<float*>(p), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)
                                 : ImGui::DragFloat3(l, static_cast<float*>(p), f.step > 0.0f ? f.step : 0.1f, f.low, f.high, number_format(f, 1.0f).c_str());
            break;
        case Field::Type::Color:
            changed = ImGui::ColorEdit4(l, static_cast<float*>(p), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
            break;
        case Field::Type::Colors: {
            std::vector<glm::vec4> all = f.get_colors(thing);
            for (std::size_t c = 0; c < all.size(); ++c) {
                ImGui::PushID(static_cast<int>(c));
                changed |= ImGui::ColorEdit4("##to", &all[c].x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                ImGui::SameLine();
                const bool out = ImGui::SmallButton("x");
                ImGui::SameLine();
                ImGui::TextUnformatted(f.name);
                ImGui::PopID();
                if (out) { all.erase(all.begin() + static_cast<std::ptrdiff_t>(c--)); changed = true; }
            }
            if (all.size() < 6 && ImGui::SmallButton("Add colour")) { all.push_back(all.empty() ? glm::vec4(1.0f, 1.0f, 1.0f, 0.0f) : all.back()); changed = true; }
            if (changed) f.set_colors(thing, all);
            break;
        }
        case Field::Type::Struct:
        case Field::Type::List: break;
    }
    ImGui::EndDisabled();
    if (changed && f.also && (f.type != Field::Type::Switch || *static_cast<const bool*>(p) == f.on)) f.also(thing);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        std::string tip = inside ? f.name : "";
        for (const std::string& more : {std::string(f.hint_text), set_elsewhere ? std::string("One of its ratings sets it.") : std::string()})
            if (!more.empty()) tip += (tip.empty() ? "" : "\n") + more;
        if (!tip.empty()) ImGui::SetTooltip("%s", tip.c_str());
    }
    return changed;
}

bool is_there(const Field& f, const void* thing, int word) { return !f.hidden && (!f.here || f.here(thing, word)); }

/// All of these fields, under each other.
bool draw_fields(Form& form, const Fields& F, std::size_t first, std::size_t end, void* thing, const void* fresh, int word) {
    bool changed = false;
    for (std::size_t i = first; i < end; ++i) {
        const Field& f = F.all[i];
        if (!is_there(f, thing, word)) continue;
        ImGui::PushID(static_cast<int>(i));
        if (f.type == Field::Type::List) changed |= draw_list(form, f, thing);
        else if (f.type == Field::Type::Struct) {
            const Fields& S = f.of();
            const def::Value new_one(S);
            changed |= draw_fields(form, S, 0, S.all.size(), f.at(thing), new_one.get(), word);
        }
        // One that does not matter now is shown all the same when the file says something of it.
        else if (!f.shown || f.shown(thing) || def::detail::value_text(f, thing) != def::detail::value_text(f, fresh)) {
            // Colours that follow from others go on doing so.
            const auto colors = f.type == Field::Type::Colors ? F.all.end() : std::find_if(F.all.begin(), F.all.end(), [](const Field& c) { return c.type == Field::Type::Colors; });
            const bool follow = colors != F.all.end() && colors->get_colors(thing).empty();
            if (draw_value(form, F, i, thing, false)) {
                changed = true;
                if (follow) colors->set_colors(thing, {});
            }
        }
        ImGui::PopID();
    }
    return changed;
}

/// The fields under their headings, in the order of the description.
bool draw_sections(Form& form, const Fields& F, void* thing, const void* fresh, int word) {
    std::vector<const char*> headings;
    for (const Field& f : F.all)
        if (std::none_of(headings.begin(), headings.end(), [&](const char* h) { return h == f.section || (h && f.section && std::strcmp(h, f.section) == 0); })) headings.push_back(f.section);
    std::stable_partition(headings.begin(), headings.end(), [](const char* h) { return h == nullptr; });
    const auto under = [](const Field& f, const char* h) { return h == f.section || (h && f.section && std::strcmp(h, f.section) == 0); };
    bool changed = false;
    for (const char* h : headings) {
        bool any = false, set = false;
        for (const Field& f : F.all) {
            if (!under(f, h) || !is_there(f, thing, word)) continue;
            const bool says = f.type == Field::Type::List ? f.list.size(f.at(thing)) > 0
                            : f.type == Field::Type::Colors ? !f.get_colors(thing).empty()
                            : def::detail::value_text(f, thing) != def::detail::value_text(f, fresh);
            any = any || says || !f.shown || f.shown(thing);
            set = set || says;
        }
        if (!any) continue;
        // Open at first where the file says something.
        if (h && !ImGui::TreeNodeEx(h, set ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None)) continue;
        for (std::size_t i = 0; i < F.all.size(); ++i)
            if (under(F.all[i], h)) changed |= draw_fields(form, F, i, i + 1, thing, fresh, word);
        if (h) ImGui::TreePop();
    }
    return changed;
}

/// What the line of a thing in a list says: `attack light2`.
std::string title_of(const def::List& l, const void* one, int word) {
    const Fields& One = l.of();
    std::string s = !l.labels.empty() ? l.labels[static_cast<std::size_t>(word)] : l.words.empty() ? "" : l.words[static_cast<std::size_t>(word)];
    for (std::size_t i = 0, shown = 0; i < One.all.size() && One.all[i].line[0] == '\0' && shown < 2; ++i) {
        const Field& f = One.all[i];
        if (!is_there(f, one, word) || f.type == Field::Type::Struct) continue;
        const std::string v = def::detail::value_text(f, one);
        if (!v.empty()) { s += (s.empty() ? "" : " ") + v; ++shown; }
    }
    return s;
}

/// Several things of a kind.
bool draw_list(Form& form, const Field& f, void* thing) {
    const def::List& l = f.list;
    void* list = f.at(thing);
    bool changed = false;
    enum class Do { Nothing, Remove, Up, Down } todo = Do::Nothing;
    std::size_t which = 0;
    auto buttons = [&](std::size_t i) {
        if (ImGui::SmallButton("x")) { todo = Do::Remove; which = i; }
        ImGui::SetItemTooltip("Remove");
        ImGui::SameLine();
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##up", ImGuiDir_Up)) { todo = Do::Up; which = i; }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == l.size(list));
        if (ImGui::ArrowButton("##down", ImGuiDir_Down)) { todo = Do::Down; which = i; }
        ImGui::EndDisabled();
    };
    for (std::size_t i = 0; i < l.size(list); ++i) {
        void* one = l.at(list, i);
        ImGui::PushID(static_cast<int>(i));
        if (!l.of) {
            Field word;
            word.name      = f.name;
            word.names_a   = f.names_a;
            word.needed    = true;
            ImGui::SetNextItemWidth(ImGui::CalcItemWidth() * 0.7f);
            changed |= name_combo(form, "##word", *static_cast<std::string*>(one), word);
            ImGui::SameLine();
            buttons(i);
            ImGui::PopID();
            continue;
        }
        const Fields& One = l.of();
        const std::size_t heads = def::detail::head_end(One);
        const int w = def::detail::which_word(l, one);
        const bool in_a_row = heads == One.all.size() && heads <= 5 && std::none_of(One.all.begin(), One.all.end(), [](const Field& x) { return x.type == Field::Type::Struct; });
        auto choose_word = [&] {
            if (l.words.size() < 2 || !ImGui::BeginCombo("##kind", l.labels.empty() ? l.words[static_cast<std::size_t>(w)] : l.labels[static_cast<std::size_t>(w)])) return;
            for (std::size_t k = 0; k < l.words.size(); ++k)
                if (ImGui::Selectable(l.labels.empty() ? l.words[k] : l.labels[k], static_cast<int>(k) == w) && static_cast<int>(k) != w) { l.begin(one, static_cast<int>(k)); changed = true; }
            ImGui::EndCombo();
        };
        if (in_a_row) {
            const float width = ImGui::CalcItemWidth() / static_cast<float>(heads + (l.words.size() > 1 ? 1 : 0));
            if (l.words.size() > 1) { ImGui::SetNextItemWidth(width * 0.8f); choose_word(); ImGui::SameLine(); }
            for (std::size_t h = 0; h < heads; ++h) {
                if (!is_there(One.all[h], one, w)) continue;
                ImGui::SetNextItemWidth(width);
                changed |= draw_value(form, One, h, one, true);
                ImGui::SameLine();
            }
            buttons(i);
        } else {
            const bool open = ImGui::TreeNodeEx("##one", ImGuiTreeNodeFlags_AllowOverlap | (l.size(list) == 1 ? ImGuiTreeNodeFlags_DefaultOpen : 0), "%s", (title_of(l, one, w) + " ").c_str());
            ImGui::SameLine();
            buttons(i);
            if (open) {
                def::Value fresh(One);
                if (l.begin) l.begin(fresh.get(), w);
                if (One.finish) One.finish(fresh.get());
                choose_word();
                changed |= draw_sections(form, One, one, fresh.get(), def::detail::which_word(l, one));
                ImGui::TreePop();
            }
        }
        ImGui::PopID();
    }
    if (todo == Do::Remove) l.erase(list, which);
    if (todo == Do::Up)     l.swap(list, which, which - 1);
    if (todo == Do::Down)   l.swap(list, which, which + 1);
    changed |= todo != Do::Nothing;

    auto add = [&](int word) {
        void* one = l.insert(list, l.size(list));
        if (l.begin) l.begin(one, word);
        if (l.of && l.of().finish) l.of().finish(one);
        changed = true;
    };
    if (ImGui::SmallButton((std::string("Add ") + f.name).c_str())) {
        if (l.words.size() > 1) ImGui::OpenPopup("##add");
        else                    add(0);
    }
    if (*f.hint_text) ImGui::SetItemTooltip("%s", f.hint_text);
    if (ImGui::BeginPopup("##add")) {
        for (std::size_t k = 0; k < l.words.size(); ++k)
            if (ImGui::MenuItem(l.labels.empty() ? l.words[k] : l.labels[k])) add(static_cast<int>(k));
        ImGui::EndPopup();
    }
    return changed;
}

}  // namespace

ecs::DefinitionNames& project_names() {
    static ecs::DefinitionNames names;
    static double at = -1.0;
    if (const double now = ImGui::GetTime(); at < 0.0 || now > at + 1.0) {
        names = {};
        at    = now;
    }
    return names;
}

bool definition_combo(const char* label, const char* kind, std::string& id, ecs::DefinitionNames& names, const char* none) {
    Field f;
    f.names(kind, none);
    Form form{names};
    return name_combo(form, label, id, f);
}

bool draw_definition_form(const Fields& fields, void* thing, ecs::DefinitionNames& names) {
    Form form{names, std::strcmp(fields.word, "moveset") == 0 ? thing : nullptr};
    const def::Value fresh = def::detail::new_like(fields, thing);
    if (!draw_sections(form, fields, thing, fresh.get(), 0)) return false;
    if (fields.finish) fields.finish(thing);      // what follows from other values of it
    return true;
}

}  // namespace schizo::editor
