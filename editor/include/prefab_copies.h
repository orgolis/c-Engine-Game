#pragma once

// ============================================================================
// Placed prefabs follow their file.
//
// A placed prefab is a copy of what the file says, and every object of it knows which object
// of the file it is (prefab_part.h). When the file changes, the copies take over what is new
// in it, except what was changed on them: one may have another colour, and still gets the
// script that the prefab was given.
//
// What is different on a copy is never written down while one works: it is found by comparing
// the copy with the file it follows. Only the scene's file has to say it, for the time the
// scene is closed and the prefab changes.
//
// Always its own are the name of the object on top, where it is and how it is turned. The
// ground of a terrain and the path of a river, which have files of their own, stay as they
// were placed.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::scene { class Entity; class Scene; }

namespace schizo::editor {

class EcsSceneBridge;
class ObjectGameplay;

/// A prefab's file as it was at one moment.
struct PrefabVersion {
    struct Object {
        std::shared_ptr<scene::Entity> object;
        std::string          settings;      // SceneSerializer::WriteSettings
        std::vector<uint8_t> gameplay;      // component_state
        uint64_t             parent = 0;    // in the file, 0 for the one on top
    };
    std::shared_ptr<scene::Scene>          scene;      // nobody sees it
    std::vector<uint64_t>                  order;      // parents before their children
    std::unordered_map<uint64_t, Object>   objects;
    uint64_t                               top = 0;
};

/// One thing that is different on a copy, for a list: "LIGHT_INTENSITY" is "light intensity".
std::string words_for_own(const std::string& own);

class PrefabCopies {
public:
    using Object  = std::shared_ptr<scene::Entity>;
    using Objects = std::vector<Object>;

    /// The file as it is now. Null when it cannot be read, or has several objects on top.
    std::shared_ptr<const PrefabVersion> version(const std::string& file);
    /// Reads those again that have been written since. True when there was one. Looks at the
    /// files, so not in every frame.
    bool look();

    /// Objects that have just been made from the file, in its order, are a copy of it from now on.
    void link(const Objects& made, const std::string& file);
    /// The object and what is below it are no copy any more, and stay as they are.
    static void unlink(const Object& top);

    /// The one on top of the copy that the object belongs to; null when it belongs to none.
    static Object top_of(const Object& object);

    /// Every copy in the scene takes over what its file says by now. Returns how many objects
    /// were changed.
    std::size_t follow(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge* gameplay);

    /// What is different on the object from its file (PrefabPart::own).
    std::vector<std::string> own(const Object& object, ObjectGameplay* gameplay);
    /// Objects of the file that the copy does not have, and those below it that are not of the file.
    std::vector<uint64_t> gone(const Object& top);
    static Objects        added(const Object& top);

    /// Makes the object again what its file says, except for what is in `keep`.
    void reset(const Object& object, const std::vector<std::string>& keep, EcsSceneBridge* gameplay);
    /// Brings back what was deleted from the copy.
    Objects bring_back(const std::shared_ptr<scene::Scene>& scene, const Object& top, EcsSceneBridge* gameplay);

    /// Writes into the prefab's file what is different on the object and not in `keep`.
    bool apply(const Object& object, const std::vector<std::string>& keep, EcsSceneBridge* gameplay, std::string* why = nullptr);
    /// Makes the file the copy as it stands, with what was added to it and without what was
    /// deleted. The name, the place and the turn of the one on top stay as they are in the file.
    bool apply_all(const Object& top, EcsSceneBridge* gameplay, std::string* why = nullptr);

    /// Before the object is written somewhere: PrefabPart says what is different on it.
    void note(const Object& object, ObjectGameplay* gameplay);

private:
    using When = std::pair<std::uintmax_t, std::filesystem::file_time_type>;
    struct File {
        When                                 when{};
        std::shared_ptr<const PrefabVersion> is;
    };
    std::map<std::string, File> files_;

    std::shared_ptr<const PrefabVersion> followed(const scene::Entity& object);
    Objects make(const std::shared_ptr<scene::Scene>& to, const PrefabVersion& from, const std::vector<uint64_t>& which, const Object& top,
                 EcsSceneBridge* gameplay);
};

/// The open project's. It is used from the main thread only.
PrefabCopies& prefab_copies();

}  // namespace schizo::editor
