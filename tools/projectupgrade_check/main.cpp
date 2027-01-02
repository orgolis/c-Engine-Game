// Bringing a project of an older editor up to date (project_upgrade.h): which files are old,
// what they are afterwards, and that what they were is kept.
//
//     projectupgrade_check                 the check
//     projectupgrade_check <project>       does it to that project, and says what was changed
#include "entity.h"
#include "project_upgrade.h"
#include "scene.h"
#include "scene_serializer.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using namespace schizo::editor;

static int g_failed = 0;
static void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) ++g_failed;
}
static std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}
static void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}
static void tell(const UpgradeResult& r) {
    for (const auto& s : r.said) std::printf("  %s\n", s.c_str());
    for (const auto& s : r.failed) std::printf("  NOT CHANGED %s\n", s.c_str());
}

// As v0.9.48 and older have written it: no version, IDs that are numbers counted from 1.
static const char* const kOldScene =
    "SCENE_NAME=main\nENTITY_COUNT=2\n\n"
    "[ENTITY_0]\nNAME=House\nID=11\nACTIVE=1\nTRANSFORM_POS=1,2,3\nTRANSFORM_ROT=0,0,0,1\nTRANSFORM_SCALE=1,1,1\nMESH_PATH=cube\n\n"
    "[ENTITY_1]\nNAME=Door\nID=12\nPARENT_ID=11\nACTIVE=1\nTRANSFORM_POS=0,0,5\nTRANSFORM_ROT=0,0,0,1\nTRANSFORM_SCALE=1,1,1\nMESH_PATH=cube\n\n";
static const char* const kOldPrefab =
    "PREFAB_NAME=Lamp\nENTITY_COUNT=1\n\n[ENTITY_0]\nNAME=Lamp\nID=3\nACTIVE=1\nTRANSFORM_POS=0,4,0\nTRANSFORM_ROT=0,0,0,1\nTRANSFORM_SCALE=1,1,1\nMESH_PATH=sphere\n\n";

int main(int argc, char** argv) {
    if (argc > 1) {
        fs::current_path(argv[1]);
        const auto old = old_files(fs::current_path());
        std::printf("%zu old files\n", old.size());
        const auto r = upgrade_files(fs::current_path(), old);
        tell(r);
        return r.failed.empty() ? 0 : 1;
    }

    const fs::path dir = fs::temp_directory_path() / "gws_projectupgrade_check";
    std::error_code ec;
    fs::remove_all(dir, ec);
    put(dir / "scenes/main.scene", kOldScene);
    put(dir / "scenes/main.scene.other", "1");
    put(dir / "assets/prefabs/lamp.prefab", kOldPrefab);
    put(dir / "scenes/torn.scene", std::string(kOldScene) + "<<<<<<< ours\n");
    put(dir / "cooked/main.scene", kOldScene);
    fs::current_path(dir);
    {
        const auto scene = schizo::scene::Scene::Create({});
        scene->CreateEntity("New");
        check(SceneSerializer::SaveScene("scenes/new.scene", scene), "a scene of today");
    }
    const std::string new_scene = read("scenes/new.scene");

    const auto old = old_files(dir);
    check(old.size() == 3 && old[0].file == "assets/prefabs/lamp.prefab" && old[1].file == "scenes/main.scene" && old[2].file == "scenes/torn.scene",
          "the old ones are found, not today's and not the cooked ones");

    const auto r = upgrade_files(dir, old);
    tell(r);
    check(r.said.size() == 2 && r.failed.size() == 1, "two are brought up to date, one cannot be read");
    check(read("scenes/torn.scene") == std::string(kOldScene) + "<<<<<<< ours\n", "the one that cannot be read is what it was");
    check(read(r.kept_in / "scenes/main.scene") == kOldScene && read(r.kept_in / "assets/prefabs/lamp.prefab") == kOldPrefab &&
              read(r.kept_in / "scenes/main.scene.other") == "1",
          "what they were is kept, with the files that belong to them");
    check(read("scenes/new.scene") == new_scene, "a scene of today is not touched");
    check(SceneSerializer::FormatOf("scenes/main.scene") == 2 && SceneSerializer::FormatOf("assets/prefabs/lamp.prefab") == 2, "both have today's form");

    const auto scene = SceneSerializer::LoadScene("scenes/main.scene");
    const auto house = scene ? scene->GetEntityByName("House") : nullptr;
    const auto door = scene ? scene->GetEntityByName("Door") : nullptr;
    check(house && door && scene->GetEntities().size() == 2, "both objects are there");
    if (door) {
        const auto at = door->GetTransform()->GetWorldPosition();
        check(std::abs(at.x - 1.0f) + std::abs(at.y - 2.0f) + std::abs(at.z - 8.0f) < 1e-5f, "the door is where it was, below the house");
    }
    const std::string text = read("scenes/main.scene");
    check(text.find("ID=x") != std::string::npos && text.find("\nID=11\n") == std::string::npos, "their IDs are permanent ones");
    const auto again = old_files(dir);
    check(again.size() == 1 && again[0].file == "scenes/torn.scene", "the second time only the torn one is left; the kept ones do not count");

    fs::current_path(fs::temp_directory_path());
    fs::remove_all(dir, ec);
    std::printf(g_failed ? "projectupgrade_check: %d FAILED\n" : "projectupgrade_check: all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
