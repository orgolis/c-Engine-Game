#include "project_upgrade.h"

#include "ecs_bridge.h"
#include "editor_scene.h"
#include "save_files.h"
#include "scene.h"
#include "scene_serializer.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>

namespace fs = std::filesystem;

namespace schizo::editor {

std::vector<OldFile> old_files(const fs::path& project) {
    std::vector<OldFile> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(project, fs::directory_options::skip_permission_denied, ec), last; it != last; it.increment(ec)) {
        if (ec) break;
        const std::string name = schizo::scene::to_utf8(it->path().filename().string());
        if (it->is_directory(ec)) {
            if (name[0] == '.' || name == "cooked" || name == "art_source") it.disable_recursion_pending();
            continue;
        }
        const std::string ending = it->path().extension().string();
        if (ending != ".scene" && ending != ".prefab") continue;
        const std::string path = schizo::scene::to_utf8(it->path().string());
        OldFile f;
        f.kind = ending == ".scene" ? OldFile::Kind::Scene : OldFile::Kind::Prefab;
        f.file = schizo::scene::to_utf8(it->path().lexically_relative(project).generic_string());
        if (SceneSerializer::FormatOf(path) == 1) f.what = "its objects have permanent IDs now";
        if (f.kind == OldFile::Kind::Scene && fs::exists(it->path().string() + ".logic", ec))
            f.what += std::string(f.what.empty() ? "" : ", and ") + "its logic graph is a script now";
        if (!f.what.empty()) out.push_back(std::move(f));
    }
    std::sort(out.begin(), out.end(), [](const OldFile& a, const OldFile& b) { return a.file < b.file; });
    return out;
}

namespace {

// The file and everything that carries its name: north.scene.gameplay, north.scene.terrain_0.r32.
bool keep(const fs::path& file, const fs::path& to) {
    std::error_code ec;
    fs::create_directories(to, ec);
    const std::string name = file.filename().string();
    bool ok = !ec;
    for (fs::directory_iterator it(file.parent_path(), ec), last; ok && !ec && it != last; it.increment(ec)) {
        const std::string n = it->path().filename().string();
        if (n != name && n.rfind(name + ".", 0) != 0) continue;
        std::error_code failed;
        fs::copy_file(it->path(), to / it->path().filename(), fs::copy_options::overwrite_existing, failed);
        ok = !failed;
    }
    return ok && !ec;
}

std::string now() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char text[32];
    std::strftime(text, sizeof text, "%Y-%m-%d %H-%M-%S", &tm);
    return text;
}

}  // namespace

UpgradeResult upgrade_files(const fs::path& project, const std::vector<OldFile>& files, const std::function<void(size_t, size_t)>& step) {
    UpgradeResult r;
    r.kept_in = project / ".old_files" / now();
    size_t done = 0;
    for (const OldFile& f : files) {
        const fs::path    file = project / schizo::scene::disk_path(f.file);
        const std::string path = schizo::scene::to_utf8(file.string());
        std::string       why;
        EcsSceneBridge    bridge;
        if (!keep(file, r.kept_in / schizo::scene::disk_path(f.file).parent_path())) {
            why = "no copy of it could be made in " + schizo::scene::to_utf8(r.kept_in.string());
        } else if (f.kind == OldFile::Kind::Scene) {
            EditorScene scene;
            scene.SetEcsBridge(&bridge);
            if (!scene.LoadScene(path)) why = scene.LoadError();
            else if (!scene.SaveScene(path)) why = scene.SaveError();
        } else {
            schizo::scene::SceneConfig config;
            const auto stage = schizo::scene::Scene::Create(config);
            const auto root = SceneSerializer::OpenPrefab(path, stage, &bridge, &why);
            if (root && SceneSerializer::SavePrefab(path, root, &bridge, &why)) why.clear();
            else if (why.empty()) why = "it could not be read";
        }
        if (why.empty()) r.said.push_back(f.file + ": " + f.what);
        else r.failed.push_back(f.file + ": " + why);
        if (step) step(++done, files.size());
    }
    return r;
}

}  // namespace schizo::editor
