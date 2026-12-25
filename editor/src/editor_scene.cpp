#include "diagnostics/crash_handler.h"
#include "profiler/profiler.h"   // scene.load as a zone (the tracking tool)
#include "editor_scene.h"
#include "scene_serializer.h"
#include "scene.h"
#include "ecs_bridge.h"   // gameplay-component sidecar save/load (F3)
#include "save_files.h"
#include <spdlog/spdlog.h>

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
    if (ecs_bridge_) ecs_bridge_->clear_logic();   // saved with it, it would have the last scene's

    spdlog::info("Created new scene: {}", name);
}

bool EditorScene::WriteFiles(const std::string& path, bool copy) {
    save_error_.clear();
    if (!scene_) {
        save_error_ = "no scene is open";
        return false;
    }
    schizo::scene::SaveFiles files(copy ? schizo::scene::SaveFiles::Kind::Copy : schizo::scene::SaveFiles::Kind::Original);
    if (!SceneSerializer::WriteScene(files, path, scene_, &save_error_)) return false;
    // The gameplay components (F3) and the scene's logic graph, which the bridge holds.
    if (ecs_bridge_) {
        ecs_bridge_->write_gameplay(files.open(path + ".gameplay"), scene_);
        const std::string logic = ecs_bridge_->logic_text();
        if (logic.empty()) files.remove(path + ".logic");
        else               files.write(path + ".logic", {{logic.data(), logic.size()}});
    }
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
            ecs_bridge_->load_logic(filepath + ".logic");   // scene logic graph (empties if none)
        }
        return true;
    }
    return false;
}

} // namespace schizo::editor
