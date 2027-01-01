#pragma once

// ============================================================================
// Driving while playing: vehicles that stand on the ground and stop at walls, the driver's
// seat and camera, and what a race shows.
// ============================================================================
//
// How a vehicle answers to its pedals is ecs/gameplay_vehicles.h. Here it gets a world: four
// rays under it say how the ground lies, rays ahead of it where a wall is. The host moves all
// of them; a guest says what they do with the pedals.

#include "ecs/gameplay_camera.h"
#include "ecs/gameplay_vehicles.h"
#include "play_building.h"      // PlayedGame, RoomBox
#include "play_goods.h"         // GoodsDo

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace schizo::editor {

class VehicleDriving {
public:
    struct Input { ecs::VehicleInput pedals; bool leave = false, held = false, alive = true; };     // leave: pressed; held: that key

    /// A Play frame, before the physics. `ask`: the host does it, for a guest.
    void frame(const PlayedGame& g, PlayUi& ui, const std::string& project, const Input& in, float dt, const GoodsDo& ask);
    /// The player sits in one: weapons and hands rest.
    bool driving() const { return driving_; }
    bool hands_full() const { return driving_ || hands_full_; }
    const ecs::CameraRig& rig() const { return rig_; }
    bool hides_driver() const { return hides_driver_; }
    /// vehicle.*, race.*. False: about something else.
    bool value(ecs::World& w, ecs::Entity player, const std::string& source, ui::UiValue& out) const;
    /// The player's next gate, as a ring of cubes.
    const std::vector<glm::mat4>& gate() const { return gate_; }
    void reset() { *this = VehicleDriving{}; }

private:
    struct Body { RoomBox room; std::vector<uint32_t> parts, own;     // objects, and the bodies they have now
                  glm::vec3 up{0, 1, 0}; float rests = 0.0f; };
    void move(const PlayedGame& g, ecs::Entity e, float dt);
    void show_gate(ecs::World& w, ecs::Entity player);

    std::unordered_map<uint32_t, Body> bodies_;
    ecs::CameraRig rig_;
    std::vector<glm::mat4> gate_;
    bool  driving_ = false, hands_full_ = false, hides_driver_ = false;
    uint32_t in_ = 0;            // the object the player sits in
    float tells_ = 0.0f, finished_for_ = 0.0f, heading_ = 0.0f;
};

/// What a guest does with the pedals, as text: "1 -0.5 2" (throttle, steer, 1 brake + 2 boost).
bool drive_as_asked(ecs::World& w, ecs::Entity who, const std::string& asked);

}  // namespace schizo::editor
