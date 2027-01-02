// ============================================================================
// uidoc_check -- UI documents (ui/ui_document.h): a game's screens as .ui
// files. Parsing, placement on screens of other sizes, live values, buttons,
// setting text, and lines it cannot read.
// ============================================================================
#include "ui/ui_document.h"
#include "ui/rich_text.h"
#include "ui/color_help.h"
#include "ui/subtitles.h"
#include "ui/text_check.h"
#include "ui/text_scripts.h"
#include "ui/ui_source.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

using namespace schizo::ui;

static int g_fail = 0, g_pass = 0;
static void check(const char* what, bool ok) {
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", what);
    (ok ? g_pass : g_fail)++;
}
static bool close_to(float a, float b) { return std::fabs(a - b) < 0.01f; }

int main() {
    const char* menu =
        "# Pause menu\n"
        "ui modal pause layer=10\n"
        "panel  id=dim    anchor=fill color=0,0,0,0.55\n"
        "label  id=title  anchor=center x=0 y=-150 w=600 h=70 text=\"Paused for now\" size=54 align=center\n"
        "button id=resume anchor=center x=0 y=-40 w=360 h=64 text=\"Resume\" size=26\n"
        "button id=quit   anchor=bottom_right x=-20 y=-20 w=200 h=50 text=\"Quit\"\n"
        "bar    id=hp     anchor=top_left x=24 y=24 w=320 h=22 color=0.85,0.2,0.2,1 bind=player.Health\n"
        "label  id=ammo   anchor=bottom x=0 y=-30 w=300 h=30 text=\"{player.ammo} / {player.reserve} {flag.x}\"\n";
    auto d = parse_ui_document(menu, "pause.ui");
    check("options: modal, pause, layer", d->modal && d->pause && d->layer == 10);
    check("widgets by id, buttons listed", d->ids.size() == 6 && d->buttons.size() == 2 && d->buttons[0].first == "resume" &&
                                           d->errors.empty());
    check("quoted text keeps its spaces", dynamic_cast<Label*>(d->ids["title"])->text == "Paused for now");

    // Placement on the reference screen and on one half its size.
    d->canvas.layout(1920.0f, 1080.0f);
    const UiRect r = d->ids["resume"]->rect;
    check("center anchor: the widget's centre sits at the anchor, moved by x,y",
          close_to(r.cx(), 960.0f) && close_to(r.cy(), 540.0f - 40.0f) && close_to(r.w, 360.0f));
    const UiRect q = d->ids["quit"]->rect;
    check("bottom_right anchor: its corner sits at the screen's corner, inset by x,y",
          close_to(q.x + q.w, 1900.0f) && close_to(q.y + q.h, 1060.0f));
    const UiRect f = d->ids["dim"]->rect;
    check("fill covers the screen", close_to(f.w, 1920.0f) && close_to(f.h, 1080.0f));
    d->canvas.layout(960.0f, 540.0f);
    const UiRect r2 = d->ids["resume"]->rect;
    check("a smaller screen scales it all", close_to(r2.cx(), 480.0f) && close_to(r2.cy(), 270.0f - 20.0f) && close_to(r2.w, 180.0f));

    // Live values.
    refresh_ui_bindings(*d, [](const std::string& s) {
        UiValue v;
        if (s == "player.Health") { v.found = true; v.value = 30; v.max = 120; }
        if (s == "player.ammo")   { v.found = true; v.value = 17; }
        if (s == "player.reserve"){ v.found = true; v.value = 90; }
        return v;
    });
    check("{placeholders} and bound bars read the game; unknown ones show '?'",
          dynamic_cast<Label*>(d->ids["ammo"])->text == "17 / 90 ?" &&
          close_to(dynamic_cast<ProgressBar*>(d->ids["hp"])->fraction, 0.25f));

    // A click on a button.
    int clicks = 0;
    d->buttons[0].second->on_click = [&clicks] { ++clicks; };
    d->canvas.layout(1920.0f, 1080.0f);
    d->canvas.pointer_move(960.0f, 500.0f);
    d->canvas.pointer_button(true);
    d->canvas.pointer_button(false);
    d->canvas.pointer_move(10.0f, 10.0f);
    d->canvas.pointer_button(true);
    d->canvas.pointer_button(false);
    check("a press and release on a button clicks it; elsewhere nothing", clicks == 1);

    // A gamepad goes from button to button, and through a grid cell by cell.
    {
        auto m = parse_ui_document(
            "button id=a anchor=center x=0 y=-100 w=300 h=50\nbutton id=b anchor=center x=0 y=0 w=300 h=50\n"
            "button id=c anchor=center x=0 y=100 w=300 h=50\nslots id=bag anchor=center x=500 y=0 w=400 h=200 cols=4 rows=2\n", "menu.ui");
        std::string got;
        for (auto& [id, b] : m->buttons) b->on_click = [&got, id = id] { got += id; };
        for (auto& g : m->grids) g.grid->on_click = [&got](int cell) { got += std::to_string(cell); };
        m->canvas.layout(1920.0f, 1080.0f);
        auto go = [&](float x, float y, bool fresh = false) {
            m->canvas.pointer_step({x, y}, fresh);
            m->canvas.pointer_button(true);
            m->canvas.pointer_button(false);
        };
        go(0, 0, true); go(0, 1); go(0, 1); go(0, 1); go(0, -1); go(0, -1); go(1, 0); go(1, 0); go(0, 1); go(-1, 0); go(-1, 0);
        std::printf("  stops: %s\n", got.c_str());
        check("a gamepad steps through the buttons, round at the end, and into a grid's cells", got == "abcacb0154b");
    }

    // Text set from a script.
    const bool set = set_ui_text(*d, "ammo", "empty");
    refresh_ui_bindings(*d, [](const std::string&) { UiValue v; v.found = true; v.value = 1; return v; });
    check("set text: a label keeps it (no longer follows its placeholders)",
          set && dynamic_cast<Label*>(d->ids["ammo"])->text == "empty" && !set_ui_text(*d, "nope", "x"));
    // Set with placeholders in it: followed, like text written in the file -- and
    // never shown raw: until the next refresh it keeps what it showed.
    set_ui_text(*d, "ammo", "> {thing.name} <");
    const bool not_raw = dynamic_cast<Label*>(d->ids["ammo"])->text == "empty";
    refresh_ui_bindings(*d, [](const std::string& s) { UiValue v; v.found = s == "thing.name"; v.text = "Bolt"; return v; });
    const bool live0 = dynamic_cast<Label*>(d->ids["ammo"])->text == "> Bolt <";
    set_ui_text(*d, "ammo", "> {thing.name} <");   // again, as a script does every frame
    const bool same = dynamic_cast<Label*>(d->ids["ammo"])->text == "> Bolt <";
    check("set text with {placeholders}: never shown raw before the refresh; set again, it stays resolved",
          not_raw && same);
    const bool live = live0;
    set_ui_text(*d, "ammo", "plain");
    refresh_ui_bindings(*d, [](const std::string&) { UiValue v; v.found = true; v.text = "X"; return v; });
    check("set text: with {placeholders} it follows them; plain text again stays plain",
          live && dynamic_cast<Label*>(d->ids["ammo"])->text == "plain");

    // A button's text can follow a live value too (a controls menu: {key.jump}).
    {
        auto c = parse_ui_document("button id=jump text=\"{key.jump}\"\n");
        refresh_ui_bindings(*c, [](const std::string& s) { UiValue v; v.found = s == "key.jump"; v.text = "Space"; return v; });
        check("a button's text follows its {placeholder}", dynamic_cast<Button*>(c->ids["jump"])->text == "Space");
    }

    // A slots grid (an inventory): contents from the game, a click picks a
    // cell, the selection's placeholders, the click reported with its cell.
    {
        auto inv = parse_ui_document(
            "slots id=bag anchor=top_left x=0 y=0 w=600 h=200 cols=6 rows=2 bind=player.inventory\n"
            "label id=picked anchor=top_left x=0 y=300 w=400 h=40 text=\"{bag.name} ({bag.count})\"\n"
            "label id=about anchor=top_left x=0 y=350 w=400 h=40 text=\"{bag.info}\"\n"
            "button id=use anchor=top_left x=0 y=400 w=200 h=50 text=\"Use\" enabled=bag.count\n");
        auto slots = [](const std::string& s) {
            std::vector<UiSlot> v;
            if (s == "player.inventory") { v.push_back({"Potion", 3, ""}); v.push_back({"Rounds", 120, "", "For the rifle"}); }
            return v;
        };
        auto none = [](const std::string&) { return UiValue{}; };
        inv->canvas.layout(1920.0f, 1080.0f);
        refresh_ui_bindings(*inv, none, slots);
        auto* grid = dynamic_cast<SlotGrid*>(inv->ids["bag"]);
        auto* use = dynamic_cast<Button*>(inv->ids["use"]);
        const bool before = grid->slots.size() == 2 && grid->selected == -1 && !use->interactive;
        int clicked = -1;
        grid->on_click = [&clicked](int i) { clicked = i; };
        inv->canvas.pointer_move(150.0f, 50.0f);      // the second cell of the first row (cells 100 wide)
        inv->canvas.pointer_button(true);
        inv->canvas.pointer_button(false);
        refresh_ui_bindings(*inv, none, slots);
        check("slots: filled from the game; a click picks the cell and reports it",
              before && clicked == 1 && grid->selected == 1);
        check("slots: the selection's {name}, {count} and {info}, and a button enabled by it",
              dynamic_cast<Label*>(inv->ids["picked"])->text == "Rounds (120)" &&
              dynamic_cast<Label*>(inv->ids["about"])->text == "For the rifle" && use->interactive);
    }

    // Weapon slots: empty cells, the gun in hand framed, a button enabled
    // while the picked cell has a gun.
    {
        auto doc = parse_ui_document(
            "slots id=guns anchor=top_left x=0 y=0 w=300 h=100 cols=3 rows=1 bind=player.weapons frame=0,1,0,1\n"
            "button id=stow anchor=top_left x=0 y=200 w=200 h=50 text=\"Put in bag\" enabled=guns.filled\n");
        auto guns = [](const std::string& s) {
            std::vector<UiSlot> v(3);
            if (s == "player.weapons") { v[0] = {"Rifle", 30, "in hand"}; v[0].marked = true; v[2] = {"Pistol", 12, ""}; }
            return v;
        };
        auto none = [](const std::string&) { return UiValue{}; };
        doc->canvas.layout(1920.0f, 1080.0f);
        refresh_ui_bindings(*doc, none, guns);
        auto* grid = dynamic_cast<SlotGrid*>(doc->ids["guns"]);
        auto* stow = dynamic_cast<Button*>(doc->ids["stow"]);
        UiDrawList dl;
        grid->paint_self(dl);
        int frames = 0, texts = 0;
        for (const auto& c : dl) {
            if (c.type == UiCmdType::Rect && c.color.g == 1.0f && c.color.r == 0.0f) ++frames;
            if (c.type == UiCmdType::Text) ++texts;
        }
        grid->selected = 1;   // the empty slot
        refresh_ui_bindings(*doc, none, guns);
        const bool empty_off = !stow->interactive;
        grid->selected = 2;
        refresh_ui_bindings(*doc, none, guns);
        check("slots: empty cells stay empty, the marked one is framed (frame=), {grid.filled} enables a button",
              frames == 1 && texts == 4 && empty_off && stow->interactive);
    }

    // Looks: rounded corners, outlines, shadows, bold text.
    {
        auto doc = parse_ui_document(
            "panel id=card anchor=center x=0 y=0 w=400 h=300 color=0,0,0,0.9 radius=12 border=1,0.8,0.5,0.3 shadow=1\n"
            "label id=t anchor=center x=0 y=-100 w=300 h=60 text=\"Title\" bold=1 shadow=1\n"
            "button id=b anchor=center x=0 y=50 w=200 h=50 text=\"Go\" radius=8 border=1,1,1,0.3 border_hover=1,0.8,0.5,1 bold=1\n"
            "bar id=hp anchor=center x=0 y=120 w=200 h=20 radius=6 border=0,0,0,0.6 border_width=1.5\n");
        doc->canvas.layout(1920.0f, 1080.0f);
        const UiDrawList& dl = doc->canvas.paint();
        bool panel = false, title = false, button = false, bar_outline = false;
        for (const auto& c : dl) {
            if (c.type == UiCmdType::Rect && c.rounding == 12.0f && c.drop && c.border_width == 2.0f && c.border.a > 0.29f) panel = true;
            if (c.type == UiCmdType::Text && c.text == "Title" && c.bold && c.shadow) title = true;
            if (c.type == UiCmdType::Text && c.text == "Go" && c.bold) button = true;
            if (c.type == UiCmdType::Rect && c.rounding == 6.0f && c.border_width == 1.5f && c.color.a == 0.0f) bar_outline = true;
        }
        check("looks: a rounded, outlined card with a shadow; bold titles with a shadow; bold buttons; an outlined bar",
              doc->errors.empty() && panel && title && button && bar_outline);
    }

    // A skill tree drawn as a tree: the root at the bottom, a line to each
    // skill a skill needs, a click picks one, its placeholders.
    {
        auto doc = parse_ui_document(
            "skilltree id=tree anchor=top_left x=0 y=0 w=600 h=400 bind=hunter node_w=100 node_h=40\n"
            "label id=info anchor=top_left x=0 y=500 w=600 h=40 text=\"{tree.name}: {tree.info}\"\n"
            "skilltree id=top anchor=top_left x=0 y=600 w=600 h=400 bind=hunter root=top click=pick_\n");
        auto nodes = [](const std::string& s) {
            std::vector<UiTreeNode> v;
            if (s != "hunter") return v;
            UiTreeNode a; a.id = "root"; a.name = "Root"; a.state = 2; a.about = "Where it starts.";
            UiTreeNode b; b.id = "left"; b.name = "Left"; b.state = 1; b.needs = {0}; b.about = "Goes left."; b.cost = 2;
            UiTreeNode c; c.id = "right"; c.name = "Right"; c.state = 0; c.needs = {0}; c.about = "Goes right.";
            UiTreeNode d; d.id = "far"; d.name = "Far"; d.state = 0; d.needs = {1, 2}; d.col = 0.0f; d.row = 2.0f;
            v = {a, b, c, d};
            return v;
        };
        auto none = [](const std::string&) { return UiValue{}; };
        doc->canvas.layout(1920.0f, 1080.0f);
        refresh_ui_bindings(*doc, none, {}, nodes);
        auto* t = dynamic_cast<SkillTreeView*>(doc->ids["tree"]);
        auto* top = dynamic_cast<SkillTreeView*>(doc->ids["top"]);
        const auto c = t->centres();
        const auto ct = top->centres();
        check("skilltree: parsed (id, bind, click), root at the bottom, root=top turns it over",
              doc->errors.empty() && doc->trees.size() == 2 && doc->trees[0].prefix == "learn_" && doc->trees[1].prefix == "pick_" &&
              t->nodes.size() == 4 && c.size() == 4 && c[0].y > c[1].y && c[1].y > c[3].y && ct[0].y < ct[1].y);
        check("skilltree: those a row up spread across it; pos places one (col 0 at the left)",
              close_to(c[1].y, c[2].y) && c[1].x < c[2].x && close_to(c[3].x, 50.0f) && close_to(c[0].x, 300.0f));
        UiDrawList dl;
        t->paint_self(dl);
        int lines = 0, boxes = 0;
        for (const auto& cmd : dl) {
            if (cmd.type == UiCmdType::Line) ++lines;
            if (cmd.type == UiCmdType::Rect && cmd.rounding == 10.0f) ++boxes;
        }
        check("skilltree: a box a skill, a line to each skill it needs", lines == 4 && boxes == 4);
        int clicked = -1;
        t->on_click = [&clicked](int i) { clicked = i; };
        doc->canvas.pointer_move(c[1].x, c[1].y);
        doc->canvas.pointer_button(true);
        doc->canvas.pointer_button(false);
        doc->canvas.pointer_move(1500.0f, 1000.0f);   // away: the picked one stays
        refresh_ui_bindings(*doc, none, {}, nodes);
        check("skilltree: a click picks a skill; {tree.name} and {tree.info} (about, cost)",
              clicked == 1 && t->selected == 1 &&
              dynamic_cast<Label*>(doc->ids["info"])->text == "Left: Goes left.   (2 points)");
        auto bad = parse_ui_document("skilltree anchor=top_left\n");
        check("skilltree: one without an id is reported", bad->errors.size() == 1);
    }

    // Ability slots: the key in the corner (an empty slot too), the cooldown
    // darkening the cell from the top, the seconds left over it.
    {
        auto doc = parse_ui_document("slots id=abil anchor=top_left x=0 y=0 w=300 h=100 cols=3 rows=1 bind=player.abilities\n");
        auto abil = [](const std::string& s) {
            std::vector<UiSlot> v(3);
            if (s != "player.abilities") return v;
            v[0].name = "Bolt"; v[0].corner = "1"; v[0].shade = 0.5f; v[0].overlay = "3.2";
            v[1].name = "Nova"; v[1].corner = "2";
            v[2].corner = "3";
            return v;
        };
        auto none = [](const std::string&) { return UiValue{}; };
        doc->canvas.layout(1920.0f, 1080.0f);
        refresh_ui_bindings(*doc, none, abil);
        UiDrawList dl;
        dynamic_cast<SlotGrid*>(doc->ids["abil"])->paint_self(dl);
        int keys = 0, shades = 0, seconds = 0;
        for (const auto& cmd : dl) {
            if (cmd.type == UiCmdType::Text && (cmd.text == "1" || cmd.text == "2" || cmd.text == "3")) ++keys;
            if (cmd.type == UiCmdType::Rect && close_to(cmd.color.a, 0.62f) && cmd.rect.h < 60.0f) ++shades;
            if (cmd.type == UiCmdType::Text && cmd.text == "3.2" && cmd.bold) ++seconds;
        }
        check("ability slots: each key (an empty slot's too), one cooling down darkened half with its seconds",
              keys == 3 && shades == 1 && seconds == 1);
    }

    // Lines it cannot read.
    // A game's texts, one file per language.
    {
        std::vector<std::string> wrong;
        auto en = TextTable::parse("\xEF\xBB\xBF# English\r\nmenu.start = Start\r\nhud.ammo = {player.ammo} of {player.reserve}\n\n"
                                   "item.sword = Sword\nwin = {text.item.sword} = yours\\nWell done\n", &wrong);
        check("texts: comments, Windows line ends, a second '=', \\n",
              wrong.empty() && en.size() == 4 && en["menu.start"] == "Start" && en["win"] == "{text.item.sword} = yours\nWell done");
        auto de = TextTable::parse("menu.start = Los\nhud.ammo = {player.ammo} von {player.reserve}\nmenu.start = Start\nno sign\na b = c\n", &wrong);
        check("texts: what cannot be read is named with its line", wrong.size() == 3 && wrong[0].rfind("line 3", 0) == 0 && de.size() == 2 && de["menu.start"] == "Los");

        TextTable words;
        words.set(en, de);
        check("texts: the chosen language, what it lacks from the first one, an unknown name as it is",
              words.filled("> {text.menu.start} <") == "> Los <" && words.filled("{text.win}") == "Sword = yours\nWell done" &&
              words.filled("{text.nope} {time}") == "nope {time}" && words.missing() == std::vector<std::string>{"item.sword", "win"});
        words.set({{"a", "{text.b}"}, {"b", "{text.a}"}}, {});
        check("texts: two that name each other come to an end", !words.filled("{text.a}").empty());
        words.set(en, de);

        auto doc = parse_ui_document("button id=start text=\"{text.menu.start}\"\nlabel id=ammo text=\"{text.hud.ammo}\"\n"
                                     "label id=thing text=\"{item.name}\"\nslots id=bag cols=1 rows=1 bind=player.inventory\n");
        const auto live = [](const std::string& s) {
            UiValue v;
            v.found = true;
            if (s == "item.name") v.text = "{text.item.sword}";
            else v.value = s == "player.ammo" ? 17 : 90;
            return v;
        };
        const auto slots = [](const std::string&) { return std::vector<UiSlot>{{"{text.item.sword}", 1, ""}}; };
        refresh_ui_bindings(*doc, live, slots, {}, words);
        check("texts: in a document, with live values in them, and in the names the game hands over",
              dynamic_cast<Button*>(doc->ids["start"])->text == "Los" && dynamic_cast<Label*>(doc->ids["ammo"])->text == "17 von 90" &&
              dynamic_cast<Label*>(doc->ids["thing"])->text == "Sword" && doc->grids[0].grid->slots[0].name == "Sword");
        words.set(en, {});
        refresh_ui_bindings(*doc, live, slots, {}, words);
        check("texts: another language at the next frame", dynamic_cast<Button*>(doc->ids["start"])->text == "Start");
    }

    // A line to type into.
    {
        auto doc = parse_ui_document("input id=line w=300 h=40 max=6 hint=\"Your name\" bind=player.name\ninput id=sum w=90 h=40 numbers=1\n");
        auto* line = dynamic_cast<TextInput*>(doc->ids["line"]);
        auto* sum  = dynamic_cast<TextInput*>(doc->ids["sum"]);
        check("input: read, with its id", line && sum && doc->inputs.size() == 2 && line->hint == "Your name" && line->max == 6);
        const auto named = [](const std::string&) { UiValue v; v.found = true; v.text = "Mia"; return v; };
        refresh_ui_bindings(*doc, named, {}, {});
        check("input: shows the value it is bound to", line->text == "Mia");
        line->focused = true;
        line->text.clear();
        for (uint32_t c : {uint32_t('J'), uint32_t(0xF6), uint32_t(7), uint32_t('n'), uint32_t(0xDF), uint32_t('x')}) line->type(c);
        refresh_ui_bindings(*doc, named, {}, {});
        check("input: what is typed stays while typing; no control characters; only as much as fits", line->text == "J\xC3\xB6n\xC3\x9F");
        line->erase();
        line->erase();
        check("input: erased letter by letter, not byte by byte", line->text == "J\xC3\xB6");
        check("input: digits only, where it says so", !sum->type('a') && sum->type('7') && sum->text == "7");
        check("input: filled by the game, never with half a letter", set_ui_text(*doc, "line", "12345\xC3\xB6") && line->text == "12345");
        check("input: without an id it is reported", parse_ui_document("input w=90 h=40\n")->errors.size() == 1);
    }

    // A list that scrolls, with columns.
    {
        std::string file = "list id=shop anchor=top_left x=0 y=0 w=600 h=440 row=40 columns=\"name={text.item}; 2=Price:100:right\"\n"
                           "row list=shop text=\"Potion | 25 gold\"\nrow list=nowhere text=\"x\"\n";
        auto doc = parse_ui_document(file);
        check("list: a line for a list that is not there is reported", doc->errors.size() == 1 && doc->lists.size() == 1);
        ListView& l = *doc->lists[0].list;
        const auto none = [](const std::string&) { return UiValue{}; };
        TextTable words;
        words.set({{"item", "Thing"}, {"sword", "Sword"}}, {});
        const auto frame = [&] {
            refresh_ui_bindings(*doc, none, {}, {}, words);
            doc->canvas.layout(1920.0f, 1080.0f);
            l.tick(1.0f);
        };
        frame();
        check("list: lines and titles from the file", l.rows.size() == 1 && l.rows[0].name == "Potion" && ListView::cell(l.rows[0], "2") == "25 gold" && l.columns[0].title == "Thing");

        std::string many = "{text.sword} | 1 gold\n";
        for (int n = 1; n < 1000; ++n) many += "Thing " + std::to_string(n) + " | " + std::to_string(n) + " gold\n";
        check("list: a script gives it its lines", set_ui_text(*doc, "shop", many));
        frame();
        UiDrawList dl;
        l.paint(dl);
        size_t texts = 0, clips = 0;
        for (const auto& c : dl) { texts += c.type == UiCmdType::Text; clips += c.type == UiCmdType::Clip ? 1 : 0; }
        check("list: of 1,000 lines only those that are seen are drawn", l.rows.size() == 1000 && l.rows[0].name == "Sword" && l.fitting() == 10 && texts <= 2 + 2 * 12 && clips == 1);

        int clicked = -1;
        l.on_click = [&](int r) { clicked = r; };
        const auto click = [&](float x, float y) { doc->canvas.pointer_move(x, y); doc->canvas.pointer_button(true); doc->canvas.pointer_button(false); };
        click(50.0f, 40.0f + 40.0f * 2 + 5.0f);              // under the titles
        check("list: a click picks the line under it", clicked == 2 && l.shown() == 2);
        doc->canvas.pointer_wheel(-2.0f);
        frame();
        click(50.0f, 45.0f);
        check("list: the wheel moves it, a click after that picks what stands there", l.first() == 6.0f && clicked == 6);
        doc->canvas.pointer_wheel(100.0f);
        frame();
        check("list: not beyond its beginning", l.first() == 0.0f);
        clicked = -1;
        doc->canvas.pointer_move(595.0f, 45.0f);
        doc->canvas.pointer_button(true);
        doc->canvas.pointer_move(800.0f, 2000.0f);           // the bar is held, wherever the mouse goes
        frame();
        const float end = l.first();
        doc->canvas.pointer_button(false);
        check("list: its bar pulled down goes to the end, and is no click on a line", end == 990.0f && clicked == -1);
        l.scroll_to(0.0f, true);
        frame();
        doc->canvas.pointer_step({0, 0}, true);
        for (int n = 0; n < 25; ++n) { doc->canvas.pointer_step({0, 1}, false); frame(); }
        doc->canvas.pointer_button(true);
        doc->canvas.pointer_button(false);
        check("list: a gamepad goes down through all of it", clicked == 25 && l.first() == 16.0f);
        set_ui_text(*doc, "shop", "one\ntwo");
        frame();
        check("list: fewer lines, back to where there are some", l.first() == 0.0f && l.selected == -1);

        auto bag = parse_ui_document("list id=bag w=300 h=200 bind=player.inventory\nlabel id=t text=\"{bag.name} {bag.rows}\"\n");
        const auto slots = [](const std::string&) { return std::vector<UiSlot>{{"Rope", 2, "tool"}, {"Lamp", 1, "tool"}}; };
        bag->lists[0].list->selected = 1;
        refresh_ui_bindings(*bag, none, slots);
        check("list: bound to the game, its picked line in a text", dynamic_cast<Label*>(bag->ids["t"])->text == "Lamp 2" && !set_ui_text(*bag, "bag", "x"));
    }

    // Marks inside a text.
    {
        const MeasureText ten = [](const std::string& s, float, bool) { return 10.0f * static_cast<float>(s.size()); };
        auto l = lay_out("You have <c=#ff0000>12 <b>gold</></> <icon=a.png> now", 20.0f, false, 0.0f, ten);
        check("marks: colour, bold and an icon in one line",
              l.size() == 1 && l[0].pieces.size() == 6 && l[0].pieces[1].own_color && l[0].pieces[1].color.r == 1.0f && !l[0].pieces[1].bold &&
              l[0].pieces[2].bold && l[0].pieces[2].own_color && l[0].pieces[4].icon && l[0].pieces[4].text == "a.png" &&
              !l[0].pieces[5].own_color && close_to(l[0].w, 90 + 30 + 40 + 10 + 20 + 40));
        l = lay_out("a < b and <x> c", 20.0f, false, 0.0f, ten);
        check("marks: what is none stays text", l[0].pieces.size() == 1 && l[0].pieces[0].text == "a < b and <x> c");
        l = lay_out("one two <s=2>three</s> four\nfive", 20.0f, false, 80.0f, ten);
        check("marks: lines end between words, and at \\n", l.size() == 4 && l[0].pieces[0].text == "one two" && l[1].pieces[0].text == "three" && l[1].h == 40.0f && l[3].pieces[0].text == "five");
    }

    {   // The designer's side: the same file, changed one value at a time.
        const std::string file =
            "# ui/pause.ui -- the pause menu\r\n"
            "ui modal layer=30\r\n"
            "\r\n"
            "panel  id=dim     anchor=fill color=0,0,0,0.6   # behind it all\r\n"
            "label  id=title   anchor=center x=0 y=-210 w=480 h=80 text=\"Paused\" size=60 glow=2\r\n"
            "list   id=bag     anchor=top_left w=300 h=200\r\n"
            "row    list=bag   text=\"Potion | 3\"\r\n"
            "row    list=bag   text=\"Rope | 1\"\r\n"
            "button id=use     anchor=bottom_right x=-20 y=-20 w=200 h=50 text=\"Use {bag.name}\" does=\"use bag\"";
        UiSource s(file);
        check("source: what is read is written back, letter for letter", s.text() == file);
        check("source: its elements, in drawing order", s.elements() == std::vector<int>{3, 4, 5, 8} && s.kind(4) == "label" && s.get_or(4, "text", "") == "Paused");

        // A click on an element finds the line, and its place is the one the game draws it at.
        auto doc = parse_ui_document(file);
        doc->canvas.layout(1920.0f, 1080.0f);
        bool same = doc->placed.size() == 4;
        for (const auto& p : doc->placed) {
            const UiRect r = s.placed(p.line, 1920.0f, 1080.0f), &q = p.widget->rect;
            same = same && close_to(r.x, q.x) && close_to(r.y, q.y) && close_to(r.w, q.w) && close_to(r.h, q.h);
        }
        check("source: an element is where the game draws it", same);

        // Moved 100 to the right: one number of one line is another one.
        UiRect r = s.placed(4, 1920.0f, 1080.0f);
        r.x += 100.0f;
        s.place(4, r, 1920.0f, 1080.0f);
        std::string want = file;
        want.replace(want.find("x=0 y=-210"), 3, "x=100");
        check("source: moving writes one number and leaves the rest", s.text() == want);
        s.set(3, "color", std::string("0,0,0,0.8"));
        check("source: the comment behind a line stays", s.line(3) == "panel  id=dim     anchor=fill color=0,0,0,0.8   # behind it all");
        s.set(3, "radius", 8.0f);
        check("source: a new value goes before the comment", s.line(3) == "panel  id=dim     anchor=fill color=0,0,0,0.8 radius=8   # behind it all");
        s.remove(3, "radius");
        s.set(4, "text", std::string("Stop"));
        check("source: quotes stay quotes, unknown words stay", s.line(4) == "label  id=title   anchor=center x=100 y=-210 w=480 h=80 text=\"Stop\" size=60 glow=2");

        // Another anchor, another size: it stays where it is, on every one of them.
        bool stays = true;
        for (const char* a : kUiAnchors) {
            const UiRect was = s.placed(4, 1920.0f, 1080.0f);
            s.set_anchor(4, a, 1920.0f, 1080.0f);
            const UiRect is = s.placed(4, 1920.0f, 1080.0f);
            stays = stays && s.get_or(4, "anchor", "") == a && close_to(was.x, is.x) && close_to(was.y, is.y) && close_to(was.w, is.w) && close_to(was.h, is.h);
        }
        check("source: hung from another point it stays where it is", stays);
        s.set_anchor(4, "bottom", 1920.0f, 1080.0f);
        const UiRect to{300.0f, 100.0f, 250.0f, 70.0f};
        s.place(4, to, 1920.0f, 1080.0f);
        const UiRect is = s.placed(4, 1920.0f, 1080.0f);
        check("source: a handle moves one edge", close_to(is.x, 300.0f) && close_to(is.y, 100.0f) && close_to(is.w, 250.0f) && close_to(is.h, 70.0f));

        s.rename(5, "goods");
        check("source: a new name is known everywhere in the file", s.get_or(6, "list", "") == "goods" && s.get_or(8, "text", "") == "Use {goods.name}" && s.get_or(8, "does", "") == "use goods");
        check("source: a name nobody has", s.free_id("use") == "use2" && s.free_id("x1") == "x1");
        s.set_rows(5, {"Potion | 4", "Rope | 1", "Iron | 7"});
        check("source: the lines of a list", s.rows(5) == std::vector<std::string>{"Potion | 4", "Rope | 1", "Iron | 7"} && s.kind(9) == "button");
        const int now = s.move(5, 3);
        check("source: a list takes its lines along", now == 3 && s.kind(4) == "row" && s.rows(3).size() == 3 && s.kind(7) == "panel" && parse_ui_document(s.text())->errors.empty());
        s.erase(3);
        check("source: and they go with it", s.elements().size() == 3 && s.text().find("row") == std::string::npos);
        s.set_option("pause", true);
        s.set_option("modal", false);
        s.set_option_value("layer", "5");
        const auto after = parse_ui_document(s.text());
        check("source: the screen's own options", s.line(1) == "ui pause layer=5" && after->pause && !after->modal && after->layer == 5);
        UiSource empty{std::string()};
        empty.set_option("modal", true);
        empty.insert(-1, "button id=a");
        check("source: an empty file", empty.text() == "ui modal\nbutton id=a\n");
    }

    // The engine's own texts.
    {
        bool same_braces = true, all_named = true;
        for (const auto& t : kEngineTexts) {
            same_braces = same_braces && text_check_detail::braces(t.en) == text_check_detail::braces(t.de);
            all_named = all_named && std::string_view(t.id).starts_with("engine.") && *t.en && *t.de;
        }
        check("engine's texts: every one in both languages, with the same values in it", same_braces && all_named && engine_texts("en")->size() == std::size(kEngineTexts));
        TextTable words;
        words.set({{"engine.use.talk", "Chat"}, {"item.torch", "Torch|big"}}, {{"item.torch", "Fackel"}}, "de");
        check("engine's texts: in the language that is chosen, the project's own words first",
              words.filled("{text.engine.use.open}") == "\xC3\x96" "ffnen" && words.filled("{text.engine.use.talk}") == "Reden" && words.filled(engine_says("engine.pick_up", {"{text.item.torch}"})) == "Fackel aufheben");
        words.set({{"engine.use.talk", "Chat"}}, {}, "fr");
        check("engine's texts: in English where there is no other", words.filled("{text.engine.use.talk}, {text.engine.use.open}") == "Chat, Open");
        words.set({}, {});
        check("engine's texts: also without any file, and what is filled in may be two things",
              words.filled("> " + engine_says("engine.players.asks_guild", {"Ann", "Owls"}) + " <") == "> Ann invites you to the guild Owls. <" && words.filled("{text.engine.level:7} {x}") == "Level 7 {x}");
        check("engine's texts: a word of the engine by its English", engine_text_id("engine.use.", "Open") == std::string("engine.use.open") && !engine_text_id("engine.use.", "Sing"));
    }
    // What is not translated.
    {
        const auto t = check_texts({{"en", {{"a", "Go {x}"}, {"b", "Stop"}}}, {"de", {{"a", "Los"}}}}, "en",
                                   {{"ui/m.ui", "# text=\"Not this\"\nlabel text=\"{text.a} 12 %\"\nbutton text=\"Quit {y}\"\nlabel text=\"{text.nope}\"\nlabel text=\"{text.engine.died}\"\n"}});
        check("texts: what a language lacks, and a value that is gone from one",
              t.languages.size() == 1 && t.languages[0].missing == std::vector<std::string>{"b"} && t.languages[0].other_braces == std::vector<std::string>{"a"});
        check("texts: names without a text and texts without a name, with their lines",
              t.unknown == std::vector<std::string>{"ui/m.ui, line 4: nope"} && t.fixed == std::vector<std::string>{"ui/m.ui, line 3: Quit {y}"});
    }
    // Other scripts.
    {
        const MeasureText ten = [](const std::string& s, float, bool) { float n = 0; for (const char c : s) n += (static_cast<unsigned char>(c) & 0xC0) != 0x80 ? 10.0f : 0.0f; return n; };
        const auto l = lay_out("\xD7\xA9\xD7\x9C <b>12</b> \xD7\x91", 20.0f, false, 0.0f, ten);       // shin lamed, 12 in bold, bet
        check("right to left: the first piece at the right, its letters turned, numbers not",
              l.size() == 1 && l[0].pieces.size() == 3 && l[0].pieces[0].text == " \xD7\x9C\xD7\xA9" && l[0].pieces[1].text == "12" && l[0].pieces[0].x > l[0].pieces[1].x && l[0].pieces[1].x > l[0].pieces[2].x);
        const auto zh = lay_out("\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C\xE3\x80\x82", 20.0f, false, 25.0f, ten);      // four signs and a full stop
        check("Chinese: a new line after any sign, but a full stop does not begin one", zh.size() == 3 && zh[0].pieces[0].text.size() == 6 && zh[2].pieces[0].text.size() == 6);
        check("the letters a text needs a font for", scripts_in("Gr\xC3\xBC\xC3\x9F" "e") == 0 && scripts_in("\xE4\xBD\xA0") == kScriptHan && scripts_in("\xE3\x81\x82") == kScriptKana && scripts_in("\xED\x95\x9C") == kScriptHangul);
    }
    // Who sees or hears less.
    {
        std::vector<std::string> wrong;
        const auto lines = parse_subtitles("1\r\n00:00:00,500 --> 00:00:02,800\r\n<i>Who</i> goes <b>there</b>?\r\n\r\n2\r\n00:00:02.000 --> 01:03.5\r\nMe\r\n\r\n3\nnonsense --> 4\nX\n", &wrong);
        check("subtitles: the lines of a .srt by time, what cannot be read is named", lines.size() == 2 && wrong.size() == 1 && wrong[0].rfind("line 10", 0) == 0 && lines[0].text == "Who goes <b>there</b>?" && close_to(lines[1].to, 63.5f));
        check("subtitles: what is said now, two at once", subtitle_at(lines, 0.2f).empty() && subtitle_at(lines, 2.5f) == "Who goes <b>there</b>?\nMe" && subtitle_at(lines, 5.0f) == "Me");
        const auto apart = [](ColorHelp weak, bool helped) {
            float c[2][3] = {{1.0f, 0.55f, 0.5f}, {0.6f, 0.95f, 0.65f}}, seen[2][3];     // the red and green of the engine's own screens
            for (int i = 0; i < 2; ++i) {
                if (helped) help_color(weak, c[i][0], c[i][1], c[i][2]);
                for (float& v : c[i]) v = std::pow(v, 2.2f);
                seen_with(weak, c[i], seen[i]);
            }
            float d = 0.0f;
            for (int i = 0; i < 3; ++i) { const float x = std::pow(seen[0][i], 1 / 2.2f) - std::pow(seen[1][i], 1 / 2.2f); d += x * x; }
            return std::sqrt(d);
        };
        float grey[3] = {0.5f, 0.5f, 0.5f};
        help_color(ColorHelp::WeakGreen, grey[0], grey[1], grey[2]);
        check("colours: red and green are further apart for weak eyes, grey stays grey",
              apart(ColorHelp::WeakRed, true) > 1.3f * apart(ColorHelp::WeakRed, false) && apart(ColorHelp::WeakGreen, true) > 1.3f * apart(ColorHelp::WeakGreen, false) && close_to(grey[0], 0.5f) && close_to(grey[1], 0.5f) && close_to(grey[2], 0.5f));
        auto doc = parse_ui_document("list id=l w=200 h=400 row=40\nbutton id=close name=\"{text.engine.use.close}\" text=\"x\"\ninput id=i hint=\"{text.engine.chat.hint}\"\n");
        for (int i = 0; i < 20; ++i) doc->lists[0].list->rows.push_back(ListView::read_row("Row"));
        doc->canvas.layout(1920, 1080);
        refresh_ui_bindings(*doc, [](const std::string&) { return UiValue{}; });
        const int before = doc->lists[0].list->fitting();
        doc->lists[0].list->text_scale = 2.0f;
        check("larger text: the lines of a list grow with it", before == 10 && doc->lists[0].list->fitting() == 5);
        check("a part has a name for a voice, and a hint may be a text", doc->names["close"] == "{text.engine.use.close}" && doc->inputs[0].input->hint == "Say something");
    }

    auto bad = parse_ui_document("ui modal sideways\nslider id=s\nlabel id=l anchor=middle text=hi\nbutton text=\"No id\"\n");
    check("bad lines are reported with their line numbers, the rest still builds",
          bad->errors.size() == 4 && bad->errors[0].rfind("line 1:", 0) == 0 && bad->errors[1].rfind("line 2:", 0) == 0 &&
          bad->ids.count("l") == 1);

    std::printf("\nuidoc_check: %d passed, %d failed\n", g_pass, g_fail);
    if (g_fail == 0) std::printf("ALL OK\n");
    return g_fail ? 1 : 0;
}
