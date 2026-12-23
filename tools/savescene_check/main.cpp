// ============================================================================
// savescene_check — a save is all of a scene's files, or none of them.
//
// A scene is the .scene file, its gameplay components, its logic graph and the
// ground of every terrain. The gameplay file knows an object by its place in the
// scene, so the files only fit each other. Saving used to write them one after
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
// Built from the editor's own editor_scene.cpp, scene_serializer.cpp,
// ecs_bridge.cpp and unsaved_question.cpp: no window, no GPU.
// ============================================================================
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "save_files.h"
#include "scene_serializer.h"
#include "unsaved_question.h"

#include "ecs/components.h"
#include "ecs/gameplay_logic.h"
#include "ecs/world.h"
#include "entity.h"
#include "mesh_component.h"
#include "scene.h"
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
    bridge.logic_graph().add_node(ecs::LogicNodeKind::OnStart, 0.0f, 0.0f);
    ed.MarkModified();
    check(ed.SaveScene(path) && !ed.HasUnsavedChanges() && ed.GetSceneFilepath() == path, "(the scene is saved)");
    const auto saved = all_of(dir);
    std::string names;
    for (const auto& [n, text] : saved) names += " " + n;
    check(saved.size() == 5 && saved.count("level.scene.gameplay") && saved.count("level.scene.logic") && saved.count("level.scene.terrain_0.r32"),
          "all its files are there:" + names);

    // The fault: an object is removed, and the gameplay file cannot follow.
    ed.GetScene()->RemoveEntity(named(ed, "Crate"));
    std::fill(ground->GetComponent<scene::TerrainComponent>()->MutableHeights().begin(),
              ground->GetComponent<scene::TerrainComponent>()->MutableHeights().end(), 2.0f);
    bridge.logic_graph() = ecs::LogicGraph{};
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
    for (const char* name : {"level.scene", "level.scene.gameplay", "level.scene.logic", "level.scene.terrain_0.r32"}) {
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
    check(after.size() == 4 && !after.count("level.scene.logic") && after.at("level.scene.terrain_0.r32") != saved.at("level.scene.terrain_0.r32"),
          "with the new ground, and without the logic graph that is empty now");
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

// ---- a new scene is empty ----------------------------------------------------
void check_new_scene() {
    std::printf("\nA new scene:\n");
    editor::EcsSceneBridge bridge;
    editor::EditorScene ed;
    ed.SetEcsBridge(&bridge);
    bridge.logic_graph().add_node(ecs::LogicNodeKind::OnStart, 0.0f, 0.0f);
    check(!bridge.logic_text().empty(), "the open scene has a logic graph");
    ed.NewScene("next");
    check(bridge.logic_text().empty(), "a new one does not take it over");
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
    std::printf("=== savescene_check ===\n");
    const fs::path dir = fs::temp_directory_path() / "gws_savescene_check";
    if (fs::exists(dir)) {
        for (const auto& f : fs::recursive_directory_iterator(dir)) if (f.is_regular_file()) protect(f.path(), false);
        fs::remove_all(dir);
    }
    fs::create_directories(dir / "files");
    fs::create_directories(dir / "scene");
    check_files(dir / "files");
    check_scene(dir / "scene");
    check_names(dir);
    check_new_scene();
    check_question();
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail) std::printf("FAIL savescene_check\n");
    return g_fail ? 1 : 0;
}
