#pragma once

// ============================================================================
// nav_bake — build a navmesh from the geometry that is actually in the scene.
//
// The navmesh builder, A* + funnel path search and the path follower were all
// built and verified (ai_check). What was missing was the
// input: the only thing that ever fed the builder was a **synthetic flat grid
// with a hard-coded square hole**, generated inside the animation demo. So the
// AI could path perfectly — around an obstacle that existed nowhere in the
// scene, over ground that was not the ground.
//
// This walks the real scene instead. Two sources, chosen because they are the
// two surfaces a character actually walks on:
//
//   TERRAIN   two triangles per heightmap cell, skipping cells marked as holes
//             and the ground under walls. This is the floor of most outdoor
//             scenes. It goes in as its heights, never written out as triangles:
//             a world of 16 km has eight million of them.
//
//   BOX COLLIDERS  the TOP face only. A box's sides and underside are not
//             walkable, and emitting them would produce a navmesh where agents
//             happily path up walls. Platforms, steps and crates become
//             standable surfaces. Triggers are none, and nobody who walks.
//
// Where a box stands, the ground is cut finer once Play runs, and again whenever one
// moves: nav_cut.h.
//
// Slope filtering is the builder's job (set_max_slope_deg): steep terrain is
// rejected there rather than here, so one rule governs both sources.
//
// NOT COVERED, and reported rather than hidden: sphere/capsule/cylinder/mesh
// colliders. A curved surface has no single walkable face, and mesh colliders
// need the CPU-side index data that only the cooked path retains. The stats say
// how many were skipped, because a navmesh that silently omits geometry sends
// agents walking through the world instead of over it.
// ============================================================================

#include "ai/nav_builder.h"
#include "ai/navmesh.h"
#include "collider_component.h"
#include "entity.h"
#include "scene.h"
#include "terrain_component.h"
#include "transform.h"

#include <spdlog/spdlog.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace schizo::editor {

struct NavBakeStats {
    size_t terrains       = 0;   // terrain entities contributing
    size_t boxes          = 0;   // box colliders contributing a top face
    size_t skipped_shapes = 0;   // colliders whose shape cannot be baked yet
    size_t carved         = 0;   // terrain triangles left out under walls
    size_t triangles      = 0;   // walkable triangles after slope filtering
    bool   ok             = false;
};

/// What a box collider is to somebody who walks: something in the way, and its top a floor.
struct NavPiece {
    glm::mat4 place{1.0f};              // takes the box to the world
    glm::vec3 half{0.5f};
    bool      floor = false;            // there is room to stand on it
    float height() const { return 2.0f * half.y * glm::length(glm::vec3(place[1])); }
};

/// Whoever walks by itself, and everything that hangs on it: no part of the ground.
inline bool nav_walks(const schizo::scene::Entity& object) {
    const auto walks = [](const schizo::scene::Entity& e) { return e.GetNpcAgentComponent()->enabled || e.GetName() == "Player"; };
    if (walks(object)) return true;
    for (auto up = object.GetParent(); up; up = up->GetParent()) if (walks(std::as_const(*up))) return true;
    return false;
}

/// False: no box, or none that matters (switched off, a trigger, a pebble, somebody who walks).
inline bool nav_piece_of(const schizo::scene::Entity& object, NavPiece& out) {
    constexpr float kRoom = 0.5f, kPebble = 0.35f;      // metres
    const auto box = object.GetComponent<schizo::scene::ColliderComponent>();
    const auto* at = object.GetTransform();
    if (!box || !at || box->GetShape() != schizo::scene::ColliderShape::Box || box->IsTrigger() || !object.IsSwitchedOn()) return false;
    out.place = at->GetWorldMatrix();
    out.half  = box->GetHalfExtents();
    out.floor = 2.0f * out.half.x * glm::length(glm::vec3(out.place[0])) >= kRoom && 2.0f * out.half.z * glm::length(glm::vec3(out.place[2])) >= kRoom;
    return (out.floor || out.height() >= kPebble) && !nav_walks(object);
}

/// A wall: the ground in this box, and `pad` round it, is not walkable. `place`
/// takes the box to the world; pad is in the box's own units.
struct NavWall {
    glm::mat4 place{1.0f}, inv{1.0f};
    glm::vec3 half{0.5f};
    float     pad = 0.0f;
    static constexpr float kUnder = 3.0f;   // it reaches this far down: ground a little under its foot counts too

    bool over(const glm::vec3& p) const {
        const glm::vec3 l = glm::vec3(inv * glm::vec4(p, 1.0f));
        return std::fabs(l.x) <= half.x + pad && std::fabs(l.z) <= half.z + pad && l.y <= half.y && l.y >= -half.y - kUnder;
    }
};

/// Close the triangles of `t` whose middle lies under a wall; returns how many.
/// Each wall only looks at the cells it stands on. (Asking every triangle about
/// every wall took a map with 10,000 houses nearly five minutes.)
inline size_t close_under_walls(schizo::ai::NavTerrain& t, const std::vector<NavWall>& walls) {
    if (!t.ok()) return 0;
    const float cell = t.size / static_cast<float>(t.res), side = t.size * 0.5f, last = static_cast<float>(t.res - 1);
    const glm::mat4 to_terrain = glm::inverse(t.model);
    size_t closed = 0;
    for (const NavWall& w : walls) {
        // The cells below the box: from its corners, in the terrain's own metres.
        const glm::mat4 m = to_terrain * w.place;
        const glm::vec3 e(w.half.x + w.pad, 0.0f, w.half.z + w.pad);
        glm::vec2 lo(1e30f), hi(-1e30f);
        for (int c = 0; c < 8; ++c) {
            const glm::vec3 p = glm::vec3(m * glm::vec4((c & 1) ? e.x : -e.x, (c & 2) ? w.half.y : -w.half.y - NavWall::kUnder,
                                                       (c & 4) ? e.z : -e.z, 1.0f));
            lo = glm::min(lo, glm::vec2(p.x, p.z));
            hi = glm::max(hi, glm::vec2(p.x, p.z));
        }
        lo = (lo + side) / cell - 1.0f;   // one more on each side, for the rounding
        hi = (hi + side) / cell + 1.0f;
        if (!(hi.x >= 0.0f && hi.y >= 0.0f && lo.x <= last && lo.y <= last)) continue;
        const int x0 = static_cast<int>(std::clamp(lo.x, 0.0f, last)), x1 = static_cast<int>(std::clamp(hi.x, 0.0f, last));
        const int z0 = static_cast<int>(std::clamp(lo.y, 0.0f, last)), z1 = static_cast<int>(std::clamp(hi.y, 0.0f, last));
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                uint8_t& shut = t.closed[static_cast<size_t>(z) * static_cast<size_t>(t.res) + static_cast<size_t>(x)];
                if (shut == 3u) continue;
                const glm::vec3 b = t.local(x + 1, z), c = t.local(x, z + 1);
                if ((shut & 1u) == 0 && w.over(glm::vec3(t.model * glm::vec4((t.local(x, z) + c + b) / 3.0f, 1.0f)))) { shut |= 1u; ++closed; }
                if ((shut & 2u) == 0 && w.over(glm::vec3(t.model * glm::vec4((b + c + t.local(x + 1, z + 1)) / 3.0f, 1.0f)))) { shut |= 2u; ++closed; }
            }
    }
    return closed;
}

/// Collect walkable geometry from `scene` and bake it into `out`.
inline NavBakeStats bake_navmesh_from_scene(const std::shared_ptr<schizo::scene::Scene>& scene,
                                            schizo::ai::NavMesh& out,
                                            float max_slope_deg = 50.0f) {
    NavBakeStats st;
    if (!scene) return st;
    const auto from = std::chrono::steady_clock::now();

    schizo::ai::NavMeshBuilder nb;
    nb.set_max_slope_deg(max_slope_deg);

    // Walls: static box colliders taller than a step. The terrain under them
    // (and an agent's width round them) is not walkable -- without this a
    // building's walls left the ground inside and round it on the navmesh, and
    // agents planned paths straight through them.
    std::vector<NavWall> walls;
    constexpr float kAgentRadius = 0.4f, kStep = 0.6f;
    for (const auto& ent : scene->GetEntities()) {
        NavPiece piece;
        if (!ent || !nav_piece_of(*ent, piece) || piece.height() < kStep * 1.5f) continue;   // a floor, a step, a crate to stand on
        const float sx = std::max(1e-4f, glm::length(glm::vec3(piece.place[0])));
        walls.push_back({piece.place, glm::inverse(piece.place), piece.half, kAgentRadius / sx});
    }

    for (const auto& ent : scene->GetEntities()) {
        if (!ent || !ent->IsSwitchedOn()) continue;
        auto* tf = ent->GetTransform();
        if (!tf) continue;
        const glm::mat4 model = tf->GetWorldMatrix();

        // ---- terrain ------------------------------------------------------
        if (auto tc = ent->GetComponent<schizo::scene::TerrainComponent>()) {
            schizo::ai::NavTerrain ground;
            ground.res   = tc->GetResolution();
            ground.size  = tc->GetSize();
            ground.model = model;
            if (ground.res <= 0 || !(ground.size > 0.0f)) continue;
            const float  hscale = tc->GetHeightScale();
            const size_t cells  = static_cast<size_t>(ground.res) * static_cast<size_t>(ground.res);
            ground.heights.reserve(cells + 2 * static_cast<size_t>(ground.res) + 1);
            for (int z = 0; z <= ground.res; ++z)
                for (int x = 0; x <= ground.res; ++x) ground.heights.push_back(tc->HeightAt(x, z) * hscale);
            // A hole is a hole for navigation too — otherwise agents path
            // straight across a cave mouth they would fall into.
            ground.closed.reserve(cells);
            for (int z = 0; z < ground.res; ++z)
                for (int x = 0; x < ground.res; ++x) ground.closed.push_back(tc->HasHole(x, z) ? 3u : 0u);
            ground.holes = ground.closed;          // what walls close is looked at closer where the ground is cut (nav_cut.h)
            st.carved += close_under_walls(ground, walls);
            if (std::any_of(ground.closed.begin(), ground.closed.end(), [](uint8_t shut) { return shut != 3u; })) {
                nb.add_terrain(std::move(ground));
                ++st.terrains;
            }
            continue;   // a terrain entity is not also a walkable box
        }

        // ---- static box colliders: the TOP face ---------------------------
        if (auto col = ent->GetComponent<schizo::scene::ColliderComponent>()) {
            if (col->GetShape() != schizo::scene::ColliderShape::Box) {
                ++st.skipped_shapes;
                continue;
            }
            NavPiece piece;
            if (!nav_piece_of(*ent, piece) || !piece.floor) continue;
            // Top face only. Emitting the sides would give agents a navmesh
            // they can path up vertical walls on.
            nb.add_floor({piece.place, piece.half, ent->GetId()});
            ++st.boxes;
        }
    }

    st.triangles = nb.walkable_triangle_count();
    st.ok = nb.build(out);
    if (!st.ok) {
        spdlog::warn("[nav] bake produced no walkable geometry "
                     "({} terrain(s), {} box collider(s), {} shape(s) skipped, {} triangles under walls)",
                     st.terrains, st.boxes, st.skipped_shapes, st.carved);
    } else {
        spdlog::info("[nav] baked {} walkable triangles from {} terrain(s) and {} box collider(s) in {:.0f} ms, {} under walls left out"
                     "{}", st.triangles, st.terrains, st.boxes,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(), st.carved,
                     st.skipped_shapes ? fmt::format(" — {} collider(s) skipped (unsupported shape)",
                                                     st.skipped_shapes)
                                       : std::string());
    }
    return st;
}

/// Something in the scene walks by itself.
inline bool has_nav_agents(const schizo::scene::Scene& scene) {
    for (const auto& ent : scene.GetEntities())
        if (ent)
            if (const auto* agent = std::as_const(*ent).GetNpcAgentComponent(); agent && agent->enabled) return true;
    return false;
}

/// The navmesh for a Play that starts now: of the ground as it is now. What `mesh`
/// holds may be from an earlier Play, from before the ground was changed, or from
/// another scene. Where nobody walks there is none, unless there was one: it was
/// baked by hand, for agents that a script makes.
inline bool bake_navmesh_for_play(const std::shared_ptr<schizo::scene::Scene>& scene, schizo::ai::NavMesh& mesh,
                                  NavBakeStats& stats) {
    if (!scene || (mesh.empty() && !has_nav_agents(*scene))) return false;
    stats = bake_navmesh_from_scene(scene, mesh);
    return true;
}

}  // namespace schizo::editor
