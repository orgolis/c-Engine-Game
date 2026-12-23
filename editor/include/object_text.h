#pragma once

// ============================================================================
// Objects as text, in memory: what a prefab file says, without the file.
//
// Duplicating an object, copying it and placing a hundred of it all need the same
// thing: all that it is, to make another one from. Its block in a scene file says
// that already. So there is one writer and one reader for all of it
// (scene_serializer.cpp), and a component that gains a setting is copied with it.
// ============================================================================

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace schizo::scene { class Entity; }

namespace schizo::editor {

struct ObjectText {
    std::string text;
    /// What lies in files of its own beside a scene: the ground of a terrain and what
    /// is painted on it, by the name that the text has for it.
    std::map<std::string, std::string> data;

    bool empty() const { return text.empty(); }
};

/// The gameplay components of objects (health, weapons, quests), which the ECS bridge
/// has. The serializer knows no more of it than this: the checks and worldgen write
/// scenes without a bridge.
class ObjectGameplay {
public:
    struct Components {
        std::shared_ptr<scene::Entity> object;
        std::vector<std::string>       lines;    // "Name<tab>its bytes in hex"
    };
    virtual ~ObjectGameplay() = default;

    /// What an object has, with what this version does not know of it.
    virtual std::vector<std::string> components(const scene::Entity& object) = 0;

    /// Gives it to objects that have just been added to the scene. `copies`: each is one
    /// more of its kind, so it gets a key of its own in saved games.
    virtual void give(const std::vector<Components>& all, bool copies) = 0;
};

}  // namespace schizo::editor
