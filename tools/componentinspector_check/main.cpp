// ============================================================================
// componentinspector_check -- the Inspector's Gameplay Components, used the way
// a person uses them: mouse events into the real section, over the real scene
// and components. No window and no GPU; ImGui only needs somewhere to put its
// draw data.
//
// Two things went wrong here without anybody noticing, so both are asserted:
//
//   - The section disappeared. main.cpp lost its one call when the code next to
//     it was rewritten, and for four months no gameplay component could be added
//     or changed in the editor. Nothing failed: a panel that is not drawn has no
//     symptom but its absence. Hence the look into main.cpp at the end.
//
//   - Its undo was wrong for any object with more than one component: a drag
//     made one step per frame, and redo wrote another component's bytes. And one
//     click can change several components (Equip: the bag, the equipment, the
//     attributes), so a step has to hold all of them or undoing it makes an item
//     twice.
//
// And three of the components on offer had no fields: whoever added one saw "(no
// inspector for this component)". So everything the list offers must have something
// to set, and what only the running game sets is not offered.
//
// Controls that did nothing were found by reading, twenty of them. So the editor's
// source is read here: what the Inspector sets, something else has to read, and no
// widget may get a null pointer for its value (Edit > Preferences did, and closed
// the editor every time it was opened).
// ============================================================================
#include "component_inspector.h"
#include "ecs_bridge.h"
#include "edit_coalescer.h"

#include "entity.h"
#include "scene.h"
#include "transform.h"

#include "ecs/authorable_components.h"
#include "ecs/components.h"
#include "ecs/gameplay_attributes.h"
#include "ecs/gameplay_combat.h"
#include "ecs/gameplay_inventory.h"
#include "ecs/gameplay_life.h"
#include "ecs/gameplay_perks.h"
#include "ecs/world.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <spdlog/spdlog.h>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace schizo;
namespace fs = std::filesystem;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The names called through an object: "light->GetRange()" gives GetRange.
void called_names(const std::string& s, std::set<std::string>& out) {
    const auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (size_t i = 1; i < s.size(); ++i) {
        if (!word(s[i]) || !(s[i - 1] == '.' || (s[i - 1] == '>' && i > 1 && s[i - 2] == '-'))) continue;
        size_t e = i;
        while (e < s.size() && word(s[e])) ++e;
        if (e < s.size() && s[e] == '(') out.insert(s.substr(i, e - i));
        i = e;
    }
}

// The widgets whose value is a null pointer: ImGui::Checkbox("Vsync", nullptr).
std::vector<std::string> null_values(const std::string& s) {
    std::vector<std::string> out;
    for (size_t at = s.find("::"); at != std::string::npos; at = s.find("::", at + 2)) {
        if (s.compare(at + 2, 6, "Number") != 0 && (at < 5 || s.compare(at - 5, 5, "ImGui") != 0)) continue;   // number_field.h
        bool widget = false;
        for (const char* w : {"Checkbox", "Number", "Slider", "Drag", "Input", "ColorEdit", "ColorPicker", "Combo", "RadioButton"})
            widget = widget || s.compare(at + 2, std::strlen(w), w) == 0;
        const size_t open = s.find('(', at);
        if (!widget || open == std::string::npos) continue;
        int depth = 0;
        bool text = false;
        for (size_t i = open + 1; i < s.size() && depth >= 0; ++i) {   // to the end of the label
            if (s[i] == '"' && s[i - 1] != '\\') text = !text;
            if (text) continue;
            depth += s[i] == '(' ? 1 : s[i] == ')' ? -1 : 0;
            if (s[i] != ',' || depth) continue;
            i = s.find_first_not_of(" \n", i + 1);
            if (i != std::string::npos && s.compare(i, 7, "nullptr") == 0) out.push_back(s.substr(at, i + 7 - at));
            break;
        }
    }
    return out;
}

constexpr float kWidth = 520.0f, kHeight = 9000.0f;   // tall: every component open at once, nothing scrolled away

// The editor around the section: what is selected, and the undo stack
// (main.cpp's PushComponentEditCommand, minus the editor).
struct Editor {
    struct Step { std::string what; scene::Entity* object; std::vector<uint8_t> before, after; };

    explicit Editor(editor::EcsSceneBridge& b) : bridge(b) {}

    editor::EcsSceneBridge&               bridge;
    std::vector<std::shared_ptr<scene::Entity>> objects;
    scene::Entity*                        selected = nullptr;
    editor::EditCoalescer                 edits;
    std::vector<Step>                     undo;
    ImGuiWindow*                          window = nullptr;
    int                                   ui_errors = 0;
    bool                                  with_undo = true;   // false: during Play
    bool                                  playing = false;

    void push(editor::CoalescedEdit e) {
        Step s;
        s.what = editor::keep_changed_components(e);
        s.object = nullptr;
        for (const auto& o : objects) if (o->GetId() == e.entity_id) s.object = o.get();
        s.before = std::move(e.before);
        s.after = std::move(e.after);
        undo.push_back(std::move(s));
    }
    bool apply(const Step& s, bool forward) {
        return editor::apply_component_state(bridge, *s.object, forward ? s.after : s.before);
    }

    void frame() {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(kWidth + 400.0f, kHeight);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(kWidth, kHeight));
        ImGui::Begin("Inspector", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
        window = ImGui::GetCurrentWindow();
        if (selected)
            editor::draw_ecs_component_inspector(bridge, *selected, playing, with_undo ? &edits : nullptr,
                                                 [this](const editor::CoalescedEdit& e) { push(e); });
        ImGui::End();
        if (auto e = edits.end_frame()) push(std::move(*e));
        ui_errors += ImGui::GetCurrentContext()->ErrorCountCurrentFrame;
        ImGui::Render();
        for (ImTextureData* t : *ImGui::GetDrawData()->Textures)   // "uploaded"
            if (t->Status == ImTextureStatus_WantDestroy) { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); }
            else if (t->Status != ImTextureStatus_OK)     { t->SetTexID(static_cast<ImTextureID>(1)); t->SetStatus(ImTextureStatus_OK); }
    }

    void mouse(ImVec2 at) { ImGui::GetIO().AddMousePosEvent(at.x, at.y); frame(); }
    void button(int b, bool down) { ImGui::GetIO().AddMouseButtonEvent(b, down); frame(); }
    void away() { mouse(ImVec2(kWidth + 300.0f, 5.0f)); }
    void click(ImVec2 at, int b = 0) { mouse(at); button(b, true); button(b, false); frame(); }

    // Where an item is: the mouse goes over the area until ImGui says it is on it.
    bool find(ImGuiID id, ImVec2& at, ImVec2 lo = ImVec2(60, 0), ImVec2 hi = ImVec2(60, kHeight)) {
        for (float y = lo.y + 3.0f; y < hi.y; y += 7.0f)
            for (float x = lo.x; x <= hi.x; x += 14.0f) {
                mouse(ImVec2(x, y));
                if (ImGui::GetCurrentContext()->HoveredId == id) { at = ImVec2(x, y); return true; }
            }
        return false;
    }
    ImGuiID id_of(std::initializer_list<const char*> path) const {
        ImGuiID id = window->ID;
        for (const char* p : path) id = ImHashStr(p, 0, id);
        return id;
    }
    // The item in the open popup.
    bool find_in_popup(const char* label, ImVec2& at) {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        if (g.OpenPopupStack.empty() || !g.OpenPopupStack.back().Window) return false;
        ImGuiWindow* p = g.OpenPopupStack.back().Window;
        const ImRect r = p->Rect();
        return find(ImHashStr(label, 0, p->ID), at, ImVec2(r.Min.x + 20, r.Min.y), ImVec2(r.Min.x + 20, r.Max.y));
    }

    template <typename T> T* get(scene::Entity* o) {
        const auto at = bridge.components_of(*o);
        return at ? at.world->try_get<T>(static_cast<ecs::Entity>(at.entity)) : nullptr;
    }
};

fs::path find_repo_root(fs::path start) {
    std::error_code ec;
    for (fs::path d = start; !d.empty(); d = d.parent_path()) {
        if (fs::is_directory(d / "editor" / "src", ec) && fs::is_directory(d / "tools", ec)) return d;
        if (d == d.parent_path()) break;
    }
    return {};
}

}  // namespace

int main(int, char** argv) {
    std::printf("=== componentinspector_check ===\n\n");
    spdlog::set_level(spdlog::level::warn);

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    auto scn = std::make_shared<scene::Scene>("test");
    editor::EcsSceneBridge bridge;
    Editor ed{bridge};
    auto make = [&](const char* name) {
        auto o = scn->CreateEntity(name);
        ed.objects.push_back(o);
        return o.get();
    };
    scene::Entity* hero  = make("Hero");
    scene::Entity* crate = make("Crate");
    scene::Entity* dummy = make("Dummy");
    scene::Entity* all   = make("All");
    scene::Entity* one   = make("One");
    bridge.sync_and_run(scn);

    const auto& kinds = ecs::authorable_components();
    ImVec2 at;

    // ---- 1. adding ----------------------------------------------------------
    std::printf("[1] adding a component\n");
    {
        ed.selected = hero;
        ed.frame();
        const ImGuiID add = ed.id_of({"+ Add Gameplay Component"});
        check(ed.find(add, at), "an object without components offers to add one");
        ed.click(at);
        ImGuiContext& g = *ImGui::GetCurrentContext();
        check(!g.OpenPopupStack.empty(), "the button opens the list");
        // Every registered component is in it.
        std::set<ImGuiID> in_list;
        if (!g.OpenPopupStack.empty() && g.OpenPopupStack.back().Window) {
            const ImRect r = g.OpenPopupStack.back().Window->Rect();
            for (float y = r.Min.y; y < r.Max.y; y += 5.0f) { ed.mouse(ImVec2(r.Min.x + 20, y)); if (g.HoveredId) in_list.insert(g.HoveredId); }
            std::string missing, wrong;
            for (const auto& ct : kinds)
                if (const bool there = in_list.count(ImHashStr(ct.name, 0, g.OpenPopupStack.back().Window->ID)) != 0; there != ct.offered)
                    (there ? wrong : missing) += " " + std::string(ct.name);
            check(missing.empty(), "the list has every component a person can set up" + (missing.empty() ? "" : " -- missing:" + missing));
            check(wrong.empty(), "and none that only the running game sets" + (wrong.empty() ? "" : " -- there:" + wrong));
        }
        check(ed.find_in_popup("Health", at), "Health is in it");
        ed.click(at);
        check(ed.get<ecs::Health>(hero) != nullptr, "clicking it puts it on the object");
        check(ed.undo.size() == 1 && ed.undo.back().what == "Add Health", "that is one undo step, \"Add Health\"");
        ed.apply(ed.undo.back(), false);
        check(!ed.get<ecs::Health>(hero), "undone, it is gone");
        ed.apply(ed.undo.back(), true);
        check(ed.get<ecs::Health>(hero) != nullptr, "redone, it is back");
    }

    // ---- 2. a drag, with other components on the object ----------------------
    std::printf("[2] dragging a value\n");
    {
        const auto he = static_cast<ecs::Entity>(bridge.ecs_entity_id(hero->GetTransform()));
        for (const char* n : {"Movement", "Save Id", "Attributes", "Inventory"}) ecs::find_authorable(n)->add(bridge.world(), he);
        ed.undo.clear();
        ed.away();
        const float was = ed.get<ecs::Health>(hero)->max;
        check(ed.find(ed.id_of({"Health", "max"}), at), "Health's max is in the section");
        ed.button(0, true);
        for (int i = 1; i <= 12; ++i) ed.mouse(ImVec2(at.x + 6.0f * i, at.y));
        check(ed.undo.empty(), "no undo step while the mouse is down");
        ed.button(0, false);
        ed.frame();
        const float now = ed.get<ecs::Health>(hero)->max;
        check(now > was, "the drag changed it (" + std::to_string(was) + " -> " + std::to_string(now) + ")");
        check(ed.undo.size() == 1, "the whole drag is ONE undo step (" + std::to_string(ed.undo.size()) + ")");
        if (ed.undo.size() == 1) {
            const auto step = ed.undo.back();
            check(step.what == "Edit Health", "named after what was edited (" + step.what + ")");
            // Something else on the object changes afterwards: undoing the drag must not touch it.
            ed.get<ecs::Inventory>(hero)->max_slots = 77;
            check(ed.apply(step, false) && ed.get<ecs::Health>(hero)->max == was, "undo gives the value from before the drag");
            check(ed.get<ecs::Inventory>(hero)->max_slots == 77, "and leaves the object's other components alone");
            check(ed.apply(step, true) && ed.get<ecs::Health>(hero)->max == now, "redo gives the dragged value");
        }
    }

    // ---- 3. removing ---------------------------------------------------------
    std::printf("[3] removing a component\n");
    {
        ed.undo.clear();
        ed.away();
        const float max = ed.get<ecs::Health>(hero)->max;
        check(ed.find(ed.id_of({"Health", "Health"}), at), "Health has its header");
        ed.click(at, 1);
        check(ed.find_in_popup("Remove Component", at), "right click on it offers to remove it");
        ed.click(at);
        check(!ed.get<ecs::Health>(hero), "and that removes it");
        check(ed.undo.size() == 1 && ed.undo.back().what == "Remove Health", "as one undo step, \"Remove Health\"");
        if (!ed.undo.empty()) ed.apply(ed.undo.back(), false);
        const auto* h = ed.get<ecs::Health>(hero);
        check(h && h->max == max, "undo brings it back with its values");
    }

    // ---- 4. one click, several components ------------------------------------
    std::printf("[4] one click that changes several components\n");
    {
        bridge.make_gameplay_dummy(dummy->GetTransform());
        ed.selected = dummy;
        ed.undo.clear();
        ed.away();
        auto swords = [&] {
            int n = 0;
            for (const auto& i : ed.get<ecs::Inventory>(dummy)->items) if (i.def_id == "sword_iron") n += i.quantity;
            for (const auto& s : ed.get<ecs::Equipment>(dummy)->slots) if (s.item.def_id == "sword_iron") n += s.item.quantity;
            return n;
        };
        auto attack = [&] { return ed.get<ecs::AttributeSet>(dummy)->get("AttackPower"); };
        const float attack_was = attack();
        size_t row = 0;
        for (const auto& i : ed.get<ecs::Inventory>(dummy)->items) { if (i.def_id == "sword_iron") break; ++row; }
        const int n = static_cast<int>(row);
        const ImGuiID equip = ImHashStr("Equip", 0, ImHashData(&n, sizeof n, ed.id_of({"Inventory"})));
        ImVec2 top;
        check(ed.find(ed.id_of({"Inventory", "Inventory"}), top), "the Inventory is shown");
        check(ed.find(equip, at, ImVec2(100, top.y), ImVec2(400, top.y + 160)), "the sword in it can be equipped");
        ed.click(at);
        check(ed.get<ecs::Equipment>(dummy)->slots.size() == 1 && swords() == 1, "it moves from the bag into the hand");
        check(attack() > attack_was, "and its bonus arrives");
        check(ed.undo.size() == 1, "one undo step (" + std::to_string(ed.undo.size()) + (ed.undo.empty() ? "" : ": " + ed.undo.back().what) + ")");
        if (!ed.undo.empty()) ed.apply(ed.undo.back(), false);
        check(ed.get<ecs::Equipment>(dummy)->slots.empty() && swords() == 1, "undone, the sword is in the bag, once");
        check(attack() == attack_was, "and the bonus is gone");
    }

    // ---- 5. what only a running game can finish --------------------------------
    std::printf("[5] buttons that need a running game\n");
    {
        ed.selected = dummy;
        ed.undo.clear();
        ed.edits = {};
        auto play = [&](bool on) { ed.playing = on; ed.with_undo = !on; ed.away(); };
        auto health = [&] { return ed.get<ecs::AttributeSet>(dummy)->find("Health"); };
        health()->current = 10.0f;
        size_t row = 0;
        for (const auto& i : ed.get<ecs::Inventory>(dummy)->items) { if (i.def_id == "potion_hp") break; ++row; }
        const int n = static_cast<int>(row);
        const ImGuiID use = ImHashStr("Use", 0, ImHashData(&n, sizeof n, ed.id_of({"Inventory"})));
        const ImGuiID attack = ed.id_of({"Combat Actor", "Test attack"}), send = ed.id_of({"State Machine", "Send event"});
        auto attacking = [&] { return ed.get<ecs::CombatActor>(dummy)->state != ecs::CombatState::Idle; };
        const size_t potions = ed.get<ecs::Inventory>(dummy)->items.size();

        // Where they are: in Play, where the mouse finds them.
        play(true);
        ImVec2 use_at, attack_at, send_at, top;
        check(ed.find(ed.id_of({"Inventory", "Inventory"}), top) &&
              ed.find(use, use_at, ImVec2(100, top.y), ImVec2(400, top.y + 160)) && ed.find(attack, attack_at) &&
              ed.find(send, send_at, ImVec2(180, 0), ImVec2(180, kHeight)), "in Play all three are there");

        play(false);
        for (const ImVec2& p : {use_at, attack_at, send_at}) ed.click(p);
        check(health()->current == 10.0f && ed.get<ecs::Inventory>(dummy)->items.size() == potions && !attacking() && ed.undo.empty(),
              "while editing, Use, Test attack and Send event do nothing");
        ed.mouse(attack_at);
        for (int i = 0; i < 90; ++i) ed.frame();
        const ImGuiWindow* tip = nullptr;
        for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
            if (w->Active && !w->Hidden && (w->Flags & ImGuiWindowFlags_Tooltip)) tip = w;
        check(tip != nullptr, "and say why when the mouse is over one");

        play(true);
        ed.click(use_at);
        check(health()->current == 50.0f, "in Play, the potion heals");
        ed.click(attack_at);
        check(attacking(), "and the attack starts");
        ed.get<ecs::CombatActor>(dummy)->state = ecs::CombatState::Idle;
        play(false);
        ed.undo.clear();
    }

    // ---- 6. the object is left, deleted, brought back -------------------------
    std::printf("[6] the object does not stay where it was\n");
    {
        // Typing, then another object is selected without leaving the field.
        const auto ce = static_cast<ecs::Entity>(bridge.ecs_entity_id(crate->GetTransform()));
        ecs::find_authorable("Health")->add(bridge.world(), ce);
        ed.selected = hero;
        ed.undo.clear();
        ed.away();
        const float was = ed.get<ecs::Health>(hero)->max;
        ed.find(ed.id_of({"Health", "max"}), at);
        ed.button(0, true);
        for (int i = 1; i <= 5; ++i) ed.mouse(ImVec2(at.x + 6.0f * i, at.y));
        const float now = ed.get<ecs::Health>(hero)->max;
        ed.selected = crate;
        ed.frame();
        ed.button(0, false);
        check(ed.undo.size() == 1 && ed.undo.back().object == hero, "another object selected in mid-drag: the step belongs to the one that was edited");
        if (ed.undo.size() == 1) {
            const auto step = ed.undo.back();
            ed.apply(step, false);
            check(ed.get<ecs::Health>(hero)->max == was, "undo gives its value back");
            ed.apply(step, true);
            check(ed.get<ecs::Health>(hero)->max == now, "redo its own dragged value, not the other object's");

            // Deleted: nothing to write to. Its deletion undone: a new ECS
            // entity for the same object, and the step still finds it.
            auto keep = ed.objects[0];
            const uint32_t id_was = bridge.ecs_entity_id(hero->GetTransform());
            scn->RemoveEntity(keep);
            bridge.sync_and_run(scn);
            check(!ed.apply(step, false), "deleted, the step says it could not be applied");
            scn->AddEntity(keep);
            bridge.sync_and_run(scn);
            check(bridge.ecs_entity_id(hero->GetTransform()) != id_was, "its deletion undone, the object has a new ECS entity");
            const auto* bag = ed.get<ecs::Inventory>(hero);
            check(bag && bag->max_slots == 77, "with the components it had");
            check(ed.apply(step, false) && ed.get<ecs::Health>(hero) && ed.get<ecs::Health>(hero)->max == was, "and the step is applied to that one");
        }

        ed.selected = hero;
        ed.undo.clear();
        ed.away();
        ed.find(ed.id_of({"Health", "max"}), at);
        ed.button(0, true);
        for (int i = 1; i <= 5; ++i) ed.mouse(ImVec2(at.x + 6.0f * i, at.y));
        ed.selected = nullptr;
        ed.frame();
        check(ed.undo.size() == 1, "nothing selected any more in mid-drag: the step is there at once");
        ed.button(0, false);
    }

    // ---- 7. the object is switched off ----------------------------------------
    std::printf("[7] a switched-off object\n");
    {
        auto active = [&](bool on) { crate->SetActive(on); bridge.sync_and_run(scn); };
        auto max = [&] { const auto* h = ed.get<ecs::Health>(crate); return h ? h->max : -1.0f; };
        ed.selected = crate;
        ed.undo.clear();
        const float was = max();
        active(false);
        ed.away();
        check(ed.find(ed.id_of({"Health", "max"}), at), "its components are shown");
        ed.button(0, true);
        for (int i = 1; i <= 5; ++i) ed.mouse(ImVec2(at.x + 6.0f * i, at.y));
        ed.button(0, false);
        ed.frame();
        const float now = max();
        check(now > was && ed.undo.size() == 1, "and can be changed, as one undo step");
        if (!ed.undo.empty()) {
            check(ed.apply(ed.undo.back(), false) && max() == was, "undone");
            check(ed.apply(ed.undo.back(), true) && max() == now, "redone");
        }
        active(true);
        check(bridge.ecs_entity_id(crate->GetTransform()) != editor::kNoEcsEntity && max() == now, "switched on, it is in the game with the new value");

        // Without components, nothing waits for it when it is switched off: undo makes the place.
        ed.undo.clear();
        ed.away();
        ed.find(ed.id_of({"Health", "Health"}), at);
        ed.click(at, 1);
        if (ed.find_in_popup("Remove Component", at)) ed.click(at);
        check(!ed.get<ecs::Health>(crate) && ed.undo.size() == 1, "its only component removed");
        active(false);
        check(!ed.undo.empty() && ed.apply(ed.undo.back(), false) && max() == now, "and switched off: undo still brings it back");
        active(true);
        check(max() == now, "and it is there when it is switched on");
    }

    // ---- 8. every component ---------------------------------------------------
    std::printf("[8] all %d components on one object\n", static_cast<int>(kinds.size()));
    {
        const auto ae = static_cast<ecs::Entity>(bridge.ecs_entity_id(all->GetTransform()));
        for (const auto& ct : kinds) ct.add(bridge.world(), ae);
        ed.selected = all;
        ed.undo.clear();
        ed.ui_errors = 0;
        ed.away();
        // The mouse down the whole panel: every id it meets, and those two
        // items have at once -- dragging one of the two would edit the other.
        std::set<ImGuiID> seen;
        std::string twice;
        auto sweep = [&](scene::Entity* o) {
            ed.selected = o;
            ImGuiContext& g = *ImGui::GetCurrentContext();
            std::string under;
            for (float y = 3.0f; y < kHeight; y += 7.0f) {
                ed.mouse(ImVec2(60, y));
                ed.frame();
                if (!g.HoveredId) continue;
                for (const auto& ct : kinds) if (g.HoveredId == ed.id_of({ct.name, ct.name})) under = ct.name;
                if (g.HoveredIdPreviousFrameItemCount > 1 && !seen.count(g.HoveredId)) twice += " " + under + " (y " + std::to_string(static_cast<int>(y)) + ")";
                seen.insert(g.HoveredId);
            }
        };
        sweep(all);
        std::string missing;
        for (const auto& ct : kinds)
            if (!seen.count(ed.id_of({ct.name, ct.name}))) missing += " " + std::string(ct.name);
        check(missing.empty(), "each one is shown" + (missing.empty() ? "" : " -- missing:" + missing));
        seen.clear();
        sweep(dummy);   // its lists are filled: attributes, items, skills
        check(twice.empty(), "no two fields share an id, which would edit both" + (twice.empty() ? "" : " --" + twice));
        check(ed.ui_errors == 0, "ImGui has no complaint about any of them");
        check(ed.undo.empty(), "looking at them changes nothing");
    }

    // ---- 9. something to set in each ------------------------------------------
    std::printf("[9] the fields\n");
    {
        ecs::perk_def_registry().clear();
        for (const char* id : {"ember", "frost"}) {
            ecs::PerkDef d;
            d.id = d.name = id;
            ecs::perk_def_registry().push_back(d);
        }
        const auto one_entity = [&] { return static_cast<ecs::Entity>(bridge.ecs_entity_id(one->GetTransform())); };
        const ImGuiID add = ed.id_of({"+ Add Gameplay Component"});
        ed.selected = one;
        ed.away();
        std::string none;
        for (const auto& ct : kinds) {
            if (!ct.offered) continue;
            ct.add(bridge.world(), one_entity());
            ed.edits = {};
            const ImGuiID header = ed.id_of({ct.name, ct.name});
            bool field = false;
            for (float y = 3.0f; y < 900.0f && !field; y += 7.0f) {
                ed.mouse(ImVec2(60, y));
                const ImGuiID id = ImGui::GetCurrentContext()->HoveredId;
                if (id == add) break;
                field = id && id != header;
            }
            if (!field) none += " " + std::string(ct.name);
            ct.remove(bridge.world(), one_entity());
        }
        ed.edits = {};
        check(none.empty(), "every component on offer has something to set" + (none.empty() ? "" : " -- not:" + none));

        // Mortal: what it drops.
        for (const char* n : {"Mortal", "Attributes"}) ecs::find_authorable(n)->add(bridge.world(), one_entity());
        ed.undo.clear();
        ed.away();
        check(ed.find(ed.id_of({"Mortal", "Add item"}), at), "Mortal: a list of what it drops");
        ed.click(at);
        const auto* m = ed.get<ecs::Mortal>(one);
        check(m->loot.size() == 1 && !m->loot[0].item_id.empty() && ed.undo.size() == 1 && ed.undo.back().what == "Edit Mortal",
              "one click adds an item to it, as one undo step");
        check(ed.find(ed.id_of({"Mortal", "comes back"}), at), "whether it comes back");
        ed.click(at);
        check(m->respawns && !ed.find(ed.id_of({"Mortal", "body stays"}), at), "it does: then no body stays");
        if (ed.undo.size() == 2) {
            ed.apply(ed.undo[1], false);
            ed.apply(ed.undo[0], false);
        }
        m = ed.get<ecs::Mortal>(one);
        check(m->loot.empty() && !m->respawns, "both undone");
        ecs::find_authorable("Mortal")->remove(bridge.world(), one_entity());

        // Perks: from the project's list, each of them once.
        ecs::find_authorable("Perks")->add(bridge.world(), one_entity());
        ed.undo.clear();
        ed.away();
        for (int i = 0; i < 3; ++i)
            if (ed.find(ed.id_of({"Perks", "Add perk"}), at)) ed.click(at);
        check(ed.get<ecs::Perks>(one)->ids == std::vector<std::string>{"ember", "frost"} && ed.undo.size() == 2,
              "Perks: both of the project's can be added, and none twice");
        const int first = 0;
        check(ed.find(ImHashStr("x", 0, ImHashData(&first, sizeof first, ed.id_of({"Perks"}))), at, ImVec2(60, 0), ImVec2(500, 200)), "each with an x");
        ed.click(at);
        check(ed.get<ecs::Perks>(one)->ids == std::vector<std::string>{"frost"}, "that takes it off again");
    }

    // ---- what it costs ---------------------------------------------------------
    {
        ed.away();
        auto time = [&](scene::Entity* o, bool with_undo = true) {
            ed.selected = o;
            ed.with_undo = with_undo;
            for (int i = 0; i < 20; ++i) ed.frame();
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 300; ++i) ed.frame();
            return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 300.0;
        };
        const double none = time(nullptr), d0 = time(dummy, false), d = time(dummy), a = time(all);
        std::printf("  a frame of the panel: %.0f us empty, %.0f us with the test dummy (%.0f us without undo), %.0f us with all components\n", none, d, d0, a);
    }

    // ---- 10. the Inspector draws it --------------------------------------------
    const fs::path root = find_repo_root(fs::absolute(fs::path(argv[0])).parent_path());
    std::printf("[10] the editor's Inspector\n");
    {
        if (root.empty()) std::printf("  SKIP needs a source checkout\n");
        else {
            std::ifstream in(root / "editor" / "src" / "inspector_panel.cpp");
            bool in_inspector = false, called = false;
            for (std::string l; std::getline(in, l);) {
                if (l.rfind("void ", 0) == 0) in_inspector = l.find("ShowInspector(") != std::string::npos;
                const size_t c = l.find("draw_ecs_component_inspector("), rem = l.find("//");
                if (in_inspector && c != std::string::npos && (rem == std::string::npos || rem > c)) called = true;
            }
            check(called, "ShowInspector in inspector_panel.cpp calls the section");
        }
    }

    // ---- 11. no control that does nothing ---------------------------------------
    std::printf("[11] no control that does nothing\n");
    if (root.empty()) std::printf("  SKIP needs a source checkout\n");
    else {
        const fs::path panel = root / "editor" / "src" / "inspector_panel.cpp", file = root / "editor" / "src" / "scene_serializer.cpp";
        std::set<std::string> set, read;
        called_names(read_file(panel), set);
        std::vector<std::string> null;
        for (const char* dir : {"editor", "engine"})
            for (const auto& e : fs::recursive_directory_iterator(root / dir)) {
                if (e.path().extension() != ".cpp" && e.path().extension() != ".h") continue;
                const std::string text = read_file(e.path());
                if (e.path() != panel && e.path() != file) called_names(text, read);
                for (std::string& w : null_values(text)) null.push_back(e.path().filename().string() + ": " + std::move(w));
            }
        // The colour temperature sets the colour; the moisture is read where the biome map is made, in biome.h itself;
        // a lake's seed is where the Inspector fills it from when its level is moved.
        read.insert({"GetTemperature", "Moisture", "GetSeed"});
        if (read.count("IsSimulated")) read.insert("IsDynamic");     // (IsSimulated: dynamic, and no trigger)
        std::string unread;
        size_t n = 0;
        for (const std::string& s : set) {
            if (s.size() < 4 || s.rfind("Set", 0) != 0 || !std::isupper(static_cast<unsigned char>(s[3]))) continue;
            ++n;
            const std::string what = s.substr(3);
            bool used = read.count(what) > 0;
            for (const char* how : {"Get", "Is", "Has", "Find"}) used = used || read.count(how + what) > 0;
            if (!used) unread += " " + what;
        }
        check(n > 50 && unread.empty(), "what the Inspector sets, something reads (" + std::to_string(n) + " settings)" + (unread.empty() ? "" : ": nothing reads" + unread));
        check(null.empty(), "every widget has a value" + (null.empty() ? std::string() : ": " + null.front()));
    }

    // ---- the same change on another object that is selected with it -------------
    {
        scene::Entity *a = make("A"), *b = make("B"), *c = make("C");
        bridge.sync_and_run(scn);
        const auto health = [&](scene::Entity* o) -> ecs::Health* {
            const auto at_o = bridge.components_of(*o, /*make=*/true);
            return at_o.world->try_get<ecs::Health>(static_cast<ecs::Entity>(at_o.entity));
        };
        for (auto [o, now, most] : {std::tuple{a, 50.0f, 100.0f}, {b, 70.0f, 200.0f}}) {
            const auto at_o = bridge.components_of(*o, /*make=*/true);
            auto& h = at_o.world->add<ecs::Health>(static_cast<ecs::Entity>(at_o.entity));
            h.current = now;
            h.max     = most;
        }
        editor::CoalescedEdit made;
        made.before = editor::component_state(bridge, *a);
        health(a)->max = 300.0f;
        made.after = editor::component_state(bridge, *a);
        bool whole = true;
        editor::apply_component_state(bridge, *b, editor::component_state_for_another(made, editor::component_state(bridge, *b), whole));
        check(whole && health(b)->max == 300.0f && health(b)->current == 70.0f, "of a component the field that was changed is changed on another object, and no other");
        editor::apply_component_state(bridge, *c, editor::component_state_for_another(made, editor::component_state(bridge, *c), whole));
        check(!health(c), "one without the component does not get it");
    }

    ImGui::DestroyContext();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail) std::printf("FAIL componentinspector_check\n");
    return g_fail ? 1 : 0;
}
