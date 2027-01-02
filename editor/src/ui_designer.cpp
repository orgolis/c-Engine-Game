#include "ui_designer.h"

#include "asset_path_util.h"        // utf8_path
#include "editor_state.h"
#include "game_texts.h"
#include "number_field.h"
#include "open_documents.h"
#include "play_goods.h"             // own_screen
#include "play_ui.h"
#include "ui/ui_document.h"
#include "ui/ui_source.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace ed = schizo::editor;
using schizo::ui::UiRect;
using schizo::ui::UiSource;

namespace schizo::editor {

struct UiDesignerView {
    UiSource                            source;
    std::string                         of;          // the text `source` is made of
    std::unique_ptr<schizo::ui::UiDocument> doc;     // the picture
    std::string                         drawn;       // what it is a picture of
    std::vector<int>                    picked;      // lines
    std::vector<std::string>            back, forth; // whole texts: a screen is a few kilobytes
    std::string                         settled;     // the text after the last finished step
    bool                                started = false;

    int   screen   = 0;
    float zoom     = 0.0f;       // 0: as large as fits
    bool  grid     = true;
    bool  examples = true;
    bool  hidden   = true;       // what is hidden at first is drawn as well

    enum class Drag { None, Move, Size, Box } drag = Drag::None;
    int                 handle = 0;
    ImVec2              from{};
    bool                moved = false;
    bool                was_picked = false;          // a click on what is picked already goes to what lies under it
    std::vector<UiRect> starts;
    float               guide_x = -1.0f, guide_y = -1.0f;
    ImVec2              scroll{};

    std::string              new_name = "menu";
    std::vector<std::string> files;                  // the project's, from its folder
    bool                     files_read = false;
    double                   looked = 0.0;           // at the file on the disk
    fs::file_time_type       written{};
};

std::string starter_ui_text() {
    return "ui modal layer=20\n"
           "panel  id=dim   anchor=fill color=0,0,0,0.6\n"
           "label  id=title anchor=center x=0 y=-180 w=700 h=80 text=\"Title\" size=56 align=center bold=1\n"
           "button id=start anchor=center x=0 y=-20 w=380 h=64 text=\"Start\" size=26 radius=8\n"
           "button id=close anchor=center x=0 y=70 w=380 h=64 text=\"Close\" size=26 radius=8 does=close\n";
}

namespace {

// ---- what can be set about an element ---------------------------------------

struct Prop {
    const char* key;
    const char* name;
    char        type;              // t text, n number, w whole number, c colour, f yes or no, o one of `words`, b a live value, d what it does
    const char* normal;            // as it is when the line does not say
    const char* tip   = nullptr;
    const char* words = nullptr;   // "left center right"
};

constexpr Prop kLooksOfBox[] = {
    {"radius", "Corner radius", 'n', "4"},
    {"border", "Outline", 'c', "0,0,0,0"},
    {"border_width", "Outline width", 'n', "2", "Seen once the outline has a colour"},
};
constexpr Prop kPanel[] = {
    {"color", "Colour", 'c', "0,0,0,0.5"},
    {"shadow", "Soft shadow", 'f', "0"},
};
constexpr Prop kLabel[] = {
    {"text", "Text", 't', "", "Words, and live values in braces: {player.ammo}"},
    {"size", "Size", 'n', "22"},
    {"align", "Align", 'o', "left", nullptr, "left center right"},
    {"color", "Colour", 'c', "1,1,1,1"},
    {"bold", "Bold", 'f', "0"},
    {"shadow", "Shadow", 'f', "0", "Dark under the letters: it reads over the game"},
    {"wrap", "Several lines", 'f', "0", "Goes on in the next line where the box ends"},
};
constexpr Prop kButton[] = {
    {"text", "Text", 't', ""},
    {"does", "Does", 'd', "", "What a click does by itself. Without it, the node On UI Button hears the click"},
    {"size", "Size", 'n', "24"},
    {"color", "Colour", 'c', "0.2,0.22,0.28,0.95"},
    {"hover", "Hover colour", 'c', "0.3,0.34,0.42,0.95"},
    {"text_color", "Text colour", 'c', "1,1,1,1"},
    {"border_hover", "Hover outline", 'c', "0,0,0,0"},
    {"bold", "Bold", 'f', "0"},
    {"shadow", "Shadow", 'f', "0", "Dark under the letters"},
    {"enabled", "Works while", 'b', "", "Grey unless this value is above 0"},
    {"name", "Said aloud as", 't', "", "For players who have menus read to them: what this is, when its text does not say it (\"x\")"},
};
constexpr Prop kBar[] = {
    {"bind", "Shows", 'b', "", "player.Health, or any other live value"},
    {"max", "Full at", 'n', "0", "0: at the value's own maximum"},
    {"value", "Filled at first", 'n', "1", "0 to 1, as long as it shows nothing"},
    {"color", "Colour", 'c', "0.85,0.2,0.2,1"},
    {"bg", "Behind it", 'c', "0,0,0,0.6"},
};
constexpr Prop kSlots[] = {
    {"bind", "Shows", 'b', "", "player.inventory, player.weapons, player.abilities ..."},
    {"cols", "Columns", 'w', "6"},
    {"rows", "Rows", 'w', "4"},
    {"pages", "Pages", 'w', "1"},
    {"size", "Text size", 'n', "18"},
    {"color", "Cell", 'c', "0.12,0.14,0.19,0.92"},
    {"hover", "Cell under the mouse", 'c', "0.2,0.24,0.32,0.95"},
    {"selected", "Picked cell", 'c', "0.32,0.42,0.62,0.98"},
    {"frame", "Frame of a marked cell", 'c', "1,0.78,0.3,0.95"},
    {"hover_preview", "The mouse picks", 'f', "0", "What the mouse is over counts as picked"},
    {"name", "Said aloud as", 't', "", "For players who have menus read to them: what this is, when its text does not say it (\"x\")"},
};
constexpr Prop kList[] = {
    {"bind", "Shows", 'b', "", "shop.goods, player.quests ... Without one it shows the lines below"},
    {"columns", "Columns", 't', "", "name=For sale; count=:80:right; detail=Price:110:right"},
    {"does", "A click does", 'd', "", "For example buy"},
    {"row", "Line height", 'n', "44"},
    {"size", "Text size", 'n', "20"},
    {"first", "One is always picked", 'f', "0"},
    {"color", "Colour", 'c', "0.05,0.07,0.1,0.6"},
    {"stripe", "Every second line", 'c', "1,1,1,0.035"},
    {"hover", "Line under the mouse", 'c', "0.2,0.24,0.32,0.95"},
    {"selected", "Picked line", 'c', "0.32,0.42,0.62,0.98"},
    {"text_color", "Text colour", 'c', "1,1,1,1"},
    {"head_color", "Column titles", 'c', "0.75,0.8,0.88,0.9"},
    {"bar_color", "Scroll bar", 'c', "1,1,1,0.3"},
    {"hover_preview", "The mouse picks", 'f', "0", "What the mouse is over counts as picked"},
    {"name", "Said aloud as", 't', "", "For players who have menus read to them: what this is, when its text does not say it (\"x\")"},
};
constexpr Prop kInput[] = {
    {"hint", "While empty", 't', "", "Stands there until somebody types"},
    {"text", "Text", 't', ""},
    {"bind", "Shows", 'b', "", "Until somebody types"},
    {"does", "Enter does", 'd', "", "For example say"},
    {"max", "Letters at most", 'w', "120"},
    {"size", "Size", 'n', "22"},
    {"numbers", "Digits only", 'f', "0"},
    {"focus", "Has the keyboard at once", 'f', "0"},
    {"keep", "Keeps its text", 'f', "0", "Enter does not empty it"},
    {"closes", "Enter closes the screen", 'f', "0"},
    {"color", "Colour", 'c', "0.02,0.03,0.045,0.9"},
    {"text_color", "Text colour", 'c', "1,1,1,1"},
    {"hint_color", "Hint colour", 'c', "0.6,0.65,0.72,0.8"},
    {"name", "Said aloud as", 't', "", "For players who have menus read to them: what this is, when its text does not say it (\"x\")"},
};
constexpr Prop kMap[] = {
    {"range", "Shows (m)", 't', "", "So many metres around the player, or: whole"},
    {"round", "Round", 'f', "0"},
    {"turn", "Turns with the player", 'f', "0"},
    {"names", "Names", 'f', "0"},
    {"icon", "Size of its marks", 'n', "22"},
    {"color", "Behind it", 'c', "0.07,0.09,0.12,0.92"},
};
constexpr Prop kTree[] = {
    {"bind", "Tree", 't', "", "The skills' `tree`"},
    {"click", "A click is heard as", 't', "learn_", "This and the skill's id"},
    {"node_w", "Box width", 'n', "170"},
    {"node_h", "Box height", 'n', "62"},
    {"size", "Text size", 'n', "18"},
    {"root", "Grows from", 'o', "bottom", nullptr, "bottom top"},
    {"color", "Box", 'c', "0.09,0.12,0.17,0.96"},
    {"learned", "Learned", 'c', "0.95,0.72,0.25,1"},
    {"open", "Can be learned", 'c', "0.55,0.85,1,1"},
    {"locked", "Locked", 'c', "0.4,0.43,0.5,1"},
};

struct Kind {
    const char* word;
    const char* name;
    const Prop* props;
    int         count;
    bool        box;               // it has kLooksOfBox too
    bool        needs_id;
    const char* fresh;             // a new one: its place is added
    float       w, h;
};

const Kind kKinds[] = {
    {"label",     "Text",        kLabel,  IM_ARRAYSIZE(kLabel),  false, false, "text=\"Text\" size=30 align=center", 320, 50},
    {"button",    "Button",      kButton, IM_ARRAYSIZE(kButton), true,  true,  "text=\"Button\" size=26 radius=8", 320, 64},
    {"panel",     "Box",         kPanel,  IM_ARRAYSIZE(kPanel),  true,  false, "color=0.05,0.07,0.1,0.85 radius=10", 600, 400},
    {"bar",       "Bar",         kBar,    IM_ARRAYSIZE(kBar),    true,  false, "bind=player.Health color=0.85,0.2,0.2,1", 360, 24},
    {"slots",     "Slots",       kSlots,  IM_ARRAYSIZE(kSlots),  true,  true,  "cols=6 rows=4 bind=player.inventory", 720, 420},
    {"list",      "List",        kList,   IM_ARRAYSIZE(kList),   true,  true,  "row=44 size=22 radius=8", 600, 400},
    {"input",     "Text field",  kInput,  IM_ARRAYSIZE(kInput),  true,  true,  "hint=\"Type here\" size=24 radius=6", 420, 52},
    {"map",       "Map",         kMap,    IM_ARRAYSIZE(kMap),    true,  false, "range=60 round=1", 260, 260},
    {"skilltree", "Skill tree",  kTree,   IM_ARRAYSIZE(kTree),   false, true,  "", 1000, 560},
};

const Kind* kind_of(const std::string& word) {
    for (const Kind& k : kKinds) if (word == k.word) return &k;
    return nullptr;
}

struct Screen { const char* name; float w, h; };
constexpr Screen kScreens[] = {{"16:9", 1920, 1080}, {"16:10", 1920, 1200}, {"21:9", 2560, 1080}, {"32:9", 3840, 1080}, {"4:3", 1440, 1080}, {"Steam Deck", 1280, 800}};

// The names of the engine's own screens; a project's file of that name takes the engine's place.
constexpr const char* kOwnScreens[] = {"shop", "crafting", "storage", "journal", "quest_hud", "talk", "map", "minimap", "build", "build_hud", "vehicle_hud",
                                       "race_hud", "factions", "players", "trade", "boards", "chat", "chat_input", "party_hud"};

constexpr const char* kLiveNumbers[] = {"player.Health", "player.Stamina", "player.Mana", "player.Shield", "player.ammo", "player.reserve", "player.reload",
                                        "player.level", "player.xp", "player.skill_points", "time", "flag."};
constexpr const char* kLiveWords[]   = {"player.weapon", "player.quest", "player.goals", "shop.name", "shop.money", "station"};
constexpr const char* kLiveSlots[]   = {"player.inventory", "player.weapons", "player.abilities", "player.known_abilities", "player.statuses", "player.equipped."};
constexpr const char* kLiveLists[]   = {"player.inventory", "player.quests", "player.recipes", "shop.goods", "shop.bag"};
constexpr const char* kDeeds[]       = {"close", "buy", "sell", "craft"};

// ---- small things -----------------------------------------------------------

bool edit_text(const char* label, const char* hint, std::string& s, ImGuiInputTextFlags flags = 0) {
    const auto grow = [](ImGuiInputTextCallbackData* data) {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* to = static_cast<std::string*>(data->UserData);
            to->resize(static_cast<std::size_t>(data->BufTextLen));
            data->Buf = to->data();
        }
        return 0;
    };
    return ImGui::InputTextWithHint(label, hint, s.data(), s.capacity() + 1, flags | ImGuiInputTextFlags_CallbackResize, grow, &s);
}

bool edit_lines(const char* label, std::string& s, const ImVec2& size) {
    const auto grow = [](ImGuiInputTextCallbackData* data) {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* to = static_cast<std::string*>(data->UserData);
            to->resize(static_cast<std::size_t>(data->BufTextLen));
            data->Buf = to->data();
        }
        return 0;
    };
    return ImGui::InputTextMultiline(label, s.data(), s.capacity() + 1, size, ImGuiInputTextFlags_CallbackResize, grow, &s);
}

void tip(const char* text) {
    if (text && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", text);
}

std::string read_file(const fs::path& p) {
    std::ifstream     f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool picked(const UiDesignerView& v, int line) { return std::find(v.picked.begin(), v.picked.end(), line) != v.picked.end(); }

/// How an element is called in the list: its id, else what stands on it.
std::string name_of(const UiSource& s, int line) {
    if (const auto id = s.get(line, "id"); id && !id->empty()) return *id;
    const std::string text = s.get_or(line, "text", "");
    return text.empty() ? "(no name)" : "\"" + text.substr(0, 28) + "\"";
}

bool fills(const UiSource& s, int line) { return s.get_or(line, "anchor", "top_left") == "fill"; }

// ---- examples for what only the running game knows ---------------------------

schizo::ui::UiValue example_value(const std::string& what, bool examples) {
    schizo::ui::UiValue v;
    v.found = true;
    if (!examples) {
        v.text  = "{" + what + "}";
        v.value = v.max = 1.0;
        return v;
    }
    const auto ends = [&](const char* e) { const std::size_t n = std::strlen(e); return what.size() >= n && what.compare(what.size() - n, n, e) == 0; };
    if (ends("name") || ends("weapon") || ends("station")) v.text = "Name";
    else if (ends("about") || ends("info") || ends("goals")) v.text = "What there is to say about it.";
    else if (ends("quest")) v.text = "A quest";
    else if (ends("money")) v.text = "250 gold";
    else if (ends("ammo")) v.value = 24, v.max = 30;
    else if (ends("reserve")) v.value = 90, v.max = 120;
    else if (ends("level")) v.value = 5, v.max = 20;
    else v.value = 75, v.max = 100;
    return v;
}

std::vector<schizo::ui::UiSlot> example_slots() {
    std::vector<schizo::ui::UiSlot> out;
    constexpr const char* names[] = {"Potion", "Iron", "Rope", "Lantern", "Bread", "Arrow"};
    for (int i = 0; i < 6; ++i) {
        schizo::ui::UiSlot s;
        s.name   = names[i];
        s.count  = (i * 7) % 12 + 1;
        s.detail = std::to_string(i * 5 + 5) + " gold";
        s.info   = "What there is to say about it.";
        s.tier   = i % 3;
        s.marked = i == 1;
        s.can    = true;
        s.id     = names[i];
        out.push_back(s);
    }
    return out;
}

std::vector<schizo::ui::UiTreeNode> example_tree() {
    std::vector<schizo::ui::UiTreeNode> out(5);
    constexpr const char* names[] = {"Strike", "Guard", "Dash", "Fire", "Ice"};
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i].id = out[i].name = names[i];
        out[i].about            = "What it does";
        out[i].state            = i == 0 ? 2 : i < 3 ? 1 : 0;
        if (i > 0) out[i].needs = {i < 3 ? 0 : static_cast<int>(i) - 2};
    }
    return out;
}

void make_picture(UiDesignerState& d) {
    UiDesignerView&   v   = *d.view;
    const std::string key = std::string(v.examples ? "e" : "-") + (v.hidden ? "h" : "-") + d.text;
    if (v.doc && v.drawn == key) return;
    v.drawn = key;
    v.doc   = schizo::ui::parse_ui_document(d.text);
    for (const auto& p : v.doc->placed) if (v.hidden) p.widget->visible = true;
    const bool examples = v.examples;
    for (auto& l : v.doc->lists) l.list->always_one = l.list->always_one || (examples && !l.source.empty());
    schizo::ui::refresh_ui_bindings(
        *v.doc, [examples](const std::string& what) { return example_value(what, examples); },
        [examples](const std::string&) { return examples ? example_slots() : std::vector<schizo::ui::UiSlot>{}; },
        [examples](const std::string&) { return examples ? example_tree() : std::vector<schizo::ui::UiTreeNode>{}; },
        examples ? game_texts().table() : schizo::ui::TextTable{});
}

// ---- changing it ------------------------------------------------------------

void changed(UiDesignerState& d) {
    d.text    = d.view->source.text();
    d.view->of = d.text;
}

/// What a drag or a word typed did is one step back.
void settle(UiDesignerState& d) {
    UiDesignerView& v = *d.view;
    if (d.text == v.settled) return;
    v.back.push_back(std::exchange(v.settled, d.text));
    if (v.back.size() > 200) v.back.erase(v.back.begin());
    v.forth.clear();
}

void step(UiDesignerState& d, std::vector<std::string>& from, std::vector<std::string>& to) {
    settle(d);
    if (from.empty()) return;
    to.push_back(d.text);
    d.text = d.view->settled = from.back();
    from.pop_back();
    d.view->source = UiSource(d.view->of = d.text);
    auto& p = d.view->picked;
    p.erase(std::remove_if(p.begin(), p.end(), [&](int l) { return !d.view->source.is_element(l); }), p.end());
}

/// Out of the screen's middle, so that the second one does not lie exactly on the first.
void add_element(UiDesignerState& d, const Kind& k, float w, float h) {
    UiDesignerView&   v    = *d.view;
    const std::string id   = v.source.free_id(k.word);
    int               at   = v.source.insert(-1, std::string(k.word) + " id=" + id + " anchor=center x=0 y=0 w=" + UiSource::written(k.w) + " h=" +
                                                     UiSource::written(k.h) + (*k.fresh ? " " : "") + k.fresh);
    const auto        taken = [&](const UiRect& r) {
        for (const int e : v.source.elements()) {
            const UiRect o = v.source.placed(e, w, h);
            if (e != at && std::fabs(o.x - r.x) < 1.0f && std::fabs(o.y - r.y) < 1.0f) return true;
        }
        return false;
    };
    UiRect r = v.source.placed(at, w, h);
    while (taken(r)) r.x += 30.0f, r.y += 30.0f;
    v.source.place(at, r, w, h);
    if (std::strcmp(k.word, "list") == 0) v.source.set_rows(at, {"First line", "Second line", "Third line"});
    v.picked = {at};
    changed(d);
}

void remove_picked(UiDesignerState& d) {
    UiDesignerView& v = *d.view;
    std::sort(v.picked.begin(), v.picked.end());
    for (std::size_t i = v.picked.size(); i-- > 0;) v.source.erase(v.picked[i]);
    v.picked.clear();
    changed(d);
}

std::string picked_text(const UiDesignerView& v) {
    std::vector<int> all = v.picked;
    std::sort(all.begin(), all.end());
    std::string out;
    for (const int l : all) {
        out += v.source.line(l) + "\n";
        for (const std::string& r : v.source.rows(l)) out += "row list=" + UiSource::quoted(v.source.get_or(l, "id", "")) + " text=\"" + r + "\"\n";
    }
    return out;
}

/// Lines from the clipboard (or of what is doubled) as new elements, each with an id of its own.
void paste(UiDesignerState& d, const std::string& text, float w, float h) {
    UiDesignerView&  v = *d.view;
    const UiSource   from(text);
    std::vector<int> fresh;
    for (const int e : from.elements()) {
        int at = v.source.insert(-1, from.line(e));
        const std::string id = from.get_or(e, "id", "");
        if (!id.empty()) {
            v.source.lines();
            const std::string own = [&] {
                v.source.set(at, "id", "");                 // it does not count for itself
                return v.source.free_id(id);
            }();
            v.source.set(at, "id", own);
        }
        if (const auto rows = from.rows(e); !rows.empty()) v.source.set_rows(at, rows);
        if (!fills(v.source, at)) {
            UiRect r = v.source.placed(at, w, h);
            r.x += 20.0f, r.y += 20.0f;
            v.source.place(at, r, w, h);
        }
        fresh.push_back(at);
    }
    if (fresh.empty()) return;
    v.picked = fresh;
    changed(d);
}

void nudge(UiDesignerState& d, float dx, float dy, float w, float h) {
    UiDesignerView& v = *d.view;
    for (const int l : v.picked) {
        if (fills(v.source, l)) continue;
        UiRect r = v.source.placed(l, w, h);
        r.x += dx, r.y += dy;
        v.source.place(l, r, w, h);
    }
    changed(d);
}

/// One above the other in the file: what comes later lies on top.
void reorder(UiDesignerState& d, int line, int before) {
    UiDesignerView& v = *d.view;
    v.picked = {v.source.move(line, before)};
    changed(d);
}

enum class Line { Left, Centre, Right, Top, Middle, Bottom };
/// One element to the screen's edge, several to the edge of what they cover together.
void line_up(UiDesignerState& d, Line how, float w, float h) {
    UiDesignerView& v = *d.view;
    float x0 = 0.0f, y0 = 0.0f, x1 = w, y1 = h;
    if (v.picked.size() > 1) {
        x0 = y0 = 1e9f, x1 = y1 = -1e9f;
        for (const int l : v.picked) {
            const UiRect r = v.source.placed(l, w, h);
            x0 = std::min(x0, r.x), y0 = std::min(y0, r.y), x1 = std::max(x1, r.x + r.w), y1 = std::max(y1, r.y + r.h);
        }
    }
    for (const int l : v.picked) {
        if (fills(v.source, l)) continue;
        UiRect r = v.source.placed(l, w, h);
        switch (how) {
            case Line::Left:   r.x = x0; break;
            case Line::Centre: r.x = (x0 + x1 - r.w) * 0.5f; break;
            case Line::Right:  r.x = x1 - r.w; break;
            case Line::Top:    r.y = y0; break;
            case Line::Middle: r.y = (y0 + y1 - r.h) * 0.5f; break;
            case Line::Bottom: r.y = y1 - r.h; break;
        }
        v.source.place(l, r, w, h);
    }
    changed(d);
}

/// The same gap between them.
void spread(UiDesignerState& d, bool down, float w, float h) {
    UiDesignerView& v = *d.view;
    std::vector<std::pair<UiRect, int>> all;
    for (const int l : v.picked) if (!fills(v.source, l)) all.emplace_back(v.source.placed(l, w, h), l);
    if (all.size() < 3) return;
    const auto at   = [down](const UiRect& r) { return down ? r.y : r.x; };
    const auto size = [down](const UiRect& r) { return down ? r.h : r.w; };
    std::sort(all.begin(), all.end(), [&](const auto& a, const auto& b) { return at(a.first) < at(b.first); });
    float used = 0.0f;
    for (const auto& a : all) used += size(a.first);
    const float gap = (at(all.back().first) + size(all.back().first) - at(all.front().first) - used) / static_cast<float>(all.size() - 1);
    float       to  = at(all.front().first);
    for (auto& [r, l] : all) {
        (down ? r.y : r.x) = to;
        to += size(r) + gap;
        v.source.place(l, r, w, h);
    }
    changed(d);
}

// ---- the picture and the mouse ------------------------------------------------

/// The nearest edge or middle to hold on to: how far it is from one of `own`.
bool nearest(const std::vector<float>& own, const std::vector<float>& lines, float reach, float& by, float& at) {
    bool  found = false;
    float best  = reach;
    for (const float o : own)
        for (const float l : lines)
            if (const float d = std::fabs(l - o); d < best) best = d, by = l - o, at = l, found = true;
    return found;
}

void drag_to(UiDesignerState& d, ImVec2 by, float w, float h, float scale) {
    UiDesignerView&    v = *d.view;
    std::vector<float> xs{0.0f, w * 0.5f, w}, ys{0.0f, h * 0.5f, h};
    for (const int e : v.source.elements()) {
        if (picked(v, e)) continue;
        const UiRect r = v.source.placed(e, w, h);
        for (const float f : {0.0f, 0.5f, 1.0f}) xs.push_back(r.x + r.w * f), ys.push_back(r.y + r.h * f);
    }
    const bool  free  = ImGui::GetIO().KeyAlt;
    const float reach = 7.0f / scale;
    const auto  grid  = [&](float value, float start) { return v.grid && !free ? std::round(value / 10.0f) * 10.0f : std::fabs(value - start) < 0.5f ? start : std::round(value); };
    v.guide_x = v.guide_y = -1.0f;
    float snap = 0.0f;

    if (v.drag == UiDesignerView::Drag::Move) {
        UiRect all{1e9f, 1e9f, 0, 0};
        float  x1 = -1e9f, y1 = -1e9f;
        for (std::size_t i = 0; i < v.picked.size(); ++i) {
            if (fills(v.source, v.picked[i])) continue;
            const UiRect& r = v.starts[i];
            all.x = std::min(all.x, r.x), all.y = std::min(all.y, r.y), x1 = std::max(x1, r.x + r.w), y1 = std::max(y1, r.y + r.h);
        }
        if (x1 < all.x) return;
        all.w = x1 - all.x, all.h = y1 - all.y;
        if (ImGui::GetIO().KeyShift) (std::fabs(by.x) > std::fabs(by.y) ? by.y : by.x) = 0.0f;      // straight
        float nx = all.x + by.x, ny = all.y + by.y;
        if (by.x != 0.0f) {
            if (!free && nearest({nx, nx + all.w * 0.5f, nx + all.w}, xs, reach, snap, v.guide_x)) nx += snap;
            else nx = grid(nx, all.x);
        }
        if (by.y != 0.0f) {
            if (!free && nearest({ny, ny + all.h * 0.5f, ny + all.h}, ys, reach, snap, v.guide_y)) ny += snap;
            else ny = grid(ny, all.y);
        }
        for (std::size_t i = 0; i < v.picked.size(); ++i) {
            if (fills(v.source, v.picked[i])) continue;
            UiRect r = v.starts[i];
            r.x += nx - all.x, r.y += ny - all.y;
            v.source.place(v.picked[i], r, w, h);
        }
    } else if (v.drag == UiDesignerView::Drag::Size) {
        // Handles: 0 1 2 / 3 . 4 / 5 6 7
        const int  col = v.handle == 0 || v.handle == 3 || v.handle == 5 ? -1 : v.handle == 1 || v.handle == 6 ? 0 : 1;
        const int  row = v.handle < 3 ? -1 : v.handle < 5 ? 0 : 1;
        UiRect     r   = v.starts.front();
        float      x0 = r.x, x1 = r.x + r.w, y0 = r.y, y1 = r.y + r.h;
        const auto edge = [&](float& e, float start, float add, const std::vector<float>& lines, float& guide) {
            e = start + add;
            if (!free && nearest({e}, lines, reach, snap, guide)) e += snap;
            else e = grid(e, start);
        };
        if (col < 0) edge(x0, x0, by.x, xs, v.guide_x), x0 = std::min(x0, x1 - 4.0f);
        if (col > 0) edge(x1, x1, by.x, xs, v.guide_x), x1 = std::max(x1, x0 + 4.0f);
        if (row < 0) edge(y0, y0, by.y, ys, v.guide_y), y0 = std::min(y0, y1 - 4.0f);
        if (row > 0) edge(y1, y1, by.y, ys, v.guide_y), y1 = std::max(y1, y0 + 4.0f);
        v.source.place(v.picked.front(), {x0, y0, x1 - x0, y1 - y0}, w, h);
    }
    changed(d);
}

ImVec2 handle_at(const ImVec2& a, const ImVec2& b, int i) {
    const int col = i == 0 || i == 3 || i == 5 ? 0 : i == 1 || i == 6 ? 1 : 2, row = i < 3 ? 0 : i < 5 ? 1 : 2;
    return {a.x + (b.x - a.x) * 0.5f * static_cast<float>(col), a.y + (b.y - a.y) * 0.5f * static_cast<float>(row)};
}

/// The size of the screen in the file's own pixels (1920 x 1080 and wider or higher).
std::pair<float, float> reference_size(const Screen& s) {
    const float scale = std::min(s.w / 1920.0f, s.h / 1080.0f);
    return {s.w / scale, s.h / scale};
}

void draw_picture(UiDesignerState& d) {
    UiDesignerView& v          = *d.view;
    const Screen&   screen     = kScreens[v.screen];
    const auto [W, H]          = reference_size(screen);
    ImGui::BeginChild("##screen", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 room  = ImGui::GetContentRegionAvail();
    const float  fit   = std::max(0.05f, std::min((room.x - 24.0f) / W, (room.y - 24.0f) / H));
    const float  scale = v.zoom > 0.0f ? v.zoom : fit;
    const ImVec2 size(W * scale, H * scale);
    const ImVec2 all(std::max(room.x, size.x + 24.0f), std::max(room.y, size.y + 24.0f));
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const ImVec2 o(std::floor(start.x + (all.x - size.x) * 0.5f), std::floor(start.y + (all.y - size.y) * 0.5f));
    ImGui::InvisibleButton("##canvas", all, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonRight);
    const bool   over = ImGui::IsItemHovered();
    ImGuiIO&     io   = ImGui::GetIO();
    ImDrawList*  out  = ImGui::GetWindowDrawList();
    const auto   at   = [&](float x, float y) { return ImVec2(o.x + x * scale, o.y + y * scale); };
    const ImVec2 mouse((io.MousePos.x - o.x) / scale, (io.MousePos.y - o.y) / scale);

    // Something like a game behind it, so that what one can see through is seen.
    const ImVec2 end(o.x + size.x, o.y + size.y), middle(end.x, o.y + size.y * 0.55f);
    out->AddRectFilledMultiColor(o, middle, hud32(96, 122, 150), hud32(96, 122, 150), hud32(150, 164, 172), hud32(150, 164, 172));
    out->AddRectFilledMultiColor(ImVec2(o.x, middle.y), end, hud32(92, 98, 84), hud32(92, 98, 84), hud32(58, 62, 54), hud32(58, 62, 54));

    // ---- the mouse ----
    const auto hit_handle = [&]() -> int {
        if (v.picked.size() != 1) return -1;
        const UiRect r = v.source.placed(v.picked.front(), W, H);
        for (int i = 0; i < 8; ++i) {
            const ImVec2 p = handle_at(at(r.x, r.y), at(r.x + r.w, r.y + r.h), i);
            if (std::fabs(io.MousePos.x - p.x) <= 7.0f && std::fabs(io.MousePos.y - p.y) <= 7.0f) return i;
        }
        return -1;
    };
    const auto shown = [&](int l) { return v.hidden || !(v.source.get(l, "hidden") && v.source.get_or(l, "hidden", "0") != "0" && v.source.get_or(l, "hidden", "0") != "false"); };
    const auto under = [&](int below) {      // the topmost one under the mouse, or the next one under `below`
        const auto all_of = v.source.elements();
        int        found = -1;
        bool       past  = below < 0;
        for (std::size_t i = all_of.size(); i-- > 0;) {
            const UiRect r = v.source.placed(all_of[i], W, H);
            if (!shown(all_of[i]) || !r.contains(mouse.x, mouse.y)) continue;
            if (past) return all_of[i];
            if (found < 0) found = all_of[i];
            if (all_of[i] == below) past = true;
        }
        return found;
    };

    const int grip = over || v.drag == UiDesignerView::Drag::Size ? hit_handle() : -1;
    if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        v.from  = io.MousePos;
        v.moved = false;
        v.was_picked = false;
        if (grip >= 0) {
            v.drag   = UiDesignerView::Drag::Size;
            v.handle = grip;
        } else {
            const int  hit  = under(-1);
            const bool more = io.KeyCtrl || io.KeyShift;
            // What is picked already is moved also where something else lies on it.
            bool on_picked = false;
            for (const int l : v.picked) on_picked = on_picked || (!fills(v.source, l) && v.source.placed(l, W, H).contains(mouse.x, mouse.y));
            if (more && hit >= 0) {
                if (picked(v, hit)) v.picked.erase(std::find(v.picked.begin(), v.picked.end(), hit));
                else v.picked.push_back(hit);
            } else if (on_picked && !more) {
                v.was_picked = true;
            } else if (hit >= 0 && !fills(v.source, hit)) {
                v.picked = {hit};
            }
            const bool can_move = on_picked || (hit >= 0 && !fills(v.source, hit) && picked(v, hit));
            v.drag = can_move ? UiDesignerView::Drag::Move : UiDesignerView::Drag::Box;
        }
        v.starts.clear();
        for (const int l : v.picked) v.starts.push_back(v.source.placed(l, W, H));
    }
    if (v.drag != UiDesignerView::Drag::None) {
        const ImVec2 by(io.MousePos.x - v.from.x, io.MousePos.y - v.from.y);
        if (!v.moved && std::fabs(by.x) + std::fabs(by.y) > 4.0f) v.moved = true;
        if (v.moved && v.drag != UiDesignerView::Drag::Box) drag_to(d, ImVec2(by.x / scale, by.y / scale), W, H, scale);
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (v.drag == UiDesignerView::Drag::Box) {
                if (v.moved) {
                    const ImVec2 a((std::min(v.from.x, io.MousePos.x) - o.x) / scale, (std::min(v.from.y, io.MousePos.y) - o.y) / scale);
                    const ImVec2 b((std::max(v.from.x, io.MousePos.x) - o.x) / scale, (std::max(v.from.y, io.MousePos.y) - o.y) / scale);
                    if (!io.KeyCtrl && !io.KeyShift) v.picked.clear();
                    for (const int l : v.source.elements()) {
                        const UiRect r = v.source.placed(l, W, H);
                        if (shown(l) && !fills(v.source, l) && !picked(v, l) && r.x < b.x && r.x + r.w > a.x && r.y < b.y && r.y + r.h > a.y) v.picked.push_back(l);
                    }
                } else if (!io.KeyCtrl && !io.KeyShift) {
                    const int hit = under(-1);               // a background, or nothing: then the screen itself
                    if (hit >= 0 && !picked(v, hit)) v.picked = {hit};
                    else v.picked.clear();
                }
            } else if (v.drag == UiDesignerView::Drag::Move && !v.moved && v.was_picked) {
                if (const int next = under(v.picked.size() == 1 ? v.picked.front() : -1); next >= 0) v.picked = {next};
            }
            v.drag    = UiDesignerView::Drag::None;
            v.guide_x = v.guide_y = -1.0f;
        }
    }
    if (over && io.MouseWheel != 0.0f) {
        const float to = std::clamp(scale * std::pow(1.15f, io.MouseWheel), 0.1f, 4.0f);
        v.zoom         = to <= fit * 1.02f ? 0.0f : to;
        // What is under the mouse stays there.
        ImGui::SetScrollX(ImGui::GetScrollX() + mouse.x * (to - scale));
        ImGui::SetScrollY(ImGui::GetScrollY() + mouse.y * (to - scale));
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        ImGui::SetScrollX(ImGui::GetScrollX() - io.MouseDelta.x);
        ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
    }
    if (grip >= 0) {
        constexpr ImGuiMouseCursor cursors[] = {ImGuiMouseCursor_ResizeNWSE, ImGuiMouseCursor_ResizeNS, ImGuiMouseCursor_ResizeNESW, ImGuiMouseCursor_ResizeEW,
                                                ImGuiMouseCursor_ResizeEW, ImGuiMouseCursor_ResizeNESW, ImGuiMouseCursor_ResizeNS, ImGuiMouseCursor_ResizeNWSE};
        ImGui::SetMouseCursor(cursors[v.drag == UiDesignerView::Drag::Size ? v.handle : grip]);
    }

    // ---- what it looks like ----
    make_picture(d);
    v.doc->canvas.layout(size.x, size.y);
    for (auto& l : v.doc->lists) l.list->scale_hint = v.doc->canvas.scale();
    for (auto& g : v.doc->grids) g.grid->scale_hint = v.doc->canvas.scale();
    for (auto& t : v.doc->trees) t.view->scale_hint = v.doc->canvas.scale();
    for (auto& i : v.doc->inputs) i.input->scale_hint = v.doc->canvas.scale();
    out->PushClipRect(o, end, true);
    PlayUi::draw(v.doc->canvas.paint(), v.doc->canvas.scale(), out, o);
    for (const auto* m : v.doc->maps) {          // there is no world behind it here
        const ImVec2 a(o.x + m->rect.x, o.y + m->rect.y), b(a.x + m->rect.w, a.y + m->rect.h), c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
        if (m->round) out->AddCircleFilled(c, std::min(b.x - a.x, b.y - a.y) * 0.5f, hud32(30, 36, 44, 235), 48);
        else out->AddRectFilled(a, b, hud32(30, 36, 44, 235), 4.0f);
        const ImVec2 t = ImGui::CalcTextSize("Map");
        out->AddText(ImVec2(c.x - t.x * 0.5f, c.y - t.y * 0.5f), IM_COL32(200, 210, 220, 255), "Map");
    }
    out->PopClipRect();

    const ImU32 mark = ImGui::GetColorU32(ImGuiCol_CheckMark), faint = IM_COL32(255, 255, 255, 70);
    for (const int l : v.source.elements()) {
        if (!shown(l) || picked(v, l) || fills(v.source, l)) continue;
        const UiRect r = v.source.placed(l, W, H);
        if (r.contains(mouse.x, mouse.y) && over && v.drag == UiDesignerView::Drag::None) out->AddRect(at(r.x, r.y), at(r.x + r.w, r.y + r.h), faint);
    }
    for (const int l : v.picked) {
        const UiRect r = v.source.placed(l, W, H);
        const ImVec2 a = at(r.x, r.y), b = at(r.x + r.w, r.y + r.h);
        out->AddRect(ImVec2(a.x - 1, a.y - 1), ImVec2(b.x + 1, b.y + 1), IM_COL32(0, 0, 0, 160), 0.0f, 0, 3.0f);
        out->AddRect(a, b, mark, 0.0f, 0, 1.5f);
        if (v.picked.size() != 1) continue;
        for (int i = 0; i < 8; ++i) {
            const ImVec2 p = handle_at(a, b, i);
            out->AddRectFilled(ImVec2(p.x - 4, p.y - 4), ImVec2(p.x + 4, p.y + 4), IM_COL32(255, 255, 255, 255));
            out->AddRect(ImVec2(p.x - 4, p.y - 4), ImVec2(p.x + 4, p.y + 4), i == grip ? IM_COL32(0, 0, 0, 255) : mark);
        }
        if (v.drag != UiDesignerView::Drag::None && v.moved) {
            char text[64];
            std::snprintf(text, sizeof text, "%.0f, %.0f   %.0f x %.0f", r.x, r.y, r.w, r.h);
            const ImVec2 t = ImGui::CalcTextSize(text);
            const ImVec2 p(a.x, b.y + 8.0f);
            out->AddRectFilled(ImVec2(p.x - 4, p.y - 2), ImVec2(p.x + t.x + 4, p.y + t.y + 2), IM_COL32(0, 0, 0, 200), 3.0f);
            out->AddText(p, IM_COL32_WHITE, text);
        }
    }
    const ImU32 guide = IM_COL32(255, 80, 200, 255);
    if (v.guide_x >= 0.0f) out->AddLine(at(v.guide_x, 0), at(v.guide_x, H), guide);
    if (v.guide_y >= 0.0f) out->AddLine(at(0, v.guide_y), at(W, v.guide_y), guide);
    if (v.drag == UiDesignerView::Drag::Box && v.moved) {
        out->AddRectFilled(v.from, io.MousePos, IM_COL32(90, 170, 255, 40));
        out->AddRect(v.from, io.MousePos, mark);
    }
    ImGui::EndChild();
}

// ---- the list of what is on it ------------------------------------------------

void draw_elements(UiDesignerState& d) {
    UiDesignerView& v = *d.view;
    ImGui::TextDisabled("What is further down lies on top");
    const auto all = v.source.elements();
    int        from = -1, before = -1;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const int         l = all[i];
        const std::string word = v.source.kind(l);
        const Kind*       k    = kind_of(word);
        ImGui::PushID(l);
        const bool away = v.source.get_or(l, "hidden", "0") != "0" && v.source.get_or(l, "hidden", "0") != "false";
        if (away) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        if (ImGui::Selectable((name_of(v.source, l) + "##e").c_str(), picked(v, l))) {
            if (ImGui::GetIO().KeyCtrl) {
                if (picked(v, l)) v.picked.erase(std::find(v.picked.begin(), v.picked.end(), l));
                else v.picked.push_back(l);
            } else if (ImGui::GetIO().KeyShift && !v.picked.empty()) {
                const int a = std::min(v.picked.back(), l), b = std::max(v.picked.back(), l);
                for (const int e : all) if (e >= a && e <= b && !picked(v, e)) v.picked.push_back(e);
            } else {
                v.picked = {l};
            }
        }
        if (away) ImGui::PopStyleColor();
        // Dragged onto its neighbour it changes place with it.
        if (ImGui::IsItemActive() && !ImGui::IsItemHovered()) {
            const float by = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).y;
            if (by < 0.0f && i > 0) from = l, before = all[i - 1];
            if (by > 0.0f && i + 1 < all.size()) from = l, before = i + 2 < all.size() ? all[i + 2] : -1;
        }
        ImGui::SameLine(ImGui::GetContentRegionMax().x - 70.0f);
        ImGui::TextDisabled("%s", k ? k->name : word.c_str());
        ImGui::PopID();
    }
    if (from >= 0) {
        reorder(d, from, before);
        ImGui::ResetMouseDragDelta();
        ImGui::ClearActiveID();      // (the line has another number now)
    }
    if (all.empty()) ImGui::TextWrapped("Nothing on this screen yet. Add puts something on it.");
}

// ---- the values of what is picked ----------------------------------------------

/// Live values to choose from. What is picked goes to the end of `to`, in braces when it is a text.
bool live_menu(const char* id, std::string& to, bool in_text, const std::string& kind) {
    bool took = false;
    if (ImGui::SmallButton((std::string("+##") + id).c_str())) ImGui::OpenPopup(id);
    tip(in_text ? "Put a live value into the text" : "Choose a live value");
    if (!ImGui::BeginPopup(id)) return false;
    const auto offer = [&](const char* what) {
        if (!ImGui::MenuItem(what)) return;
        to   = in_text ? to + "{" + what + "}" : what;
        took = true;
    };
    if (!in_text && kind == "slots") for (const char* w : kLiveSlots) offer(w);
    else if (!in_text && kind == "list") for (const char* w : kLiveLists) offer(w);
    else {
        for (const char* w : kLiveNumbers) offer(w);
        if (in_text) {
            ImGui::Separator();
            for (const char* w : kLiveWords) offer(w);
        }
    }
    ImGui::EndPopup();
    return took;
}

bool as_flag(const std::string& v) { return !v.empty() && v != "0" && v != "false"; }

void draw_prop(UiDesignerState& d, int line, const Prop& p, const std::string& kind) {
    UiDesignerView&   v    = *d.view;
    UiSource&         s    = v.source;
    const auto        have = s.get(line, p.key);
    std::string       now  = have.value_or(p.normal);
    ImGui::PushID(p.key);
    const float wide = ImGui::GetContentRegionAvail().x;
    const auto  put  = [&](const std::string& value) {
        s.set(line, p.key, value);
        changed(d);
    };
    const auto name = [&] {
        ImGui::AlignTextToFramePadding();
        have ? ImGui::TextUnformatted(p.name) : ImGui::TextDisabled("%s", p.name);
        tip(p.tip);
        // Without a word about it in the file it is as it is normally.
        if (have && ImGui::BeginPopupContextItem("##back", ImGuiPopupFlags_MouseButtonRight)) {
            if (ImGui::MenuItem("Back to normal")) s.remove(line, p.key), changed(d);
            ImGui::EndPopup();
        }
        ImGui::SameLine(wide * 0.45f);
        ImGui::SetNextItemWidth(wide * 0.55f - (p.type == 'b' ? 30.0f : 0.0f));
    };
    switch (p.type) {
        case 't': {
            const bool words = std::strcmp(p.key, "text") == 0;
            ImGui::TextUnformatted(p.name);
            tip(p.tip);
            if (words) {
                ImGui::SameLine(wide - 20.0f);
                if (live_menu("##live", now, true, kind)) put(now);
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (edit_text("##v", p.normal, now)) put(now);
            break;
        }
        case 'b':
            name();
            if (edit_text("##v", "nothing", now)) put(now);
            ImGui::SameLine();
            if (live_menu("##live", now, false, kind)) put(now);
            break;
        case 'd':
            name();
            if (edit_text("##v", "nothing by itself", now)) put(now);
            if (ImGui::BeginPopupContextItem("##deeds")) {
                for (const char* w : kDeeds) if (ImGui::MenuItem(w)) put(w);
                ImGui::EndPopup();
            }
            tip("close: takes this screen away\nbuy goods: buys what is picked in the list \"goods\"\n(right-click for the words it knows)");
            break;
        case 'n':
        case 'w': {
            name();
            float n = static_cast<float>(std::atof(now.c_str()));
            if (ImGui::DragFloat("##v", &n, p.type == 'w' ? 0.1f : 0.5f, 0.0f, 4000.0f, p.type == 'w' ? "%.0f" : "%.4g", ImGuiSliderFlags_AlwaysClamp)) {
                if (p.type == 'w') n = std::round(n);
                s.set(line, p.key, n);
                changed(d);
            }
            break;
        }
        case 'c': {
            name();
            schizo::ui::UiColor c;
            schizo::ui::ui_doc_detail::parse_color(now, c);
            float f[4] = {c.r, c.g, c.b, c.a};
            if (ImGui::ColorEdit4("##v", f, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf)) {
                std::string text;
                for (const float x : f) text += (text.empty() ? "" : ",") + UiSource::written(x);
                put(text);
            }
            break;
        }
        case 'f': {
            name();
            bool on = as_flag(now);
            if (ImGui::Checkbox("##v", &on)) put(on ? "1" : "0");
            break;
        }
        case 'o':
            name();
            if (ImGui::BeginCombo("##v", now.c_str())) {
                std::istringstream words(p.words);
                for (std::string w; words >> w;) if (ImGui::Selectable(w.c_str(), w == now)) put(w);
                ImGui::EndCombo();
            }
            break;
        default: break;
    }
    ImGui::PopID();
}

void draw_anchor(UiDesignerState& d, int line, float W, float H) {
    UiSource&         s   = d.view->source;
    const std::string now = s.get_or(line, "anchor", "top_left");
    ImGui::TextUnformatted("Hangs from");
    tip("The point of the screen it keeps its distance to, on a screen of any size.\nClick: it stays where it is. Shift+click: it goes there.");
    const auto pick = [&](const char* anchor) {
        if (ImGui::GetIO().KeyShift) {
            s.set_anchor(line, anchor, W, H);
            s.set(line, "x", 0.0f);
            s.set(line, "y", 0.0f);
        } else {
            s.set_anchor(line, anchor, W, H);
        }
        changed(d);
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3, 3));
    ImGui::BeginGroup();
    for (int i = 0; i < 9; ++i) {
        const bool on = now == schizo::ui::kUiAnchors[i];
        if (i % 3) ImGui::SameLine();
        ImGui::PushID(i);
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button("##a", ImVec2(34, 22))) pick(schizo::ui::kUiAnchors[i]);
        if (on) ImGui::PopStyleColor();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const ImVec2 p(a.x + 6.0f + (b.x - a.x - 12.0f) * 0.5f * static_cast<float>(i % 3), a.y + 6.0f + (b.y - a.y - 12.0f) * 0.5f * static_cast<float>(i / 3));
        ImGui::GetWindowDrawList()->AddCircleFilled(p, 3.0f, ImGui::GetColorU32(ImGuiCol_Text));
        ImGui::PopID();
    }
    ImGui::EndGroup();
    ImGui::PopStyleVar();
    ImGui::SameLine(0.0f, 12.0f);
    bool all = now == "fill";
    if (ImGui::Checkbox("The whole screen", &all)) pick(all ? "fill" : "center");
}

void draw_line_up(UiDesignerState& d, float W, float H) {
    const bool several = d.view->picked.size() > 1;
    ImGui::TextUnformatted(several ? "Line them up" : "Put it on the screen's");
    constexpr std::pair<const char*, Line> kHow[] = {{"Left", Line::Left}, {"Centre", Line::Centre}, {"Right", Line::Right},
                                                     {"Top", Line::Top},   {"Middle", Line::Middle}, {"Bottom", Line::Bottom}};
    const float wide = (ImGui::GetContentRegionAvail().x - 2.0f * ImGui::GetStyle().ItemSpacing.x) / 3.0f;
    for (int i = 0; i < 6; ++i) {
        if (i % 3) ImGui::SameLine();
        if (ImGui::Button(kHow[i].first, ImVec2(wide, 0))) line_up(d, kHow[i].second, W, H);
    }
    if (d.view->picked.size() > 2) {
        if (ImGui::Button("Same gaps across")) spread(d, false, W, H);
        ImGui::SameLine();
        if (ImGui::Button("Same gaps down")) spread(d, true, W, H);
    }
}

void draw_values(UiDesignerState& d, float W, float H) {
    UiDesignerView& v = *d.view;
    UiSource&       s = v.source;
    if (v.picked.empty()) {
        ImGui::TextUnformatted("The screen itself");
        ImGui::Separator();
        const auto option = [&](const char* word, const char* name, const char* about) {
            bool on = s.option(word);
            if (ImGui::Checkbox(name, &on)) s.set_option(word, on), changed(d);
            tip(about);
        };
        option("modal", "Takes the mouse", "A menu: the mouse is free and its buttons work, the game hears no keys.\nOff: a HUD, drawn over the game.");
        option("pause", "The game stands still", "As long as it is shown");
        option("cover", "Hides what is under it", "Screens on lower layers are not drawn while it is shown");
        int layer = std::atoi(s.option_value("layer", "0").c_str());
        ImGui::SetNextItemWidth(90.0f);
        if (ImGui::DragInt("Layer", &layer, 0.1f, -100, 1000)) s.set_option_value("layer", std::to_string(layer)), changed(d);
        tip("Higher ones are drawn on top");
        ImGui::Spacing();
        ImGui::TextDisabled("Pick something to change it, or\nadd something with Add.");
        return;
    }
    if (v.picked.size() > 1) {
        ImGui::Text("%d elements", static_cast<int>(v.picked.size()));
        ImGui::Separator();
        draw_line_up(d, W, H);
        return;
    }
    const int         line = v.picked.front();
    const std::string word = s.kind(line);
    const Kind*       k    = kind_of(word);
    ImGui::TextUnformatted(k ? k->name : word.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("line %d", line + 1);
    ImGui::Separator();

    std::string id = s.get_or(line, "id", "");
    ImGui::SetNextItemWidth(-60.0f);
    if (edit_text("Name", k && k->needs_id ? "it needs one" : "none", id, ImGuiInputTextFlags_CharsNoBlank)) {
        std::string clean;
        for (const char c : id) if (c != '"' && c != '#' && c != '=' && c != '{' && c != '}') clean += c;
        s.rename(line, clean);
        changed(d);
    }
    tip("The id: what the nodes On UI Button, Set UI Text and the others call it");

    draw_anchor(d, line, W, H);
    UiRect      r    = s.placed(line, W, H);
    const bool  full = fills(s, line);
    float       put[4];
    const char* names[4] = {full ? "From left" : "Left", full ? "From top" : "Top", full ? "From right" : "Width", full ? "From bottom" : "Height"};
    put[0] = r.x, put[1] = r.y, put[2] = full ? W - r.x - r.w : r.w, put[3] = full ? H - r.y - r.h : r.h;
    const bool table = ImGui::BeginTable("##place", 2);
    for (int i = 0; i < 4 && table; ++i) {
        for (int k = i; i % 2 == 0 && k < i + 2; ++k) {      // the two names, then the two fields: in one cell they would not line up
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", names[k]);
        }
        ImGui::PushID(i);
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat("##p", &put[i], 1.0f, i < 2 || full ? -8000.0f : 1.0f, 8000.0f, "%.4g", ImGuiSliderFlags_AlwaysClamp)) {
            if (full) r = {put[0], put[1], W - put[0] - put[2], H - put[1] - put[3]};
            else r = {put[0], put[1], put[2], put[3]};
            s.place(line, r, W, H);
            changed(d);
        }
        ImGui::PopID();
    }
    if (table) ImGui::EndTable();
    if (!full) draw_line_up(d, W, H);
    bool away = as_flag(s.get_or(line, "hidden", "0"));
    if (ImGui::Checkbox("Hidden at first", &away)) {
        away ? s.set(line, "hidden", "1") : s.remove(line, "hidden");
        changed(d);
    }
    tip("It is not drawn until the game shows it");
    ImGui::Separator();

    if (!k) return;
    for (int i = 0; i < k->count; ++i) draw_prop(d, line, k->props[i], word);
    if (k->box) for (const Prop& p : kLooksOfBox) draw_prop(d, line, p, word);

    if (word == "list" && s.get_or(line, "bind", "").empty()) {
        std::string rows;
        for (const std::string& one : s.rows(line)) rows += one + "\n";
        ImGui::TextUnformatted("Lines");
        tip("One below the other. | between the columns: Potion | 3 | 25 gold");
        // The last, still empty line is not in the file: it is kept while somebody types.
        static std::string typed;
        static int         typed_of = -1;
        if (typed_of != line) typed = rows;
        if (edit_lines("##rows", typed, ImVec2(-FLT_MIN, 120.0f))) {
            std::vector<std::string> now;
            std::istringstream       in(typed);
            for (std::string one; std::getline(in, one);) if (one.find_first_not_of(" \t\r") != std::string::npos) now.push_back(one);
            s.set_rows(line, now);
            changed(d);
        }
        typed_of = ImGui::IsItemActive() ? line : -1;
        if (s.get_or(line, "id", "").empty()) ImGui::TextWrapped("Its lines need the list to have a name.");
    }

    // What the file says and this window has no field for.
    bool first = true;
    for (const auto& [key, value] : s.values(line)) {
        constexpr const char* kPlace[] = {"id", "anchor", "x", "y", "w", "h", "hidden"};
        const auto known = [&key = key](const Prop& p) { return key == p.key; };
        if (std::any_of(std::begin(kPlace), std::end(kPlace), [&key = key](const char* p) { return key == p; }) ||
            std::any_of(k->props, k->props + k->count, known) || (k->box && std::any_of(std::begin(kLooksOfBox), std::end(kLooksOfBox), known)))
            continue;
        if (std::exchange(first, false)) ImGui::SeparatorText("Also in the file");
        std::string now = value;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
        if (edit_text(key.c_str(), "", now)) {
            s.set(line, key, now);
            changed(d);
            break;                // (what is gone through has changed)
        }
    }
}

// ---- a file to work on ----------------------------------------------------------

void read_files(UiDesignerView& v, const fs::path& project) {
    v.files_read = true;
    v.files.clear();
    std::error_code ec;
    for (const char* folder : {"ui", "assets/ui"})
        for (fs::recursive_directory_iterator it(project / folder, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == kUiExtension) {
                const auto rel = it->path().lexically_relative(project).generic_u8string();
                v.files.emplace_back(rel.begin(), rel.end());
            }
    std::sort(v.files.begin(), v.files.end());
}

/// Which screen: one of the project's, a new one, or one of the engine's to change.
void draw_choice(EditorState& st) {
    UiDesignerView& v       = *st.ui_designer.view;
    const fs::path  project = utf8_path(st.project.project_dir);
    if (!st.project_loaded) {
        ImGui::TextUnformatted("Open a project first: its menus are files in its folder ui.");
        return;
    }
    if (!v.files_read || ImGui::IsWindowAppearing()) read_files(v, project);
    const auto open = [&](const std::string& rel) {
        const auto full = (project / utf8_path(rel)).generic_u8string();
        OpenDocument(st, std::string(full.begin(), full.end()), rel);
    };
    const auto create = [&](const std::string& name, const std::string& text) {
        const std::string rel  = "ui/" + name + kUiExtension;
        const fs::path    file = project / utf8_path(rel);
        std::error_code   ec;
        if (fs::exists(file, ec)) { open(rel); return; }
        fs::create_directories(file.parent_path(), ec);
        std::ofstream(file, std::ios::binary) << text;
        if (!fs::exists(file, ec)) { st.set_status("Could not write " + rel); return; }
        v.files_read = false;
        open(rel);
    };

    ImGui::SeparatorText("A new screen");
    ImGui::SetNextItemWidth(220.0f);
    edit_text("##new", "its name", v.new_name, ImGuiInputTextFlags_CharsNoBlank);
    ImGui::SameLine();
    const bool bad = v.new_name.empty() || v.new_name.find_first_of("\\:*?\"<>|") != std::string::npos || v.new_name.find("..") != std::string::npos;
    ImGui::BeginDisabled(bad);
    if (ImGui::Button("Make it")) create(v.new_name, starter_ui_text());
    ImGui::EndDisabled();

    ImGui::SeparatorText("This project's screens");
    if (v.files.empty()) ImGui::TextDisabled("None yet.");
    std::string chosen;
    for (const std::string& f : v.files) if (ImGui::Selectable(f.c_str())) chosen = f;
    if (!chosen.empty()) open(chosen);

    ImGui::SeparatorText("The engine's own, to change them");
    ImGui::TextDisabled("It goes into the project's folder ui and takes the engine's place.");
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    bool        first = true;
    for (const char* name : kOwnScreens) {
        const std::string text = own_screen(std::string(name) + kUiExtension);
        if (text.empty()) continue;
        const float wide = ImGui::CalcTextSize(name).x + 2.0f * ImGui::GetStyle().FramePadding.x;
        if (!std::exchange(first, false) && ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + wide < right) ImGui::SameLine();
        if (ImGui::Button(name)) create(name, text);
    }
}

/// Somebody else wrote the file (a text editor beside this one).
void look_at_disk(EditorState& st) {
    UiDesignerView& v = *st.ui_designer.view;
    DocumentFile&   f = st.ui_designer_doc;
    if (f.path.empty() || ImGui::GetTime() < v.looked + 1.0) return;
    v.looked = ImGui::GetTime();
    std::error_code ec;
    const auto      when = fs::last_write_time(utf8_path(f.path), ec);
    if (ec || when == v.written) return;
    const bool first = v.written == fs::file_time_type{};
    v.written        = when;
    if (first) return;
    const std::string now = read_file(utf8_path(f.path));
    if (now == f.saved_text || now.empty()) return;
    if (st.ui_designer.text != f.saved_text) {
        st.set_status("The file on the disk has changed too. Saving here writes over it.");
        return;
    }
    settle(st.ui_designer);
    st.ui_designer.text = f.saved_text = now;
    v.picked.clear();
    settle(st.ui_designer);
}

void keys(EditorState& st, float W, float H) {
    UiDesignerState& d = st.ui_designer;
    UiDesignerView&  v = *d.view;
    if (!d.has_keys) return;
    const auto pressed = [](ImGuiKeyChord k) { return ImGui::IsKeyChordPressed(k); };
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_S)) {
        ImGui::ClearActiveID();
        st.ui_designer_doc.save_requested = !st.ui_designer_doc.path.empty();
    }
    if (ImGui::GetIO().WantTextInput || v.drag != UiDesignerView::Drag::None) return;
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_Z)) step(d, v.back, v.forth);
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_Y)) step(d, v.forth, v.back);
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_A)) v.picked = v.source.elements();
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_V)) if (const char* text = ImGui::GetClipboardText()) paste(d, text, W, H);
    if (pressed(ImGuiKey_Escape)) v.picked.clear();
    if (v.picked.empty()) return;
    if (pressed(ImGuiKey_Delete)) { remove_picked(d); return; }
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_C)) ImGui::SetClipboardText(picked_text(v).c_str());
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_X)) { ImGui::SetClipboardText(picked_text(v).c_str()); remove_picked(d); return; }
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_D)) paste(d, picked_text(v), W, H);
    const float far = ImGui::GetIO().KeyShift ? 10.0f : 1.0f;
    for (const auto& [key, x, y] : {std::tuple{ImGuiKey_LeftArrow, -1.0f, 0.0f}, {ImGuiKey_RightArrow, 1.0f, 0.0f}, {ImGuiKey_UpArrow, 0.0f, -1.0f}, {ImGuiKey_DownArrow, 0.0f, 1.0f}})
        if (ImGui::IsKeyPressed(key)) nudge(d, x * far, y * far, W, H);
}

void draw_tools(EditorState& st, float W, float H) {
    UiDesignerState& d = st.ui_designer;
    UiDesignerView&  v = *d.view;
    if (ImGui::Button("Add")) ImGui::OpenPopup("##add");
    if (ImGui::BeginPopup("##add")) {
        for (const Kind& k : kKinds) if (ImGui::MenuItem(k.name)) add_element(d, k, W, H);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(v.picked.empty());
    if (ImGui::Button("Double")) paste(d, picked_text(v), W, H);
    ImGui::SameLine();
    if (ImGui::Button("Delete")) remove_picked(d);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(v.back.empty() && d.text == v.settled);
    if (ImGui::Button("Undo")) step(d, v.back, v.forth);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(v.forth.empty());
    if (ImGui::Button("Redo")) step(d, v.forth, v.back);
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, 20.0f);
    ImGui::SetNextItemWidth(120.0f);
    if (ImGui::BeginCombo("##shape", kScreens[v.screen].name)) {
        for (int i = 0; i < IM_ARRAYSIZE(kScreens); ++i) if (ImGui::Selectable(kScreens[i].name, i == v.screen)) v.screen = i;
        ImGui::EndCombo();
    }
    tip("The shape of the player's screen: look whether everything is still where it belongs");
    ImGui::SameLine();
    ImGui::BeginDisabled(v.zoom <= 0.0f);
    if (ImGui::Button("Fit")) v.zoom = 0.0f;
    ImGui::EndDisabled();
    tip("The whole screen again (the mouse wheel looks closer, the middle button moves it)");
    ImGui::SameLine();
    ImGui::Checkbox("Grid", &v.grid);
    tip("In steps of 10. Edges and middles of the others are held on to as well; Alt moves freely");
    ImGui::SameLine();
    ImGui::Checkbox("Example values", &v.examples);
    tip("Off: the names of the live values, as they stand in the file");
    ImGui::SameLine();
    ImGui::Checkbox("Hidden ones", &v.hidden);
    ImGui::SameLine(0.0f, 20.0f);
    if (ImGui::Button("Other screens...")) ImGui::OpenPopup("##other");
    ImGui::SetNextWindowSize(ImVec2(560.0f, 0.0f));
    if (ImGui::BeginPopup("##other")) {
        draw_choice(st);
        ImGui::EndPopup();
    }
}

}  // namespace

}  // namespace schizo::editor

void UiDocumentSaved(EditorState& st, const std::string& path, const std::string&) {
    if (st.ui_designer.view) st.ui_designer.view->written = {};      // this one was us
    if (st.scene_playback_manager && st.scene_playback_manager->IsPlaying()) ed::play_ui().reread(path);
}

void DrawUiDesigner(EditorState& st) {
    ed::UiDesignerState& d = st.ui_designer;
    d.has_keys             = false;
    if (!st.show_ui_designer) return;
    ImGui::SetNextWindowSize(ImVec2(1400.0f, 820.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("UI Designer", &st.show_ui_designer, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::End();
        return;
    }
    if (!d.view) d.view = std::make_shared<ed::UiDesignerView>();
    ed::UiDesignerView& v = *d.view;
    if (st.ui_designer_doc.path.empty()) {
        ImGui::BeginChild("##choice");
        ed::draw_choice(st);
        ImGui::EndChild();
        ImGui::End();
        return;
    }
    if (!v.started) v.started = true, v.settled = d.text;
    ed::look_at_disk(st);
    if (v.of != d.text) v.source = UiSource(v.of = d.text);
    v.picked.erase(std::remove_if(v.picked.begin(), v.picked.end(), [&](int l) { return !v.source.is_element(l); }), v.picked.end());

    const auto [W, H] = ed::reference_size(ed::kScreens[v.screen]);
    d.has_keys        = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    ed::keys(st, W, H);
    ed::draw_document_bar(st.ui_designer_doc, "screen");
    ed::draw_tools(st, W, H);

    const bool  wrong = v.doc && !v.doc->errors.empty();
    const float below = wrong ? 3.0f * ImGui::GetTextLineHeightWithSpacing() + 8.0f : 0.0f;
    ImGui::BeginChild("##elements", ImVec2(230.0f, -below), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
    ed::draw_elements(d);
    ImGui::EndChild();
    ImGui::SameLine();
    const float values = 320.0f;
    ImGui::BeginChild("##middle", ImVec2(std::max(120.0f, ImGui::GetContentRegionAvail().x - values - ImGui::GetStyle().ItemSpacing.x), -below));
    ed::draw_picture(d);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##values", ImVec2(0.0f, -below), ImGuiChildFlags_Borders);
    ed::draw_values(d, W, H);
    ImGui::EndChild();
    if (wrong) {
        ImGui::BeginChild("##wrong");
        for (const std::string& e : v.doc->errors) ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.4f, 1.0f), "%s", e.c_str());
        ImGui::EndChild();
    }
    if (v.drag == ed::UiDesignerView::Drag::None && !ImGui::IsAnyItemActive()) ed::settle(d);
    ImGui::End();
}
