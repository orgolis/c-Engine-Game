#pragma once

// ============================================================================
// What the Inspector and the viewport share for water: joining a river's end
// to other water, making water from a run over a terrain, settling it.
// ============================================================================

#include "terrain_component.h"
#include "terrain_hydrology.h"   // WaterRun
#include "water_settle.h"        // SettleHead, SettledFlow, WaterField
#include "water_shape.h"         // WaterSet, RiverIn, InWater

#include <glm/glm.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

struct EditorState;              // editor_state.h
namespace schizo::scene { class Entity; class Scene; }

// The water a river end can join (W4.1): the scene's still water and rivers
// as water_shape.h sees them, each with the name to show ("joins Lake 2") --
// the parent's when the entity is one of its parts ("Lake 2 lake 1"). The
// terrain's sea is open water over it. `skip`: a river left out (the one
// whose end is being dragged).
struct SnapWater {
    schizo::scene::water::WaterSet set;
    std::vector<schizo::scene::water::RiverIn> rivers;
    std::vector<std::string> still_names, river_names;
    std::vector<uint32_t> still_ids, river_ids;   // the entities (0: a terrain's sea)
    std::vector<uint32_t> still_terrain;           // a sea's terrain (0: not a sea)
    std::string name(const schizo::scene::water::SnapHit& h) const {
        if (h.still >= 0 && static_cast<size_t>(h.still) < still_names.size()) return still_names[static_cast<size_t>(h.still)];
        if (h.river >= 0 && static_cast<size_t>(h.river) < river_names.size()) return river_names[static_cast<size_t>(h.river)];
        return "the water";
    }
};
SnapWater CollectSnapWater(const std::shared_ptr<schizo::scene::Scene>& scene, uint32_t skip = 0);

// Is a point (world x, z less `offset`) in the snapped water `still` / `river`?
schizo::scene::water::InWater InSnapWater(const SnapWater& sw, int still, int river, const glm::vec2& offset);

// A lake of a run as flat water of the shape of the ground it fills. False when it has none.
bool ApplyLakeShape(schizo::scene::Entity& w, const schizo::scene::TerrainComponent& tc, const glm::vec3& base,
                    const schizo::scene::WaterRun::Lake& lk);

// Water made from a run (0.9.25): the river as surfaces that follow its path
// (dragging its handles reshapes it later), its lakes as masked flat water
// with the shape of the ground they fill. Carves the bed first when asked.
// One undo step. Returns the new parent's id (0 when nothing was made).
// `start_level` / `end_level` (terrain-local; NaN: free): the water the
// river's ends were placed in (W4.1) -- its first and last stretch are matched
// to it (match_river_ends).
uint32_t MakeWaterFromRun(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                          uint32_t terrain_id, schizo::scene::WaterRun run, const std::string& name, bool carve,
                          float width, float depth, const char* what,
                          float start_level = std::numeric_limits<float>::quiet_NaN(),
                          float end_level = std::numeric_limits<float>::quiet_NaN());

// Settle water (W4.6): what the run holds and where water comes and goes.
// A river end that joins water needs nothing; one that starts from nothing is
// a spring (held at its level), one that ends in nothing a sink. Still water
// no river runs into (a spring lake) and the sea hold their level -- the run
// leaves them be (their own current stays).
struct SettleSetup {
    std::vector<schizo::scene::water::SettleHead> heads;
    std::vector<uint8_t> fixed_body;   // by field body - 1
    int rivers = 0, springs = 0, sinks = 0, held = 0;
};
SettleSetup SetupSettle(const std::shared_ptr<schizo::scene::Scene>& scene,
                        const schizo::scene::water::WaterField& f);

// Start a run in the background (st.settle_job).
void StartSettling(EditorState& st, bool by_itself = false);

// Bake a run into the terrains under it (512 x 512 each), one undo step named `what` (null:
// none); an empty run clears them.
int BakeSettled(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                const schizo::scene::water::SettledFlow& st, const char* what);

// "Depth at handle (m)": how deep the water is at point `at` of a river's path,
// read from the ground; typing another digs or fills the bed there (0.9.76).
void DepthAtHandle(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& river, size_t at);

// The river bed shapes for a combo (W6.3: terrain_hydrology.h RiverBed, river_bed_name).
inline constexpr const char* kRiverBedItems = "Round\0V (mountain stream)\0Flat (wide, braided)\0Meander (pools in bends)\0";
