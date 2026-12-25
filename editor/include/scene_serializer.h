#pragma once

#include "assets/permanent_id.h"
#include "field_edits.h"
#include "object_text.h"
#include "scene.h"
#include "entity.h"
#include <glm/glm.hpp>
#include <cstddef>
#include <functional>
#include <string>
#include <memory>
#include <vector>

namespace schizo::scene { class SaveFiles; }

namespace schizo::editor {

// ============================================================================
// Scene Serialization
// ============================================================================

/**
 * @class SceneSerializer
 * @brief Reads and writes scenes and prefabs: lines of KEY=value (see the .cpp)
 */
class SceneSerializer {
public:
    /// The format written now, of a scene, a prefab and a scene's gameplay file; kNewestFormat
    /// when a very large terrain is in it. A file with a higher one than that is not opened,
    /// and not saved over: it would lose what this version does not know. 1: up to 0.9.48,
    /// without a version line.
    static constexpr int kSceneFormat = gws::assets::kSceneFormat;
    static constexpr int kNewestFormat = gws::assets::kNewestSceneFormat;

    /// The format of a file on the disk; 0 when there is none.
    static int FormatOf(const std::string& path);

    /// Why this version must not read a scene, a prefab or a gameplay file: it is
    /// newer, or half merged. Empty when it may.
    static std::string WhyNot(const std::string& path);

    /**
     * @brief Save a scene: the .scene file and the data files beside it, all or none
     * @return False when one of them could not be written; then nothing has changed
     *
     * Without the gameplay components and the logic graph, which the ECS bridge
     * holds: the editor saves through EditorScene, which writes those as well.
     */
    static bool SaveScene(const std::string& filepath, const std::shared_ptr<schizo::scene::Scene>& scene);

    /// The scene's files into a save that the caller commits (see SaveFiles).
    /// Objects that have no permanent ID yet get one. `why`: the reason for a no.
    static bool WriteScene(schizo::scene::SaveFiles& files, const std::string& filepath,
                           const std::shared_ptr<schizo::scene::Scene>& scene, std::string* why = nullptr);
    
    /**
     * @brief Load a scene from its file
     * @param filepath Path to load from
     * @param why When it could not be opened: the reason, for the user
     * @return Loaded scene, or nullptr if failed
     */
    static std::shared_ptr<schizo::scene::Scene> LoadScene(const std::string& filepath, std::string* why = nullptr);

    // ------------------------------------------------------------------
    // Prefabs
    //
    // A prefab is a SCENE FILE holding one subtree. It reuses the scene
    // format, the same entity writer and the same entity reader, so a
    // component gaining a field reaches prefabs with no extra work -- and,
    // more to the point, cannot reach one and not the other.
    //
    // The only differences from a scene file are the header key and one rule
    // in the writer: PARENT_ID is emitted only for parents inside the subtree,
    // which is what detaches the prefab's root from whatever it was parented
    // to in the scene it was dragged out of.
    // ------------------------------------------------------------------

    /**
     * @brief Write an entity and ALL its descendants to a .prefab file.
     * @param filepath Destination path
     * @param root Entity to capture; its children are captured with it
     * @param gameplay Who has their gameplay components (the ECS bridge of their scene).
     *        Null: nobody. What came out of a file and was never given to a bridge is
     *        written all the same
     * @param why When it could not be written: the reason, for the user
     * @return True if written; if not, the file is what it was
     */
    static bool SavePrefab(const std::string& filepath,
                           const std::shared_ptr<schizo::scene::Entity>& root,
                           ObjectGameplay* gameplay,
                           std::string* why = nullptr);

    /**
     * @brief Instantiate a .prefab into an existing scene.
     * @param filepath Prefab to read
     * @param scene Scene to add the entities to
     * @param gameplay Who gets their gameplay components: the scene's ECS bridge
     * @param instance For an owner of the whole: all of its entities, in the file's order.
     *        A file with several entities on top is refused then
     * @param why When it could not be read: the reason, for the user
     * @return The new root entity, or nullptr on failure
     *
     * Entities get FRESH ids: the ids in the file are used only to rebuild the
     * parent links between them, so instantiating the same prefab twice into
     * one scene does not produce two entities claiming the same id.
     */
    static std::shared_ptr<schizo::scene::Entity> LoadPrefab(
        const std::string& filepath,
        const std::shared_ptr<schizo::scene::Scene>& scene,
        ObjectGameplay* gameplay,
        std::vector<std::shared_ptr<schizo::scene::Entity>>* instance = nullptr,
        std::string* why = nullptr);

    /**
     * @brief Open a .prefab to edit the prefab itself: its objects keep the IDs
     * they have in the file, and SavePrefab writes them back.
     */
    static std::shared_ptr<schizo::scene::Entity> OpenPrefab(
        const std::string& filepath,
        const std::shared_ptr<schizo::scene::Scene>& scene,
        ObjectGameplay* gameplay,
        std::string* why = nullptr);

    // ------------------------------------------------------------------
    // Copies, in memory
    // ------------------------------------------------------------------

    using Objects = std::vector<std::shared_ptr<schizo::scene::Entity>>;

    /// These objects with everything below them, as a prefab file would have them.
    /// @param gameplay Who has their gameplay components, null: nobody
    static ObjectText WriteObjects(const Objects& objects, ObjectGameplay* gameplay);

    /// Makes them again as new objects, `times` times. Each copy is in the text's order,
    /// so its first object is one on top. `add` puts all of the copies into the scene,
    /// and after it they get their gameplay components.
    static std::vector<Objects> ReadObjects(const ObjectText& text, size_t times, ObjectGameplay* gameplay,
                                            const std::function<void(std::vector<Objects>&)>& add);

    // ------------------------------------------------------------------
    // The settings of an object that exists, for undo
    // ------------------------------------------------------------------

    /// What a file says about an object, as far as it is a setting: a line for each, also
    /// for those that a file leaves out, because they are as always or do nothing right now.
    ///
    /// Not in it are the things that have undo steps of their own: which components it has,
    /// its gameplay components, what it hangs on, the ground of a terrain with its size,
    /// paint, stamps, biomes and plants, and the shape of a river or a lake.
    static std::string WriteSettings(const schizo::scene::Entity& object);

    /// Makes these lines of WriteSettings what they were before or after a change, and
    /// touches nothing else on the object.
    /// @param moved What World Streaming has moved the world by since the change was made
    /// @return False when the object does not say afterwards what it should: a setting that
    ///         is written and not read, or one that changes another
    static bool ChangeSettings(schizo::scene::Entity& object, const FieldChanges& changes, bool after,
                               const glm::vec3& moved = glm::vec3(0.0f));

    /// The same for the scene's own settings: sky, fog and wind.
    static std::string WriteEnvironment(const schizo::scene::Scene& scene);
    static bool ChangeEnvironment(schizo::scene::Scene& scene, const FieldChanges& changes, bool after);
    
private:
    SceneSerializer() = default;
};

} // namespace schizo::editor
