#pragma once

#include <cstdint>
#include <memory>
#include <string>

// Forward declarations
namespace schizo::scene {
    class Scene;
}

namespace schizo::editor {

class EcsSceneBridge;

/**
 * @class EditorScene
 * @brief Manages the current scene being edited
 */
class EditorScene {
public:
    EditorScene();
    ~EditorScene() = default;
    
    // Delete copy, allow move
    EditorScene(const EditorScene&) = delete;
    EditorScene& operator=(const EditorScene&) = delete;
    EditorScene(EditorScene&&) = default;
    EditorScene& operator=(EditorScene&&) = default;
    
    /**
     * @brief Get the current scene
     */
    std::shared_ptr<schizo::scene::Scene> GetScene() const { return scene_; }
    
    /**
     * @brief Create new scene
     */
    void NewScene(const std::string& name = "Untitled");
    
    /**
     * @brief Save the scene with everything that belongs to it: the ground and the
     * gameplay components. From then on this is the scene's file.
     *
     * All of its files or none: when one cannot be written, this returns false,
     * the files on the disk are what they were, the scene still counts as
     * changed and SaveError() says why.
     */
    bool SaveScene(const std::string& filepath);

    /**
     * @brief Write the scene somewhere else and go on with the file it has
     */
    bool SaveCopy(const std::string& filepath);

    /// Why the last save failed, for the user: "north.scene.gameplay is write-protected".
    const std::string& SaveError() const { return save_error_; }

    /// How often this scene was saved, so that whoever watches the file can tell
    /// the editor's own save from a change made by somebody else.
    unsigned SaveCount() const { return save_count_; }
    
    /**
     * @brief Load scene from file. When that does not work, this scene stays open
     * and LoadError() says why.
     */
    bool LoadScene(const std::string& filepath);

    /// Why the last scene could not be opened, for the user.
    const std::string& LoadError() const { return load_error_; }
    
    /**
     * @brief Get current scene filename
     */
    const std::string& GetSceneFilepath() const { return scene_filepath_; }

    /// Its file has another name or place now: the next save goes there.
    void SetSceneFilepath(const std::string& filepath) { scene_filepath_ = filepath; }
    
    /**
     * @brief Check if scene has unsaved changes
     */
    bool HasUnsavedChanges() const { return has_unsaved_changes_; }
    
    /**
     * @brief Mark scene as modified
     */
    void MarkModified() { has_unsaved_changes_ = true; ++changes_; }

    /// Another number after every change, and for another scene: whoever has made a copy
    /// sees that it is not the scene any more.
    std::uint64_t Changes() const { return changes_; }

    /// Force the flag, used to RESTORE it rather than to set it.
    ///
    /// The inspector calls MarkModified() from something over a hundred places.
    /// When it is editing a PREFAB rather than the scene, every one of those
    /// would raise a false "unsaved scene" prompt for a file the scene does not
    /// contain. Snapshotting the flag and putting it back afterwards neutralises
    /// all of them at one point, which beats auditing a hundred call sites for a
    /// condition none of them can see.
    void SetUnsavedChanges(bool v) { has_unsaved_changes_ = v; }

    // Wire the ECS bridge so save/load also persist authoritative gameplay
    // components to a `.gameplay` sidecar (F3). Optional — null = OOP-only save.
    void SetEcsBridge(EcsSceneBridge* b) { ecs_bridge_ = b; }

private:
    bool WriteFiles(const std::string& path, bool copy = false);
    void TakeOldLogic(const std::string& filepath);

    std::shared_ptr<schizo::scene::Scene> scene_;
    std::string scene_filepath_;     // UTF-8
    std::string save_error_;
    std::string load_error_;
    unsigned save_count_ = 0;
    std::uint64_t changes_ = 0;
    bool has_unsaved_changes_ = false;
    bool old_logic_kept_ = false;    // its script could only be made for this run
    EcsSceneBridge* ecs_bridge_ = nullptr;
};

} // namespace schizo::editor
