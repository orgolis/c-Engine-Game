#include "diagnostics/crash_handler.h"
#include "profiler/profiler.h"   // scene.load as a zone (the tracking tool)
#include "editor_scene.h"
#include "prefab_copies.h"
#include "scene_serializer.h"
#include "scene.h"
#include "ecs_bridge.h"   // gameplay-component sidecar save/load (F3)
#include "save_files.h"
#include "entity.h"
#include "old_logic_graph.h"
#include "script_component.h"
#include "vscript/io.h"
#include <spdlog/spdlog.h>

#include <filesystem>
#include <fstream>
#include <sstream>

namespace schizo::editor {

EditorScene::EditorScene() {
    NewScene("Default Scene");
}

void EditorScene::NewScene(const std::string& name) {
    schizo::scene::SceneConfig config;
    config.name = name;
    scene_ = schizo::scene::Scene::Create(config);
    scene_filepath_.clear();
    has_unsaved_changes_ = false;
    ++changes_;
    old_logic_kept_ = false;

    spdlog::info("Created new scene: {}", name);
}

bool EditorScene::WriteFiles(const std::string& path, bool copy) {
    save_error_.clear();
    if (!scene_) {
        save_error_ = "no scene is open";
        return false;
    }
    for (const auto& o : scene_->GetEntities()) prefab_copies().note(o, ecs_bridge_);
    schizo::scene::SaveFiles files(copy ? schizo::scene::SaveFiles::Kind::Copy : schizo::scene::SaveFiles::Kind::Original);
    if (!SceneSerializer::WriteScene(files, path, scene_, &save_error_)) return false;
    // The gameplay components (F3), which the bridge holds.
    if (ecs_bridge_) ecs_bridge_->write_gameplay(files.open(path + ".gameplay"), scene_);
    // A graph of its own, from v0.9.54 or older: a script since it was opened.
    if (!old_logic_kept_) files.remove(path + ".logic");
    if (files.commit()) return true;
    save_error_ = files.error();
    return false;
}

bool EditorScene::SaveScene(const std::string& filepath) {
    const std::string path = schizo::scene::to_utf8(filepath);
    if (!WriteFiles(path)) {
        spdlog::error("Scene not saved to {}: {}", path, save_error_);
        return false;
    }
    scene_filepath_ = path;
    has_unsaved_changes_ = false;
    ++save_count_;
    spdlog::info("Scene saved to: {}", path);
    return true;
}

bool EditorScene::SaveCopy(const std::string& filepath) {
    const std::string path = schizo::scene::to_utf8(filepath);
    if (!WriteFiles(path, /*copy=*/true)) {
        spdlog::error("Copy of the scene not saved to {}: {}", path, save_error_);
        return false;
    }
    return true;
}

// Up to v0.9.54 a scene could have a logic graph of its own beside it. It
// becomes a logic script on an object of its own, which the next save keeps; the
// old file goes with that save.
void EditorScene::TakeOldLogic(const std::string& filepath) {
    namespace fs = std::filesystem;
    old_logic_kept_ = false;
    std::ifstream in(schizo::scene::disk_path(filepath + ".logic"), std::ios::binary);
    if (!in) return;
    std::stringstream text;
    text << in.rdbuf();
    const fs::path scene_file = schizo::scene::disk_path(filepath);
    const std::string name = schizo::scene::to_utf8((scene_file.stem().string()) + "_logic");
    schizo::vs::Script script;
    if (!script_from_old_logic(text.str(), name, script)) return;

    // Beside the scene. One that is there already is from the last time the scene
    // was opened, and may have been worked on since.
    std::error_code ec;
    fs::path file = scene_file.parent_path() / schizo::scene::disk_path(name + ".lgraph");
    const auto write = [&](const fs::path& to) {
        std::ofstream out(to, std::ios::binary | std::ios::trunc);
        out << schizo::vs::to_text(script);
        out.close();
        return !out.fail();
    };
    if (!fs::exists(file, ec) && !write(file)) {
        // A folder that cannot be written (an exported game's): for this run.
        old_logic_kept_ = true;
        file = fs::temp_directory_path(ec) / schizo::scene::disk_path(name + ".lgraph");
        if (ec || !write(file)) {
            spdlog::error("The logic graph of {} could not be made into a script: {} cannot be written", filepath, file.string());
            return;
        }
    }
    // As the other scripts are named: from the project's folder.
    const fs::path here = fs::proximate(file, ec);
    const bool inside = !ec && !here.empty() && here.is_relative() && *here.begin() != "..";
    auto object = scene_->CreateEntity("Scene Logic");
    object->AddComponent<schizo::scene::ScriptComponent>(schizo::scene::to_utf8((inside ? here : file).generic_string()));
    if (!old_logic_kept_) MarkModified();
    spdlog::info("The logic graph of {} is now the script {} on the object 'Scene Logic'. Save the scene to keep it so.",
                 filepath, file.generic_string());
}

bool EditorScene::LoadScene(const std::string& scene_file) {
    GWS_PROFILE_ZONE("scene.load");
    const gws::diag::HangPatience patience("a scene is loaded");
    const std::string filepath = schizo::scene::to_utf8(scene_file);
    load_error_.clear();
    // Opened without its gameplay components, it would be saved without them.
    if (const std::string why = SceneSerializer::WhyNot(filepath + ".gameplay"); !why.empty()) {
        load_error_ = "This is about its gameplay file: " + why;
        spdlog::error("Scene {} not opened. {}", filepath, load_error_);
        return false;
    }
    auto loaded_scene = SceneSerializer::LoadScene(filepath, &load_error_);
    if (loaded_scene) {
        scene_ = loaded_scene;
        scene_filepath_ = filepath;
        has_unsaved_changes_ = false;
        ++changes_;
        // Restore authoritative gameplay ECS components (F3); no-op if no sidecar.
        if (ecs_bridge_) {
            ecs_bridge_->load_gameplay(scene_, filepath + ".gameplay");
        }
        // What was changed in a prefab while the scene was closed.
        prefab_copies().look();
        prefab_copies().follow(scene_, ecs_bridge_);
        TakeOldLogic(filepath);
        return true;
    }
    return false;
}

} // namespace schizo::editor
