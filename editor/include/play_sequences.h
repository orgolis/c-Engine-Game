#pragma once

// ============================================================================
// PlaySequences -- a .seq file played in a game: a cutscene (GAM-5).
//
// The tracks move objects of the scene, the cues choose the camera, send events,
// start sounds and show captions (sequence.h). One runs at a time. It belongs to
// Play: started by a script or a graph, skipped by holding a key, and over when
// its time is up or Play ends.
// ============================================================================

#include "sequence.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct ImDrawList;
struct ImVec2;

namespace schizo::scene { class Scene; }

namespace schizo::editor {

class EcsSceneBridge;
class ScenePlaybackManager;

class PlaySequences {
public:
    struct Sound { std::string file; bool placed = false; glm::vec3 at{0.0f}; };

    /// Plays `path` from its beginning; one that runs ends where it is. False, with a line in
    /// the log, when the file cannot be read.
    bool start(const std::string& path);
    /// To its end at once: every object where it belongs, every event said.
    void skip() { skip_ = running_; }
    bool running() const { return running_; }
    bool has_camera() const { return camera_; }      // the picture is its own, not the player's or an area's
    std::uint64_t number() const { return number_; }
    const std::string& path() const { return path_; }

    /// Once a frame in Play, before the physics. `skip_key`: the key to skip with is down.
    /// `watches`: a guest in somebody else's game. It sees and hears; the host moves the objects
    /// and says the events, and only the host can skip.
    void frame(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, float dt, bool skip_key, bool watches);
    void reset();

    std::vector<Sound> take_sounds() { return std::exchange(sounds_, {}); }
    /// A caption, the dark between two pictures, and how to skip. `key`: what the button is called.
    void draw(ImDrawList* dl, const ImVec2& from, const ImVec2& to, const std::string& key) const;

    static constexpr float kHold = 0.6f;       // seconds the key is held to skip

private:
    void pass(float from, float to, bool skipped, const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, bool watches);
    void finish(EcsSceneBridge& bridge, ScenePlaybackManager& play, bool skipped, bool watches);

    Sequence           seq_;
    std::string        path_;
    bool               running_ = false, began_ = false, skip_ = false, watched_ = false, camera_ = false;
    float              time_ = 0.0f, held_ = 0.0f;
    std::uint64_t      number_ = 0;            // of this one: a camera is known by it
    std::vector<Sound> sounds_;
};

/// The tracks at `time` put on the objects of the scene. `shift`: how far the world was moved
/// since Play began. `moved` is told of every object that was.
void apply_tracks(const Sequence& seq, float time, scene::Scene& scene, const glm::vec3& shift, std::vector<std::uint64_t>* moved = nullptr);
/// An object's turn as the three channels have it, degrees: yaw, then pitch, then roll.
glm::vec3 track_angles(const glm::quat& q);

}  // namespace schizo::editor
