// ============================================================================
// undo_check — undo and redo act on the object they were made for, and lose
// nothing of it.
//
// What went wrong before, each noticed late because the next step looked fine:
//   - "Create X" undid itself by NAME, and names are not unique: with two cubes
//     it removed the wrong one.
//   - Redoing "Create Cube" made a NEW cube. A component that had been added to
//     the first one was gone, and the step that adds it found nothing (#213).
//   - Creating a player makes three objects, and undo removed one of them.
//   - Deleting an object left everything below it in the scene: still drawn,
//     missing in the hierarchy, and saved with a parent that is not in the file.
//   - Play works on the scene itself. Delete an object, Play, Ctrl+Z, Stop: Stop put
//     back the scene without it, and the step that could bring it back was used up.
//     And a move made in Play, undone after Stop, moved the object to where the game
//     had it.
//
// The menu entries are ImGui code in the editor. What they do is here:
// Scene::RemoveEntities and PutBack, and the undo step made of the two.
// ============================================================================
#include "ecs/gameplay_life.h"
#include "ecs/world.h"
#include "ecs_bridge.h"
#include "edit_together.h"
#include "entity.h"
#include "entity_factory.h"
#include "group_drag.h"
#include "object_edits.h"
#include "objects_step.h"
#include "scene.h"
#include "scene_serializer.h"
#include "scene_snapshot.h"
#include "transform.h"
#include "mesh_renderer_component.h"
#include "undo_redo_manager.h"
#include "viewport_camera.h"
#include "why_unseen.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace schizo;
using editor::ObjectsStep;
using Object = std::shared_ptr<scene::Entity>;
using Scene  = std::shared_ptr<scene::Scene>;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

bool in_scene(const Scene& s, const Object& o) { return s->GetEntityById(o->GetId()) == o; }

// The scene as the hierarchy and the file see it: the objects in their order,
// each with its parent, its children in their order, and whether it is on.
std::string shape(const Scene& s) {
    std::string out;
    for (const auto& e : s->GetEntities()) {
        out += std::to_string(e->GetId()) + (e->IsActiveInHierarchy() ? "" : " off");
        if (e->GetParent()) out += " in " + std::to_string(e->GetParent()->GetId());
        for (const auto& c : e->GetChildren()) out += " +" + std::to_string(c->GetId());
        out += '\n';
    }
    return out;
}

std::string file_of(const Scene& s) {
    const auto path = std::filesystem::temp_directory_path() / "gws_undo_check.scene";
    if (!editor::SceneSerializer::SaveScene(path.string(), s)) return {};
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    in.close();
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return text;
}

// What the editor puts on the stack for a new object, and for Delete.
void made(editor::UndoRedoManager& undo, const Scene& s, std::vector<Object> objects, ObjectsStep::Changed changed = {}) {
    undo.PushExecuted(std::make_unique<ObjectsStep>(ObjectsStep::Kind::Made, s, std::move(objects), "Create", std::move(changed)));
}
void remove(editor::UndoRedoManager& undo, const Scene& s, std::vector<Object> objects, ObjectsStep::Changed changed = {}) {
    undo.ExecuteCommand(std::make_unique<ObjectsStep>(ObjectsStep::Kind::Deleted, s, std::move(objects), "Delete", std::move(changed)));
}

// Several objects are selected: which, how they follow a drag, and what of a change is for the others.
void several_at_once() {
    std::printf("\nSeveral objects at once:\n");
    auto s = std::make_shared<scene::Scene>("several");
    std::vector<Object> crates;
    editor::Selection   chosen;
    for (int i = 0; i < 10; ++i) {
        crates.push_back(s->CreateEntity("Crate"));
        crates.back()->GetTransform()->SetLocalPosition({static_cast<float>(i), 0.0f, 0.0f});
        chosen.add(crates.back()->GetId());
    }
    check(chosen.size() == 10 && chosen == crates.back()->GetId() && chosen.has(crates.front()->GetId()), "ten are selected, and the last one is the main one");
    chosen.toggle(crates.back()->GetId());
    check(chosen.size() == 9 && chosen == crates[8]->GetId(), "without the main one the one before it is");
    chosen.set({crates[0]->GetId(), crates[1]->GetId(), crates[0]->GetId()});
    check(chosen.size() == 2 && chosen == crates[0]->GetId(), "one that is named twice is selected once");
    chosen = crates[3]->GetId();
    check(chosen.size() == 1 && !chosen.has(crates[0]->GetId()), "a number that is assigned selects that one alone");

    for (const auto& c : crates) chosen.add(c->GetId());
    const auto child = s->CreateEntity("Lid");
    child->SetParent(crates[2]);
    child->GetTransform()->SetLocalPosition({0.0f, 1.0f, 0.0f});
    chosen.add(child->GetId());
    chosen.add(crates[9]->GetId());
    check(editor::top_objects(*s, chosen).size() == 10, "one below another that is selected goes along with it, and not a second time");

    editor::GroupDrag drag;
    drag.begin(*s, chosen);
    auto& main = *crates[9]->GetTransform();
    main.SetWorldPosition({9.0f, 5.0f, 2.0f});
    drag.follow(*s);
    bool kept = true;
    for (int i = 0; i < 10; ++i) kept = kept && glm::length(crates[i]->GetTransform()->GetWorldPosition() - glm::vec3(static_cast<float>(i), 5.0f, 2.0f)) < 1e-4f;
    check(kept && glm::length(child->GetTransform()->GetWorldPosition() - glm::vec3(2.0f, 6.0f, 2.0f)) < 1e-4f, "moved, they keep their distances");
    const auto came = drag.end();
    bool back = came.size() == 9;
    for (const auto& o : came) o.was.put(*s->GetEntityById(o.id));
    for (int i = 0; i < 9; ++i) back = back && glm::length(crates[i]->GetTransform()->GetWorldPosition() - glm::vec3(static_cast<float>(i), 0.0f, 0.0f)) < 1e-4f;
    check(back, "and each goes back to where it was");

    main.SetWorldPosition({9.0f, 0.0f, 0.0f});
    drag.begin(*s, chosen);
    main.SetWorldRotation(glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
    drag.follow(*s);
    check(glm::length(crates[8]->GetTransform()->GetWorldPosition() - glm::vec3(9.0f, 0.0f, 1.0f)) < 1e-4f, "turned, they go round the main one");
    drag.end();

    // A change of one, made to another.
    const Object a = crates[0], b = crates[1];
    a->GetTransform()->SetLocalPosition({1.0f, 2.0f, 3.0f});
    b->GetTransform()->SetLocalPosition({7.0f, 8.0f, 9.0f});
    const auto before = editor::ObjectState::of(*a);
    a->GetTransform()->SetLocalPosition({1.0f, 20.0f, 3.0f});
    a->SetName("Barrel");
    const auto made = editor::ObjectChange::between(before, editor::ObjectState::of(*a));
    const editor::ObjectChange same{editor::for_another(made.fields, editor::SceneSerializer::WriteSettings(*b)), {}, {}};
    check(same.apply(*b, true) && b->GetTransform()->GetLocalPosition() == glm::vec3(7.0f, 20.0f, 9.0f) && b->GetName() == "Crate",
          "of a position the axis that was changed is taken over, and the name is not");
    check(same.apply(*b, false) && b->GetTransform()->GetLocalPosition() == glm::vec3(7.0f, 8.0f, 9.0f), "and it has an undo of its own");

    // What lies in a frame on the picture. The camera looks along -z from ten metres away.
    for (int i = 0; i < 10; ++i) crates[i]->GetTransform()->SetWorldPosition({static_cast<float>(i) - 4.5f, 0.0f, 0.0f});
    const glm::mat4 see = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f) * glm::lookAt(glm::vec3(0, 0, 10), glm::vec3(0.0f), glm::vec3(0, 1, 0));
    const auto left = editor::objects_in_frame(*s, see, {1000.0f, 1000.0f}, {0.0f, 400.0f}, {499.0f, 600.0f}, 1000.0f);
    const auto none = editor::objects_in_frame(*s, see, {1000.0f, 1000.0f}, {0.0f, 0.0f}, {1000.0f, 300.0f}, 1000.0f);
    check(left.size() == 5 && none.empty(), "a frame round the left half takes the five that are there (" + std::to_string(left.size()) + ")");
}

// An object for each thing that can keep it off the picture: it is named, and its button ends it.
void why_not_seen() {
    std::printf("\nWhy can I not see this?\n");
    auto s = std::make_shared<scene::Scene>("unseen");
    editor::ViewportCamera camera;
    camera.LookAt({0.0f, 2.0f, 10.0f}, {0.0f, 0.0f, 0.0f});
    const auto cube = [&](const char* name) {
        const auto o = s->CreateEntity(name);
        o->AddComponent<scene::MeshRendererComponent>();
        return o;
    };
    const auto named = [&](const Object& o, const std::string& word) {
        const auto all = editor::why_unseen(s, o, camera, 16.0f / 9.0f);
        const auto it  = std::find_if(all.begin(), all.end(), [&](const auto& r) { return r.why.find(word) != std::string::npos; });
        if (all.size() != 1 || it == all.end()) {
            check(false, o->GetName() + ": " + word + " (" + std::to_string(all.size()) + " reasons, first: " + (all.empty() ? "none" : all.front().why) + ")");
            return;
        }
        if (it->change) it->change(*it->object);
        if (it->look) { auto c = camera; it->look(c); while (c.IsFlying()) c.Update(0.1f); check(editor::why_unseen(s, o, c, 16.0f / 9.0f).empty(), it->why); return; }
        check(editor::why_unseen(s, o, camera, 16.0f / 9.0f).empty(), it->why);
    };
    check(editor::why_unseen(s, cube("Seen"), camera, 16.0f / 9.0f).empty(), "one that is there has no reason");
    { const auto o = cube("Off");       o->SetActive(false);                                           named(o, "switched off"); }
    { const auto top = s->CreateEntity("Shelf"), o = cube("Cup"); o->SetParent(top); top->SetActive(false); named(o, "Shelf"); }
    { const auto o = cube("Flat");      o->GetTransform()->SetLocalScale({1.0f, 0.0f, 1.0f});          named(o, "size zero"); }
    { const auto o = s->CreateEntity("Nothing");                                                       named(o, "nothing to show"); }
    { const auto o = cube("No model");  o->SetMesh("assets/models/is_not_there.glb");                  named(o, "model is not there"); }
    { const auto o = cube("No colour"); o->GetComponent<scene::MeshRendererComponent>()->SetMaterialPath("assets/is_not_there.mat"); named(o, "material is not there"); }
    { const auto o = cube("Glass"); const auto r = o->GetComponent<scene::MeshRendererComponent>(); r->SetTransparent(true); r->SetColor(1.0f, 1.0f, 1.0f, 0.0f); named(o, "transparent"); }
    { const auto o = cube("Near only"); o->GetTransform()->SetLocalPosition({0, 0, -50}); o->GetComponent<scene::MeshRendererComponent>()->SetMaxViewDistance(20.0f); named(o, "only seen up to"); }
    { const auto o = cube("Behind");    o->GetTransform()->SetLocalPosition({0, 0, 60});               named(o, "behind you"); }
    { const auto o = cube("Beside");    o->GetTransform()->SetLocalPosition({80, 0, 0});               named(o, "beside the picture"); }
    { const auto o = cube("Far");       o->GetTransform()->SetLocalPosition({0, 0, -1.0e6f});          named(o, "further than the view"); }
    { const auto o = cube("Speck"); o->GetTransform()->SetLocalScale(glm::vec3(0.01f));                named(o, "smaller than a dot"); }
}

}  // namespace

int main() {
    spdlog::set_level(spdlog::level::warn);
    std::printf("=== undo_check ===\n\nTwo objects with one name:\n");
    {
        auto s = std::make_shared<scene::Scene>("names");
        editor::UndoRedoManager undo;
        auto first = s->CreateEntity("Cube"), second = s->CreateEntity("Cube");
        made(undo, s, {second});
        second->SetName("Boss Arena Pillar");
        undo.Undo();
        check(in_scene(s, first) && !in_scene(s, second), "undo takes out the one that was made, whatever it is called by now");
        undo.Redo();
        check(in_scene(s, second) && s->GetEntities().back() == second && second->GetName() == "Boss Arena Pillar", "redo brings the same one back, with its new name");
    }

    std::printf("\nCreate, add a component, undo twice, redo twice (#213):\n");
    for (const bool frames_between : {true, false}) {
        auto s = std::make_shared<scene::Scene>("components");
        editor::EcsSceneBridge bridge;
        editor::UndoRedoManager undo;
        const auto frame = [&] { if (frames_between) bridge.sync_and_run(s); };
        bridge.sync_and_run(s);
        auto cube = scene::EntityFactory::CreateCube(s);
        made(undo, s, {cube});
        bridge.sync_and_run(s);

        int nowhere = 0;   // the step found no place for the component
        const auto put = [&](bool there) {
            const auto at = bridge.components_of(*cube, /*make=*/true);
            if (!at) { ++nowhere; return; }
            const auto e = static_cast<ecs::Entity>(at.entity);
            if (there) at.world->add<ecs::Health>(e, ecs::Health{35.0f, 80.0f});
            else       at.world->remove<ecs::Health>(e);
        };
        put(true);
        undo.PushExecuted(std::make_unique<editor::FunctionCommand>([&] { put(true); }, [&] { put(false); }, "Add Health"));
        cube->GetTransform()->SetLocalPosition({3.0f, 4.0f, 5.0f});
        frame();

        undo.Undo(); frame();
        undo.Undo(); frame();
        const bool away = !in_scene(s, cube);
        undo.Redo(); frame();
        undo.Redo();
        bridge.sync_and_run(s);
        const auto at = bridge.components_of(*cube);
        const auto* health = at ? at.world->try_get<ecs::Health>(static_cast<ecs::Entity>(at.entity)) : nullptr;
        check(away && in_scene(s, cube) && nowhere == 0 && health && health->current == 35.0f && health->max == 80.0f &&
                  at.world == &bridge.world() && cube->GetTransform()->GetLocalPosition().y == 4.0f,
              std::string("the same cube, where it was, with its component") + (frames_between ? "" : ", also when no frame runs in between"));
    }

    std::printf("\nWhat is made or deleted together:\n");
    {
        auto s = std::make_shared<scene::Scene>("player");
        editor::UndoRedoManager undo;
        s->CreateEntity("Ground");
        const std::string empty = shape(s);
        auto player = scene::EntityFactory::CreatePlayer(s);
        std::vector<Object> three(s->GetEntities().begin() + 1, s->GetEntities().end());
        ObjectsStep::Objects told;
        int came = 0, went = 0;
        made(undo, s, three, [&](const ObjectsStep::Objects& o, bool here) { told = o; ++(here ? came : went); });
        const std::string with = shape(s);
        undo.Undo();
        check(three.size() == 3 && shape(s) == empty && went == 1 && told.size() == 3, "a player is its body, its picture and its camera: one undo takes out all three");
        undo.Redo();
        check(shape(s) == with && came == 1 && told.size() == 3 && told.front() == player, "one redo brings back all three, and the editor is told the one on top first");

        // Something is hung below it later. It is gone with the player, and back with it.
        auto sword = s->CreateEntity("Sword");
        sword->SetParent(three[1]);
        undo.Undo();
        check(!in_scene(s, sword) && sword->GetParent() == three[1], "what was hung below it since goes along");
        undo.Redo();
        check(in_scene(s, sword) && sword->GetParent() == three[1], "and comes back with it");
    }
    {
        auto s = std::make_shared<scene::Scene>("house");
        editor::UndoRedoManager undo;
        auto town = s->CreateEntity("Town"), before = s->CreateEntity("Inn"), house = s->CreateEntity("House"), after = s->CreateEntity("Mill");
        auto room = s->CreateEntity("Room"), lamp = s->CreateEntity("Lamp"), alone = s->CreateEntity("Well");
        for (const auto& e : {before, house, after}) e->SetParent(town);
        room->SetParent(house);
        lamp->SetParent(room);
        lamp->SetActive(false);
        for (const auto& e : s->GetEntities()) e->EnsurePermanentId();
        const std::string was = shape(s), file = file_of(s);

        remove(undo, s, {house});
        check(!in_scene(s, house) && !in_scene(s, room) && !in_scene(s, lamp) && s->GetEntityCount() == 4,
              "a deleted object goes with everything below it, and nothing else does");
        check(town->GetChildren().size() == 2 && house->GetParent() == nullptr && room->GetParent() == house,
              "its parent no longer has it, and what is below it still hangs on it");
        check(file_of(s).find("House") == std::string::npos && file_of(s).find("Lamp") == std::string::npos, "and the file has none of it");
        undo.Undo();
        check(shape(s) == was, "undo: every object in its place, between the same neighbours");
        check(!file.empty() && file_of(s) == file, "so the saved file is the same one, byte for byte");
        for (int i = 0; i < 25; ++i) { undo.Redo(); undo.Undo(); }
        check(shape(s) == was, "and after 25 times back and forth");

        // A parent and something below it, both chosen; and two with one parent.
        remove(undo, s, {lamp, house, room});
        check(s->GetEntityCount() == 4, "a parent and what is below it, chosen together");
        undo.Undo();
        check(shape(s) == was, "are back as they were");
        remove(undo, s, {after, before, alone});
        undo.Undo();
        check(shape(s) == was, "so are several children of one parent, whatever order they were chosen in");

        // The parent went another way meanwhile.
        remove(undo, s, {house});
        s->RemoveEntity(town);
        undo.Undo();
        check(in_scene(s, house) && in_scene(s, lamp) && house->GetParent() == nullptr && lamp->GetParent() == room, "whose parent is gone comes back without one");
    }
    {
        // Under a parent that is switched off, everything is off.
        auto s = std::make_shared<scene::Scene>("off");
        editor::UndoRedoManager undo;
        auto shed = s->CreateEntity("Shed"), crate = s->CreateEntity("Crate"), nail = s->CreateEntity("Nail");
        crate->SetParent(shed);
        nail->SetParent(crate);
        shed->SetActive(false);
        const std::string was = shape(s);
        remove(undo, s, {crate});
        undo.Undo();
        check(shape(s) == was && !nail->IsActiveInHierarchy() && nail->IsActive(), "below a parent that is off, it is off again");
    }

    std::printf("\nStop takes out what Play has made, and puts back what it deleted:\n");
    {
        // The steps can still be there; they must not take anything twice.
        auto s = std::make_shared<scene::Scene>("stop");
        editor::UndoRedoManager undo;
        auto old = s->CreateEntity("Old");
        const std::string was = shape(s);
        auto parent = s->CreateEntity("River"), child = s->CreateEntity("Water");
        child->SetParent(parent);
        const std::string with = shape(s);
        made(undo, s, {parent, child});
        child->SetParent(nullptr);
        s->SetEntities({old});
        undo.Undo();
        check(shape(s) == was, "undoing what Stop has undone already changes nothing");
        undo.Redo();
        check(shape(s) == with, "and redo still brings all of it back, hung as it was");

        remove(undo, s, {parent});
        s->SetEntities({old, parent, child});
        undo.Undo();
        check(shape(s) == with, "an object that is back already is not added twice");
    }

    std::printf("\nUndo while the game runs:\n");
    {
        auto s = std::make_shared<scene::Scene>("play");
        editor::UndoRedoManager undo;
        auto crate = s->CreateEntity("Crate"), barrel = s->CreateEntity("Barrel");
        int hill = 0;   // the ground: Stop leaves it as it is
        const auto move = [&](const Object& o, float to) {
            const float from = o->GetTransform()->GetLocalPosition().x;
            o->GetTransform()->SetLocalPosition({to, 0, 0});
            undo.PushExecuted(std::make_unique<editor::FunctionCommand>([o, to] { o->GetTransform()->SetLocalPosition({to, 0, 0}); },
                [o, from] { o->GetTransform()->SetLocalPosition({from, 0, 0}); }, "Move", /*stop_takes_it_back=*/true));
        };
        const auto dig = [&](int by) {
            undo.ExecuteCommand(std::make_unique<editor::FunctionCommand>([&hill, by] { hill += by; }, [&hill, by] { hill -= by; }, "Sculpt"));
        };
        scene::SceneSnapshot before;
        const auto play = [&] { before.take(s); undo.BeginPlay(); };
        const auto stop = [&] { before.put_back(); undo.EndPlay(); };

        move(barrel, 2.0f);
        remove(undo, s, {crate});
        const std::string was = shape(s);
        play();
        undo.Undo();
        check(!undo.CanUndo() && undo.GetUndoDescription() == "Undo" && !in_scene(s, crate) && barrel->GetTransform()->GetLocalPosition().x == 2.0f,
              "what was done before Play is not undone in it");
        move(barrel, 50.0f);
        auto shot = s->CreateEntity("Shot");
        made(undo, s, {shot});
        check(undo.GetUndoCount() == 4, "what is done in Play is on the list");
        undo.Undo();
        undo.Undo();
        check(!in_scene(s, shot) && barrel->GetTransform()->GetLocalPosition().x == 2.0f && !undo.CanUndo(), "and can be undone in it");
        undo.Redo();
        undo.Redo();
        check(in_scene(s, shot) && barrel->GetTransform()->GetLocalPosition().x == 50.0f, "and redone");
        stop();
        check(shape(s) == was && undo.GetUndoCount() == 2 && undo.GetUndoDescription() == "Undo: Delete", "after Stop, which has taken it back, it is off the list");
        undo.Undo();
        undo.Undo();
        check(in_scene(s, crate) && barrel->GetTransform()->GetLocalPosition().x == 0.0f, "and what was done before Play can be undone, with the values from before it");

        play();
        move(barrel, 7.0f);
        undo.Undo();
        stop();
        check(undo.CanRedo() && undo.GetUndoCount() == 0, "a Play that leaves nothing on the list");
        undo.Redo();
        undo.Redo();
        check(!in_scene(s, crate) && barrel->GetTransform()->GetLocalPosition().x == 2.0f, "leaves what could be redone before it");

        undo.Undo();
        play();
        move(barrel, 9.0f);
        dig(3);
        move(barrel, 11.0f);
        dig(5);
        undo.Undo();
        stop();
        check(hill == 3 && undo.GetUndoDescription() == "Undo: Sculpt" && undo.GetRedoDescription() == "Redo: Sculpt",
              "what Stop does not take back, the ground, stays on the list, undone or not");
        undo.Redo();
        const int dug = hill;
        undo.Undo();
        undo.Undo();
        check(dug == 8 && hill == 0 && undo.GetUndoDescription() == "Undo: Move", "and is undone after Stop");

        play();
        undo.Clear();      // another scene was opened
        move(barrel, 4.0f);
        undo.Undo();
        stop();
        check(!undo.CanUndo() && !undo.CanRedo(), "another scene while the game runs starts a new list");
        undo.EndPlay();    // Stop without a Play
        dig(1);
        check(undo.CanUndo(), "and it goes on as always");

        std::vector<std::unique_ptr<editor::EditorCommand>> both;
        both.push_back(std::make_unique<ObjectsStep>(ObjectsStep::Kind::Deleted, s, std::vector<Object>{barrel}, "Delete"));
        const bool all = editor::CommandGroup(std::move(both), "x").StopTakesItBack();
        both.clear();
        both.push_back(std::make_unique<ObjectsStep>(ObjectsStep::Kind::Deleted, s, std::vector<Object>{barrel}, "Delete"));
        both.push_back(std::make_unique<editor::FunctionCommand>([] {}, [] {}, "Sculpt"));
        check(all && !editor::CommandGroup(std::move(both), "x").StopTakesItBack(), "a step of several is taken back when all of them are");
    }

    std::printf("\nOutside the scene:\n");
    {
        auto s = std::make_shared<scene::Scene>("mine"), other = std::make_shared<scene::Scene>("other");
        auto theirs = other->CreateEntity("Theirs"), below = other->CreateEntity("Below");
        below->SetParent(theirs);
        auto mine = s->CreateEntity("Mine");
        const uint64_t shape_was = scene::detail::hierarchy_generation();
        s->RemoveEntity(nullptr);
        s->RemoveEntity(below);
        s->AddEntity(nullptr);
        check(below->GetParent() == theirs && in_scene(other, below) && s->GetEntityCount() == 1 &&
                  scene::detail::hierarchy_generation() == shape_was, "an object of another scene is left alone, with its parent");
        s->RemoveEntity(mine);
        s->RemoveEntity(mine);
        check(s->GetEntityCount() == 0, "removed twice is removed");

        // Destroy() marks both; the second is gone with the first and stays on it.
        auto tank = s->CreateEntity("Tank"), turret = s->CreateEntity("Turret");
        turret->SetParent(tank);
        tank->Destroy();
        turret->Destroy();
        s->Update(0.001f);
        check(s->GetEntityCount() == 0 && turret->GetParent() == tank, "destroyed in one frame, a parent and its child stay one thing");
    }

    std::printf("\nWhatever is deleted, undone and redone in whatever order:\n");
    {
        spdlog::set_level(spdlog::level::err);   // hanging one on what is below it is refused, with a warning
        std::mt19937 rng(18);
        auto s = std::make_shared<scene::Scene>("random");
        editor::UndoRedoManager undo;
        const auto any = [&] { return s->GetEntities()[rng() % s->GetEntities().size()]; };
        for (int i = 0; i < 60; ++i) s->CreateEntity("e");
        for (int i = 0; i < 200; ++i) any()->SetParent(any());
        for (int i = 0; i < 10; ++i) any()->SetActive(false);

        std::vector<std::string> done{shape(s)};   // the shape after each step, and which one is showing
        size_t at = 0;
        int wrong = 0, steps = 0, undone = 0;
        for (int i = 0; i < 4000; ++i) {
            const unsigned what = rng() % 5;
            if (what == 0 && s->GetEntityCount() > 5) {
                std::vector<Object> chosen;
                for (unsigned n = 1 + rng() % 4; n > 0; --n) chosen.push_back(any());
                remove(undo, s, chosen);
            } else if (what == 1 && s->GetEntityCount() < 120) {
                std::vector<Object> fresh;
                for (unsigned n = 1 + rng() % 4; n > 0; --n) {
                    fresh.push_back(s->CreateEntity("n"));
                    if (fresh.size() > 1 && rng() % 2) fresh.back()->SetParent(fresh[rng() % (fresh.size() - 1)]);
                }
                if (rng() % 2) fresh.front()->SetParent(any());
                made(undo, s, fresh);
            } else if (what == 2 || what == 3) {
                if (undo.CanUndo()) { undo.Undo(); ++undone; if (shape(s) != done[--at]) ++wrong; }
                continue;
            } else {
                if (undo.CanRedo()) { undo.Redo(); if (shape(s) != done[++at]) ++wrong; }
                continue;
            }
            ++steps;
            done.resize(++at);
            done.push_back(shape(s));
        }
        check(wrong == 0 && steps > 1000 && undone > 1000,
              std::to_string(steps) + " steps, " + std::to_string(undone) + " of them undone: the scene is each time what it was (" + std::to_string(wrong) + " wrong)");
    }

    std::printf("\nIn a large scene:\n");
    {
        auto s = std::make_shared<scene::Scene>("large");
        std::vector<Object> camps;
        for (int c = 0; c < 200; ++c) {
            camps.push_back(s->CreateEntity("Camp"));
            for (int i = 0; i < 99; ++i) s->CreateEntity("Tent")->SetParent(camps.back());
        }
        const std::string was = shape(s);
        const auto t0 = std::chrono::steady_clock::now();
        const auto gone = s->RemoveEntities(camps);
        const bool none = s->GetEntityCount() == 0;
        s->PutBack(gone);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        check(none && gone.objects.size() == 20000 && shape(s) == was && ms < 1000.0, "20,000 objects are out and back in " + std::to_string(ms) + " ms");
    }

    several_at_once();
    why_not_seen();

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail) std::printf("FAIL undo_check\n");
    return g_fail ? 1 : 0;
}
