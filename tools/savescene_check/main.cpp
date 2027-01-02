// ============================================================================
// savescene_check — a save is all of a scene's files, or none of them.
//
// A scene is the .scene file, its gameplay components, its logic graph and the
// ground of every terrain. The gameplay file knows an object by its place in the
// scene (since 0.9.49 by its permanent ID), so the files only fit each other. Saving used to write them one after
// another and look at none of the results: with a write-protected gameplay file
// it reported success, and after the next load every object behind a removed one
// had its neighbour's components.
//
// What must hold when any one of them cannot be written: the old files are what
// they were, byte for byte; the editor still counts the scene as changed and
// keeps the file it had; and there is a reason to show.
//
// And what is not saved is not lost without a question: New Scene, Open Scene and
// closing the editor used to go ahead at once. The question is answered here with
// the mouse and the keys, as a person does.
//
// A file also stays what it was when it is opened and saved again, with whatever
// a newer editor has put into it, and what points at an object still finds it.
//
// Built from the editor's own editor_scene.cpp, scene_serializer.cpp,
// ecs_bridge.cpp and unsaved_question.cpp: no window, no GPU.
// ============================================================================
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "save_files.h"
#include "scene_serializer.h"
#include "sequence.h"
#include "timeline_panel.h"
#include "unsaved_question.h"
#include "world_streaming.h"
#include "mesh_renderer_component.h"
#include "camera_component.h"
#include "water_component.h"
#include "light_component.h"

#include "assets/permanent_id.h"
#include "ecs/components.h"
#include "ecs/world.h"
#include "entity.h"
#include "mesh_component.h"
#include "scene.h"
#include "script_component.h"
#include "terrain_component.h"
#include "transform.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace schizo;
namespace fs = std::filesystem;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// Every file of a folder, with what is in it.
std::map<std::string, std::string> all_of(const fs::path& dir) {
    std::map<std::string, std::string> m;
    for (const auto& f : fs::directory_iterator(dir)) m[f.path().filename().string()] = read(f.path());
    return m;
}

void protect(const fs::path& p, bool on) {
    fs::permissions(p, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                    on ? fs::perm_options::remove : fs::perm_options::add);
}

std::shared_ptr<scene::Entity> named(editor::EditorScene& s, const char* name) { return s.GetScene()->GetEntityByName(name); }

void set_health(editor::EcsSceneBridge& b, const std::shared_ptr<scene::Entity>& e, float v) {
    const auto at = b.components_of(*e, /*make=*/true);
    if (!at) return;
    ecs::Health h;
    h.current = h.max = v;
    at.world->add<ecs::Health>(static_cast<ecs::Entity>(at.entity), h);
}

float health(editor::EcsSceneBridge& b, const std::shared_ptr<scene::Entity>& e) {
    const auto at = e ? b.components_of(*e) : editor::EcsSceneBridge::Place{};
    const auto* h = at ? at.world->try_get<ecs::Health>(static_cast<ecs::Entity>(at.entity)) : nullptr;
    return h ? h->current : -1.0f;
}

// ---- the files by themselves --------------------------------------------------

void check_files(const fs::path& dir) {
    std::printf("\nThe files of one save:\n");
    const auto at = [&](const char* n) { return (dir / n).string(); };
    {
        scene::SaveFiles f;
        f.open(at("a.txt")) << "first";
        f.write(at("b.bin"), {{"se", 2}, {"cond", 4}});
        check(!fs::exists(dir / "a.txt") && !fs::exists(dir / "b.bin"), "nothing is in place before commit");
        check(f.commit() && read(dir / "a.txt") == "first" && read(dir / "b.bin") == "second", "commit puts them in place");
        check(all_of(dir).size() == 2, "and leaves nothing else behind");
    }
    const auto before = all_of(dir);
    {
        scene::SaveFiles f;
        f.open(at("a.txt")) << "changed";
        f.write(at("c.bin"), {{"new", 3}});
    }
    check(all_of(dir) == before, "a save that is given up leaves the folder as it was");

    // What a program that died in the middle of a save leaves behind.
    std::ofstream(dir / "a.txt.tmp") << "half";
    std::ofstream(dir / "a.txt.old.tmp") << "older";
    {
        scene::SaveFiles f;
        f.open(at("a.txt")) << "changed";
        f.remove(at("b.bin"));
        f.remove(at("never.there"));
        check(f.commit() && read(dir / "a.txt") == "changed", "the rests of a save that died are no obstacle");
        check(all_of(dir).size() == 1, "a file that is not needed any more goes, and so do the rests");
    }
    {
        scene::SaveFiles f;
        f.open(at("a.txt")) << "x";
        f.open(at("no folder/b.txt")) << "y";
        const bool ok = f.commit();
        check(!ok && f.error() == "b.txt could not be written: its folder does not exist", "it says why it did not work: " + f.error());
        check(read(dir / "a.txt") == "changed", "and the other file is what it was");
    }
    for (const auto& f : fs::directory_iterator(dir)) fs::remove(f.path());

    // Large files that would come out as they are: 40 MB, more than one piece for the threads.
    std::string big(40 * 1024 * 1024, 'g');
    for (size_t i = 0; i < big.size(); i += 4096) big[i] = static_cast<char>(i / 4096 % 251);
    using Kind = scene::SaveFiles::Kind;
    const auto put = [&](const fs::path& to, Kind kind = Kind::Original) -> size_t {     // how much of it was spared
        scene::SaveFiles f(kind);
        f.open((to / "s.scene").string()) << "names the other";
        f.write((to / "s.r32").string(), {{big.data(), 1000}, {big.data() + 1000, big.size() - 1000}});
        const size_t spared = f.spared();
        return f.commit() ? spared : size_t(-1);
    };
    const auto is_it = [&](const fs::path& in) { return read(in / "s.r32") == big; };
    check(put(dir) == 0 && is_it(dir), "a large file is written");
    const auto time = fs::last_write_time(dir / "s.r32");
    check(put(dir) == big.size() && is_it(dir) && fs::last_write_time(dir / "s.r32") == time, "and not again when it is as it was");
    int seen = 0;
    for (const size_t place : {size_t{0}, size_t{999}, size_t{1000}, size_t{16 * 1024 * 1024 + 5}, big.size() - 1}) {
        big[place] ^= 1;
        seen += put(dir) == 0 && is_it(dir);
    }
    std::swap(big[4096], big[4096 + 32]);
    seen += put(dir) == 0 && is_it(dir);
    check(seen == 6, "one byte is enough to write it");
    { std::ofstream(dir / "s.r32", std::ios::binary) << "somebody else"; }
    check(put(dir) == 0 && is_it(dir), "it is written when somebody else has changed it");
    fs::remove(dir / "s.r32");
    check(put(dir) == 0 && is_it(dir), "and when it is gone");
    {
        scene::SaveFiles f;
        f.write((dir / "s.r32").string(), {{big.data(), big.size()}});
        f.write((dir / "no folder" / "x").string(), {{"y", 1}});
        check(!f.commit() && is_it(dir) && put(dir) == big.size(), "a save that does not work leaves it alone");
    }
    // Copies for after a crash: each new one is made before the last one goes.
    for (const char* n : {"copy1", "copy2", "copy3"}) fs::create_directory(dir / n);
    check(put(dir / "copy1", Kind::Copy) == 0 && is_it(dir / "copy1"), "a copy never shares a file with the scene itself");
    check(put(dir / "copy2", Kind::Copy) == big.size() && is_it(dir / "copy2"), "the next copy shares what is as it was");
    fs::remove_all(dir / "copy1");
    big[5] ^= 1;
    check(is_it(dir / "copy2") == false && put(dir / "copy3", Kind::Copy) == 0 && is_it(dir / "copy3"), "and not what has changed");
    big[5] ^= 1;
    check(is_it(dir / "copy2"), "which stays as it was in the copy before");
    fs::remove_all(dir);
    fs::create_directories(dir);
}

// A ground that an editor before 0.9.55 would cut off says so in the file.
void check_large_ground(const fs::path& dir) {
    std::printf("\nA very large ground:\n");
    editor::EditorScene ed;
    auto ground = ed.GetScene()->CreateEntity("Ground");
    ground->AddComponent<scene::TerrainComponent>(2048, 1000.0f);
    const std::string file = (dir / "large.scene").string();
    check(ed.SaveScene(file) && editor::SceneSerializer::FormatOf(file) == 2, "2,048 cells a side: any editor since 0.9.49 opens it");
    const auto t = ground->GetComponent<scene::TerrainComponent>();
    t->Resize(4096, 1000.0f);
    for (int i = 0; i <= 4096; ++i) t->MutableHeights()[static_cast<size_t>(i) * 4097 + i] = static_cast<float>(i % 97);
    check(ed.SaveScene(file) && editor::SceneSerializer::FormatOf(file) == 3, "4,096 cells: only the newer ones");
    editor::EditorScene again;
    check(again.LoadScene(file) && named(again, "Ground")->GetComponent<scene::TerrainComponent>()->Heights() == std::as_const(*t).Heights(),
          "which have it as it was");
    t->Resize(64, 1000.0f);
    check(ed.SaveScene(file) && editor::SceneSerializer::FormatOf(file) == 2, "made small again, any editor");
}

// ---- the editor's scene -------------------------------------------------------

void check_scene(const fs::path& dir) {
    std::printf("\nA scene that cannot be saved:\n");
    const std::string path = (dir / "level.scene").string();
    editor::EcsSceneBridge bridge;
    editor::EditorScene ed;
    ed.SetEcsBridge(&bridge);
    for (const char* n : {"Crate", "Player", "Ground"}) ed.GetScene()->CreateEntity(n);
    auto ground = named(ed, "Ground");
    ground->AddComponent<scene::TerrainComponent>();
    std::fill(ground->GetComponent<scene::TerrainComponent>()->MutableHeights().begin(),
              ground->GetComponent<scene::TerrainComponent>()->MutableHeights().end(), 1.0f);
    bridge.sync_and_run(ed.GetScene());
    set_health(bridge, named(ed, "Crate"), 5.0f);
    set_health(bridge, named(ed, "Player"), 100.0f);
    ed.MarkModified();
    check(ed.SaveScene(path) && !ed.HasUnsavedChanges() && ed.GetSceneFilepath() == path, "(the scene is saved)");
    const auto saved = all_of(dir);
    std::string names;
    for (const auto& [n, text] : saved) names += " " + n;
    check(saved.size() == 4 && saved.count("level.scene.gameplay") && saved.count("level.scene.terrain_0.r32"),
          "all its files are there:" + names);

    // The fault: an object is removed, and the gameplay file cannot follow.
    ed.GetScene()->RemoveEntity(named(ed, "Crate"));
    std::fill(ground->GetComponent<scene::TerrainComponent>()->MutableHeights().begin(),
              ground->GetComponent<scene::TerrainComponent>()->MutableHeights().end(), 2.0f);
    bridge.sync_and_run(ed.GetScene());
    ed.MarkModified();
    const unsigned count = ed.SaveCount();
    for (const auto& [name, text] : saved) {
        protect(dir / name, true);
        const bool ok = ed.SaveScene(path);
        const std::string why = ed.SaveError();
        protect(dir / name, false);
        check(!ok && why == name + " is write-protected", name + " is write-protected: it is not saved, and says so (" + why + ")");
        check(all_of(dir) == saved, "  every file is what it was, and nothing else is there");
        check(ed.HasUnsavedChanges() && ed.GetSceneFilepath() == path && ed.SaveCount() == count, "  and the scene still counts as changed");
    }
#ifdef _WIN32
    // Another program has one open, as a virus scanner does for a moment. Linux replaces it all the same.
    for (const char* name : {"level.scene", "level.scene.gameplay", "level.scene.terrain_0.r32"}) {
        bool ok = false;
        { std::ifstream reader(dir / name); ok = ed.SaveScene(path); }
        check(!ok && ed.SaveError() == std::string(name) + " is in use by another program" && all_of(dir) == saved,
              "another program has it open: the files already replaced are put back (" + ed.SaveError() + ")");
    }
#endif
    const bool nowhere = ed.SaveScene((dir / "gone" / "level.scene").string());
    check(!nowhere && ed.HasUnsavedChanges() && ed.GetSceneFilepath() == path, "a folder that is not there: the scene keeps the file it had (" + ed.SaveError() + ")");

    {   // What was on the disk all the time is a whole scene.
        editor::EcsSceneBridge b;
        editor::EditorScene again;
        again.SetEcsBridge(&b);
        check(again.LoadScene(path) && health(b, named(again, "Player")) == 100.0f && health(b, named(again, "Crate")) == 5.0f,
              "opened again, each object has its own components");
    }

    check(ed.SaveScene(path) && !ed.HasUnsavedChanges() && ed.SaveError().empty() && ed.SaveCount() == count + 1, "nothing in the way any more: it is saved");
    const auto after = all_of(dir);
    check(after.size() == 4 && after.at("level.scene.terrain_0.r32") != saved.at("level.scene.terrain_0.r32"),
          "with the new ground");
    {
        editor::EcsSceneBridge b;
        editor::EditorScene again;
        again.SetEcsBridge(&b);
        check(again.LoadScene(path) && !named(again, "Crate") && health(b, named(again, "Player")) == 100.0f, "opened again, the player has its own Health");
    }

    std::printf("\nA copy for somebody else:\n");
    ed.MarkModified();
    check(ed.SaveCopy((dir / "__mp_session.scene").string()) && fs::exists(dir / "__mp_session.scene.gameplay") && fs::exists(dir / "__mp_session.scene.terrain_0.r32"),
          "a copy has all the files too");
    check(ed.GetSceneFilepath() == path && ed.HasUnsavedChanges(), "and the editor goes on with its own file, still unsaved");
}

// ---- the permanent IDs ---------------------------------------------------------

std::string replaced(std::string text, const std::string& what, const std::string& with) {
    const size_t at = text.find(what);
    return at == std::string::npos ? "(" + what + " is not in it)" : text.replace(at, what.size(), with);
}
// As text: on Windows a scene's lines end in CR LF.
std::string read_text(const fs::path& p) {
    std::ifstream f(p);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
void write(const fs::path& p, const std::string& text) { std::ofstream(p) << text; }

// The first line that is in one of two texts and not at that place in the other.
std::string difference(const std::string& a, const std::string& b) {
    size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
    if (i == a.size() && i == b.size()) return {};
    const auto line = [&](const std::string& s) { const size_t from = s.rfind('\n', i ? i - 1 : 0) + 1; return s.substr(from, s.find('\n', from) - from); };
    return " -- " + line(a) + "  |  " + line(b);
}

void check_ids(const fs::path& dir) {
    std::printf("\nObjects keep their IDs:\n");
    const fs::path file = dir / "ids.scene", other = dir / "again" / "ids.scene";
    fs::create_directories(dir / "again");
    editor::EcsSceneBridge bridge;
    editor::EditorScene ed;
    ed.SetEcsBridge(&bridge);
    for (const char* n : {"House", "Door", "Lamp"}) ed.GetScene()->CreateEntity(n);
    named(ed, "Door")->SetParent(named(ed, "House"));
    named(ed, "Lamp")->SetActive(false);
    bridge.sync_and_run(ed.GetScene());
    set_health(bridge, named(ed, "Door"), 30.0f);
    set_health(bridge, named(ed, "Lamp"), 7.0f);
    check(named(ed, "Door")->GetPermanentId() == 0, "a new object has none until it is saved");
    check(ed.SaveScene(file.string()), "(three objects saved)");
    const uint64_t door = named(ed, "Door")->GetPermanentId();
    check(door >= (1ull << 33) && door != named(ed, "House")->GetPermanentId(), "then each has one of its own");
    const std::string text = read_text(file), gameplay = read_text(dir / "ids.scene.gameplay"), id = gws::assets::permanent_id_text(door);
    check(text.rfind("SCENE_VERSION=2\n", 0) == 0 && text.find("[ENTITY_" + id + "]\n") != std::string::npos && gameplay.find("OBJECT " + id + "\n") != std::string::npos,
          "it stands in the scene and in the gameplay file (" + id + ")");

    bool threw = false;
    try { (void)std::stoul(id); } catch (const std::exception&) { threw = true; }
    check(threw, "an editor up to 0.9.48 reads it with std::stoul and refuses the scene, on every system");

    // A cutscene opens the door. Its window applies the values, as in the editor.
    editor::Sequence cutscene;
    cutscene.add_track(door, editor::TrackTarget::PositionY).curve.add({0.0f, 4.0f});
    const auto door_height_after_cutscene = [&](editor::EditorScene& s) {
        editor::TimelineState state;
        state.scrubbing = true;
        bool open = true;
        ImGui::GetIO().DisplaySize = ImVec2(900, 500);
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        editor::draw_timeline_panel(open, cutscene, state, s.GetScene(), 0, 0.0f);
        ImGui::EndFrame();
        const auto e = named(s, "Door");
        return e ? e->GetTransform()->GetLocalPosition().y : -1.0f;
    };
    const uint32_t was = named(ed, "Door")->GetId();
    editor::EcsSceneBridge b2;
    editor::EditorScene again;
    again.SetEcsBridge(&b2);
    check(again.LoadScene(file.string()) && named(again, "Door")->GetPermanentId() == door && named(again, "Door")->GetId() != was,
          "opened again, the door has the same one, though the editor counts it as another object");
    check(door_height_after_cutscene(again) == 4.0f, "and the cutscene still moves it");

    // What a newer editor has written, and this one does not know.
    named(again, "Door")->GetTransform()->SetLocalPosition(glm::vec3(0.0f));
    const std::string health = "Health\t";
    const size_t field = gameplay.find('\n', gameplay.find(health, gameplay.find("OBJECT " + id)));
    std::string newer = replaced(text, "ENTITY_COUNT=\n", "SKY_MOON=0.5,full\nENTITY_COUNT=\n");
    newer = replaced(newer, "PARENT_ID=", "PARENT_ID=");
    const size_t block = newer.find("\n\n", newer.find("NAME=Door"));
    newer.insert(block + 1, "HINGE=left,90\nHINGE_SOUND=creak.wav\n");
    newer += "[LAYERS]\nHouses=1\nTrees=2\n\n[NOTES]\nto do\n";
    std::string more = gameplay;
    more.insert(field, "0000803f");
    more.insert(more.find('\n', field) + 1, "Weather Sense\t0011aabb\n");
    write(file, newer);
    write(dir / "ids.scene.gameplay", more);
    check(again.LoadScene(file.string()) && ::health(b2, named(again, "Door")) == 30.0f && named(again, "Door")->GetParent() == named(again, "House"), "a file with lines of a newer version opens");
    check(again.SaveScene(other.string()), "(and is saved)");
    check(read_text(other) == newer, "the scene is what it was, those lines included" + difference(newer, read_text(other)));
    check(read_text(dir / "again" / "ids.scene.gameplay") == more, "and so is the gameplay file: a component it does not know, and a field that Health has gained" + difference(more, read_text(dir / "again" / "ids.scene.gameplay")));
    set_health(b2, named(again, "Door"), 31.0f);
    again.GetScene()->RemoveEntity(named(again, "Lamp"));
    check(again.SaveScene(other.string()) && read_text(dir / "again" / "ids.scene.gameplay").find("0000803f\nWeather Sense\t0011aabb\n") != std::string::npos, "also after the door's health was changed");
    const size_t lamp = newer.find("[ENTITY_", newer.find("NAME=Door"));
    const std::string fewer = newer.substr(0, lamp) + newer.substr(newer.find("[LAYERS]"));
    check(read_text(other) == fewer, "an object taken out takes its own lines along and changes no others" + difference(fewer, read_text(other)));

    // Newer than that: neither opened nor saved over.
    std::printf("\nA scene this version must not touch:\n");
    const auto refuses = [&](const fs::path& p, const std::string& with, const std::string& says, const char* what) {
        write(p, with);
        const auto open = again.GetScene();
        const bool opened = again.LoadScene(file.string());
        check(!opened && again.GetScene() == open && again.LoadError().find(says) != std::string::npos, std::string(what) + ": it is not opened (" + again.LoadError() + ")");
    };
    write(dir / "ids.scene.gameplay", gameplay);
    refuses(file, replaced(text, "SCENE_VERSION=2", "SCENE_VERSION=4"), "newer version", "a newer format");
    const bool saved = again.SaveScene(file.string());
    check(!saved && again.SaveError().find("newer version") != std::string::npos && read_text(file) == replaced(text, "SCENE_VERSION=2", "SCENE_VERSION=4"),
          "and another scene is not saved over it (" + again.SaveError() + ")");
    refuses(file, replaced(text, "NAME=Door\n", "<<<<<<< HEAD\nNAME=Door\n=======\nNAME=Gate\n>>>>>>> theirs\n"), "merge conflict", "half merged");
    write(file, text);
    refuses(dir / "ids.scene.gameplay", replaced(gameplay, "GAMEPLAY_VERSION=2", "GAMEPLAY_VERSION=3"), "gameplay file", "its gameplay file is newer");

    // Files from before there were such IDs.
    std::printf("\nA scene of version 0.9.48:\n");
    const std::string bytes = gameplay.substr(gameplay.find(health), field - gameplay.find(health)), quiet = replaced(gameplay.substr(gameplay.find(" off\n") + 5), "\n", "");
    write(file, "SCENE_NAME=old\nSKY_HDR=\nSKY_INTENSITY=1\nENTITY_COUNT=3\n\n"
                "[ENTITY_0]\nNAME=House\nID=11\nACTIVE=1\nTAG=\nLEFTOVER=1\n\n"
                "[ENTITY_1]\nNAME=Door\nID=12\nACTIVE=1\nTAG=\nPARENT_ID=11\n\n"
                "[ENTITY_2]\nNAME=Lamp\nID=14\nACTIVE=0\nTAG=\n");
    write(dir / "ids.scene.gameplay", "# GameWorldshaper gameplay components (entity-index keyed)\nENTITY 1\n" + bytes + "\nENTITY 2 off\n" + quiet + "\n");
    check(again.LoadScene(file.string()) && ::health(b2, named(again, "Door")) == 30.0f && ::health(b2, named(again, "Lamp")) == 7.0f && !named(again, "Lamp")->IsActive() &&
              named(again, "Door")->GetParent() == named(again, "House"), "opens with everything");
    cutscene.tracks()[0].entity_id = gws::assets::read_permanent_id("12");       // as its .seq file has it
    check(door_height_after_cutscene(again) == 4.0f, "a sequence saved with it moves its object, which it never did before");
    check(again.SaveScene(file.string()) && read_text(file).find("NAME=Door\nID=x12\n") != std::string::npos && read_text(file).find("PARENT_ID=x11\n") != std::string::npos &&
              read_text(file).find("LEFTOVER") == std::string::npos && read_text(dir / "ids.scene.gameplay").find("OBJECT x14 off\n") != std::string::npos, "saved, its objects keep the numbers they have in it");
    check(again.LoadScene(file.string()) && ::health(b2, named(again, "Lamp")) == 7.0f && door_height_after_cutscene(again) == 4.0f, "and opened once more it is all there");
    for (const auto& f : fs::directory_iterator(dir)) if (f.is_regular_file()) fs::remove(f.path());
}

// ---- World Streaming -----------------------------------------------------------

// Whether World Streaming is on, and where the camera is, is nothing the file
// has to know. It wrote what was far away as switched off, what had been switched
// off on purpose as on, and the places of a world it had moved.
void check_streaming(const fs::path& dir) {
    std::printf("\nWorld Streaming leaves the file alone:\n");
    const fs::path without = dir / "a.scene", with = dir / "on" / "a.scene";
    fs::create_directories(dir / "on");
    editor::EcsSceneBridge bridge;
    editor::EditorScene ed;
    ed.SetEcsBridge(&bridge);
    const auto scene = ed.GetScene();
    for (const char* n : {"Near", "Far", "Off", "Off and far", "Child"}) scene->CreateEntity(n)->AddComponent<scene::MeshRendererComponent>();
    named(ed, "Far")->GetTransform()->SetLocalPosition({5000.1f, 0.0f, -3000.7f});
    named(ed, "Off and far")->GetTransform()->SetLocalPosition({-4000.3f, 1.0f, 0.0f});
    named(ed, "Child")->SetParent(named(ed, "Far"));
    named(ed, "Child")->GetTransform()->SetLocalPosition({0.1f, 0.2f, 0.3f});
    named(ed, "Off")->SetActive(false);
    named(ed, "Off and far")->SetActive(false);
    bridge.sync_and_run(scene);
    set_health(bridge, named(ed, "Far"), 5.0f);
    set_health(bridge, named(ed, "Off"), 6.0f);
    check(ed.SaveScene(without.string()), "(saved without it)");
    const auto on = [&] {
        std::string t;
        for (const auto& e : scene->GetEntities()) t += e->IsActiveInHierarchy() ? '1' : '0';
        return t;
    };
    const auto same = [&] {
        return ed.SaveCopy(with.string()) && read(with) == read(without) && read(with.string() + ".gameplay") == read(without.string() + ".gameplay");
    };
    editor::EditorWorldStreaming streaming;
    streaming.set_enabled(true);
    const auto fly = [&](glm::vec3 to, bool playing) {
        glm::vec3 moved(0.0f);
        for (int i = 0; i < 5; ++i) { const glm::vec3 s = streaming.update(scene, {to}, 240.0f, playing); to += s; moved += s; }
        bridge.sync_and_run(scene);
        return moved;
    };
    check(fly({0, 10, 0}, false) == glm::vec3(0.0f) && on() == "10000", "with the camera at the start, the far object is put away with its child");
    check(same(), "a save gives the same files as without it");
    check(fly({5000, 10, -3000}, false) == glm::vec3(0.0f) && on() == "01001" && named(ed, "Far")->GetTransform()->GetLocalPosition().x == 5000.1f,
          "5.8 km away the near one is, and nothing has been moved");
    check(same() && !ed.HasUnsavedChanges(), "the same files here as well, and flying about is no change to the scene");
    const auto deleted = named(ed, "Far");
    fly({0, 10, 0}, false);
    const auto gone = scene->RemoveEntities({deleted});
    streaming.set_enabled(false);
    streaming.restore_all(scene);
    scene->PutBack(gone);
    check(on() == "11001" && deleted->IsActiveInHierarchy(), "switched off, everything is back: also what was deleted meanwhile, but not what was off on purpose");

    // In a running game the world is moved, and moved back for Stop.
    scene->PutBack(scene->RemoveEntities({deleted}));
    const glm::vec3 near_at = named(ed, "Near")->GetTransform()->GetLocalPosition();
    streaming.set_enabled(true);
    const glm::vec3 moved = fly({5000, 10, -3000}, true);
    check(glm::length(moved) > 5000.0f && streaming.total_shift() == moved && glm::distance(named(ed, "Near")->GetTransform()->GetLocalPosition(), near_at + moved) < 0.01f,
          "while playing, the world moves so that the camera is near its middle");
    check(streaming.bring_home(scene) == -moved && streaming.total_shift() == glm::vec3(0.0f) &&
              glm::distance(named(ed, "Near")->GetTransform()->GetLocalPosition(), near_at) < 0.01f, "and back when the game stops");
    streaming.restore_all(scene);
    for (const auto& f : fs::recursive_directory_iterator(dir)) if (f.is_regular_file()) fs::remove(f.path());
}

// What is far is put away, and what must always be there is not.
void check_put_away() {
    std::printf("\nWorld Streaming puts away what is far:\n");
    editor::EditorScene ed;
    const auto scene = ed.GetScene();
    const auto put = [&](const char* name, glm::vec3 at, std::shared_ptr<scene::Entity> below = nullptr) {
        auto e = scene->CreateEntity(name);
        if (below) e->SetParent(below);
        e->GetTransform()->SetLocalPosition(at);
        return e;
    };
    const auto box = [&](const char* name, glm::vec3 at, std::shared_ptr<scene::Entity> below = nullptr) {
        auto e = put(name, at, below);
        e->AddComponent<scene::MeshRendererComponent>();
        return e;
    };
    put("Sun", {900, 50, 0})->AddComponent<scene::LightComponent>(scene::LightType::Directional);
    put("Lamp", {900, 5, 0})->AddComponent<scene::LightComponent>(scene::LightType::Point);
    put("Ground", {900, 0, 0})->AddComponent<scene::TerrainComponent>();
    put("Sea", {900, 0, 0})->AddComponent<scene::WaterComponent>();
    put("Camera", {900, 0, 0})->AddComponent<scene::CameraComponent>();
    box("Player", {900, 0, 0});
    put("Game rules", {900, 0, 0});
    box("Mountain", {900, 0, 0})->GetTransform()->SetLocalScale({400, 90, 400});
    box("Beacon", {900, 0, 0})->SetStaysWhenFar(true);
    const auto row = put("Houses", {0, 0, 0});
    box("House here", {10, 0, 0}, row);
    box("House there", {900, 0, 0}, row);
    const auto car = box("Car", {900, 0, 0});
    put("Seat", {0, 1, 0}, car);
    const auto bus = box("Bus", {900, 0, 0});
    put("Bus camera", {0, 2, 0}, bus)->AddComponent<scene::CameraComponent>();
    for (const char* n : {"Rock", "Cliff"}) {
        auto e = put(n, {900, 0, 0});
        e->GetMeshComponent()->use_asset_mesh = true;
        e->GetMeshComponent()->mesh_path = n;
    }
    editor::EditorWorldStreaming streaming;
    streaming.set_enabled(true);
    float cliff = -1.0f;
    const auto reach = [&cliff](const scene::Entity& e) { return e.GetName() == "Cliff" ? cliff : 1.0f; };
    const auto look = [&](std::vector<glm::vec3> from) { streaming.update(scene, from, 240.0f, false, reach); };
    const auto here = [&](const char* n) { return scene->GetEntityByName(n)->IsActiveInHierarchy(); };
    look({{0, 2, 0}});
    bool all = true;
    for (const char* n : {"Sun", "Ground", "Sea", "Camera", "Player", "Game rules", "Mountain", "Beacon"}) {
        if (!here(n)) { std::printf("    %s is gone\n", n); all = false; }
    }
    check(all, "the sun, the ground, water, cameras, the player, what only the game knows, what is large and what is told to stay");
    check(!here("Lamp") && !here("Rock"), "a lamp and a model go");
    check(here("House here") && !here("House there") && here("Houses"), "a row of houses: each for itself");
    check(!here("Car") && !here("Seat"), "a car goes with its seat");
    check(here("Bus camera") && here("Bus"), "but not when a camera hangs on it");
    check(here("Cliff"), "a model nobody knows the size of stays");
    cliff = 3.0f;
    look({{0, 2, 0}});
    check(!here("Cliff"), "until it is known");
    look({{690, 2, 0}});
    check(!here("Rock"), "210 m away it is still gone");
    look({{745, 2, 0}});
    check(here("Rock") && here("Car") && here("Seat"), "155 m away it is back, and the car with its seat");
    look({{690, 2, 0}});
    check(here("Rock"), "and stays at 210 m: nothing comes and goes at the border");
    look({{0, 2, 0}, {900, 0, 30}});
    check(here("Rock") && here("House there") && here("House here"), "another player counts as well");
    streaming.restore_all(scene);
    check(here("Rock") && streaming.put_away() == 0, "switched off, all of it is back");
}

// ---- names that are not English -----------------------------------------------

void check_names(const fs::path& dir) {
    std::printf("\nNames that are not English:\n");
    // "Gelände Süd.scene" in a folder "Müller", as the asset browser passes it.
    const std::string folder = reinterpret_cast<const char*>(u8"Müller"), name = reinterpret_cast<const char*>(u8"Gelände Süd.scene");
    const std::u8string base = dir.u8string();
    const std::string utf8 = std::string(reinterpret_cast<const char*>(base.data()), base.size()) + "/" + folder + "/" + name;
    fs::create_directories(scene::disk_path(utf8).parent_path());
    std::vector<std::pair<std::string, std::string>> ways = {{"as the editor names it", utf8}};
#ifdef _WIN32
    check(GetACP() == CP_UTF8, "Windows hands every path over in UTF-8 (cmake/windows/program.manifest)");
    std::string old_way;
    {   // And as versions before 0.9.49 got it from the file dialog: in the system's code page.
        const std::wstring w = scene::disk_path(utf8).wstring();
        DWORD cp = 0;
        GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, reinterpret_cast<LPWSTR>(&cp), sizeof cp / sizeof(wchar_t));
        BOOL lost = FALSE;
        char buf[1024] = {};
        if (cp != 0 && cp != CP_UTF8) WideCharToMultiByte(cp, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, buf, sizeof buf, nullptr, &lost);
        if (buf[0] != 0 && !lost) ways.push_back({"as an older version named it", old_way = buf});
    }
#endif
    for (const auto& [who, path] : ways) {
        editor::EditorScene ed;
        auto g = ed.GetScene()->CreateEntity("Ground");
        g->AddComponent<scene::TerrainComponent>();
        std::fill(g->GetComponent<scene::TerrainComponent>()->MutableHeights().begin(), g->GetComponent<scene::TerrainComponent>()->MutableHeights().end(), 3.0f);
        const bool ok = ed.SaveScene(path);
        const auto files = all_of(scene::disk_path(utf8).parent_path());
        editor::EditorScene again;
        const bool back = ok && again.LoadScene(path);
        auto t = back ? again.GetScene()->GetEntityByName("Ground")->GetComponent<scene::TerrainComponent>() : nullptr;
        check(ok && files.size() == 3 && t && t->Heights()[0] == 3.0f, who + ": saved and opened again, ground and all" + (ok ? "" : " -- " + ed.SaveError()));
        check(ed.GetSceneFilepath() == utf8 || fs::equivalent(scene::disk_path(ed.GetSceneFilepath()), scene::disk_path(utf8)), "  and the editor knows the file by one name");
        for (const auto& f : fs::directory_iterator(scene::disk_path(utf8).parent_path())) fs::remove(f.path());
    }
#ifdef _WIN32
    if (!old_way.empty()) {   // a model picked in the file dialog, in a scene of an older version
        const std::string path = utf8 + ".old.scene";
        std::ofstream(scene::disk_path(path), std::ios::binary)
            << "SCENE_NAME=Old\r\nENTITY_COUNT=1\r\n[ENTITY_0]\r\nID=1\r\nNAME=House\r\nMESH_USE_ASSET=1\r\nMESH_PATH=" << old_way << ".glb\r\n";
        editor::EditorScene ed;
        const auto house = ed.LoadScene(path) ? ed.GetScene()->GetEntityByName("House") : nullptr;
        const auto mesh = house ? house->GetMeshComponent() : nullptr;
        check(mesh && mesh->mesh_path == utf8 + ".glb", "a path an older version saved is read as UTF-8" + (mesh && mesh->mesh_path == utf8 + ".glb" ? "" : " -- " + (mesh ? mesh->mesh_path : std::string("no model"))));
        fs::remove(scene::disk_path(path));
    }
#endif
}

// ---- a logic graph of the scene's own, from v0.9.54 or older ------------------
void check_old_logic(const fs::path& dir) {
    std::printf("\nA scene that has a logic graph of its own:\n");
    const fs::path file = dir / "graph.scene", old = dir / "graph.scene.logic", script = dir / "graph_logic.lgraph";
    editor::EcsSceneBridge bridge;
    editor::EditorScene ed;
    ed.SetEcsBridge(&bridge);
    ed.GetScene()->CreateEntity("Crate");
    check(ed.SaveScene(file.string()), "(the scene)");
    write(old, "LOGIC 3\nN\t1\t0\t0\t0\t\t\nN\t2\t101\t200\t0\tdoor_open\t1\nL\t1\t2\n");
    check(ed.LoadScene(file.string()) && ed.HasUnsavedChanges(), "opened, it has changed");
    const auto object = named(ed, "Scene Logic");
    const auto part = object ? object->GetComponent<scene::ScriptComponent>() : nullptr;
    check(part && fs::equivalent(part->GetScriptPath(), script), "an object runs the script made of it");
    check(read_text(script).find("world.set_flag") != std::string::npos, "with what the graph did");
    check(fs::exists(old), "nothing is lost while it is not saved");
    write(script, read_text(script) + "# mine\n");
    check(ed.LoadScene(file.string()) && read_text(script).find("# mine") != std::string::npos, "opened again without having been saved: a script that was worked on stays");
    check(ed.SaveScene(file.string()) && !fs::exists(old), "saved, the old file is gone");
    check(ed.LoadScene(file.string()) && !ed.HasUnsavedChanges() && named(ed, "Scene Logic"), "and the object is part of the scene");
}

// ---- unsaved work goes only when somebody said so ----------------------------
struct Screen {
    editor::UnsavedQuestion question;

    void frame() {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(900, 500);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        question.frame();
        ImGui::Render();
        for (ImTextureData* t : *ImGui::GetDrawData()->Textures)   // "uploaded"
            if (t->Status == ImTextureStatus_WantDestroy) { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); }
            else if (t->Status != ImTextureStatus_OK)     { t->SetTexID(static_cast<ImTextureID>(1)); t->SetStatus(ImTextureStatus_OK); }
    }
    ImGuiWindow* window() const {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        return g.OpenPopupStack.empty() ? nullptr : g.OpenPopupStack.back().Window;
    }
    // Clicks the button with this label. False when there is none.
    bool press(const char* label) {
        for (int i = 0; i < 3; ++i) frame();   // the window finds its size
        ImGuiWindow* w = window();
        if (!w) return false;
        const ImGuiID id = ImHashStr(label, 0, w->ID);
        const ImRect r = w->Rect();
        for (float y = r.Min.y; y < r.Max.y; y += 6.0f)
            for (float x = r.Min.x + 6.0f; x < r.Max.x; x += 12.0f) {
                ImGui::GetIO().AddMousePosEvent(x, y);
                frame();
                if (ImGui::GetCurrentContext()->HoveredId != id) continue;
                ImGui::GetIO().AddMouseButtonEvent(0, true);  frame();
                ImGui::GetIO().AddMouseButtonEvent(0, false); frame();
                ImGui::GetIO().AddMousePosEvent(-100.0f, -100.0f); frame();
                return true;
            }
        return false;
    }
    void key(ImGuiKey k) {
        for (int i = 0; i < 3; ++i) frame();
        ImGui::GetIO().AddKeyEvent(k, true);  frame();
        ImGui::GetIO().AddKeyEvent(k, false); frame();
    }
};

void check_question() {
    std::printf("\nUnsaved work goes only when somebody said so:\n");
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;   // as the editor has it

    Screen s;
    bool changed = true, writable = true;
    int saved = 0, gone = 0, other = 0;
    const auto unsaved = [&] {
        std::vector<editor::UnsavedWork> w;
        if (changed) w.push_back({"north.scene", [&] { ++saved; if (writable) changed = false; return writable; }});
        return w;
    };
    const auto leave = [&] { changed = true; saved = gone = other = 0; s.question.ask("Opening south.scene closes it.", unsaved, [&] { ++gone; }); };

    leave();
    changed = false;
    s.frame();
    check(gone == 1 && !s.question.open() && !s.window(), "everything is saved: it happens at once, in the same frame");

    leave();
    for (int i = 0; i < 30; ++i) s.frame();
    check(gone == 0 && s.window(), "something is not: nothing happens until there is an answer");
    check(s.press("Cancel") && gone == 0 && saved == 0 && changed && !s.window(), "Cancel: everything stays as it is");
    for (int i = 0; i < 5; ++i) s.frame();
    check(gone == 0 && !s.question.open(), "  and the question does not come back");

    leave();
    check(s.press("Don't save") && gone == 1 && saved == 0 && !s.window(), "Don't save: it goes ahead without saving");

    leave();
    check(s.press("Save") && gone == 1 && saved == 1 && !s.window(), "Save: saved first, then it goes ahead");

    leave();
    writable = false;
    check(s.press("Save") && gone == 0 && saved == 1 && changed && !s.question.open(), "it cannot be saved: it stays open");
    writable = true;

    leave();
    s.key(ImGuiKey_Escape);
    for (int i = 0; i < 5; ++i) s.frame();
    check(gone == 0 && saved == 0 && !s.question.open() && !s.window(), "Escape is Cancel");

    leave();
    s.key(ImGuiKey_Enter);
    check(gone == 1 && saved == 1, "Enter is Save, once");

    leave();
    s.frame();
    s.question.ask("The editor is about to close.", unsaved, [&] { ++other; });
    check(s.press("Don't save") && gone == 0 && other == 1, "asked for something else in the meantime: only that happens");

    leave();
    for (int i = 0; i < 3; ++i) s.frame();
    changed = false;   // saved some other way
    s.frame();
    s.frame();
    check(gone == 1 && !s.window(), "saved in the meantime: there is nothing left to ask");
    ImGui::DestroyContext();
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== savescene_check ===\n");
    const fs::path dir = fs::temp_directory_path() / "gws_savescene_check";
    if (fs::exists(dir)) {
        for (const auto& f : fs::recursive_directory_iterator(dir)) if (f.is_regular_file()) protect(f.path(), false);
        fs::remove_all(dir);
    }
    fs::create_directories(dir / "files");
    fs::create_directories(dir / "scene");
    fs::create_directories(dir / "ids");
    fs::create_directories(dir / "streaming");
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    check_files(dir / "files");
    check_large_ground(dir / "files");
    check_scene(dir / "scene");
    check_ids(dir / "ids");
    check_streaming(dir / "streaming");
    check_put_away();
    ImGui::DestroyContext();
    check_names(dir);
    check_old_logic(dir / "scene");
    check_question();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail) std::printf("FAIL savescene_check\n");
    return g_fail ? 1 : 0;
}
