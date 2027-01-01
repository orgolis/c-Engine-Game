#pragma once

// ============================================================================
// G8 · NPCs & encounters — factions, reputation, aggro/threat, spawners.
// ============================================================================
//
// Factions, reputation and whom somebody is angry with: gameplay_factions.h.
// Spawners place a prefab on an interval up to a live cap (and publish "spawn.request") — the
// integration layer instantiates (e.g. From-Prefab) and reports deaths back.

#include "world.h"
#include "gameplay_attributes.h"
#include "gameplay_events.h"
#include "gameplay_factions.h"
#include "authorable_components.h"
#include "component_serialize.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace schizo::ecs {

// ---------------- spawner / encounter ----------------
struct Spawner {
    std::string spawn_id;      // a prefab of the project ("assets/prefabs/wolf.prefab"), or a name of the game's own
    int   max_alive = 3;
    float interval  = 5.0f;
    float radius    = 5.0f;    // how far around it they appear
    // ---- while playing
    float timer = 0.0f;
    int   alive = 0;           // of a prefab: counted anew in every frame
    int   wanted = 0;          // prefabs asked for that nobody has placed yet
    int   made = 0;            // placed since the start, so that each gets another place
    bool  failed = false;      // the prefab could not be read: it is not tried again

    bool places_prefab() const { return spawn_id.size() > 7 && spawn_id.compare(spawn_id.size() - 7, 7, ".prefab") == 0; }
};
// Fire "spawn.request" (param = spawn_id, target = spawner) each interval while alive < max. For a
// prefab that is all a game needs: it is placed as well. Any other name is for a script of the
// game, which answers the event and says spawner_report_death.
inline void tick_spawners(World& w, float dt, GameplayEventBus* bus = nullptr) {
    w.each<Spawner>([&](Entity e, Spawner& s) {
        if (s.failed || s.alive >= s.max_alive) return;
        s.timer += dt;
        if (s.timer >= s.interval) {
            s.timer = 0.0f;
            ++s.alive;
            if (s.places_prefab()) ++s.wanted;
            if (bus) { GameplayEvent ev; ev.name = "spawn.request"; ev.target = e; ev.param = s.spawn_id;
                       ev.value = static_cast<float>(s.alive); bus->publish(ev); }
        }
    });
}
inline void spawner_report_death(World& w, Entity spawner) {
    if (Spawner* s = w.try_get<Spawner>(spawner)) s->alive = std::max(0, s->alive - 1);
}

// ---------------- custom serialization ----------------
inline void serialize_spawner(const void* obj, std::vector<uint8_t>& out) {
    const auto& s = *static_cast<const Spawner*>(obj);
    detail::put_str(out, s.spawn_id);
    detail::put_i32(out, s.max_alive);
    detail::put_f32(out, s.interval);
    detail::put_f32(out, s.radius);
}
inline void deserialize_spawner(void* obj, const uint8_t* data, size_t n) {
    auto& s = *static_cast<Spawner*>(obj);
    const uint8_t* p = data; const uint8_t* e = data + n;
    if (!detail::get_str(p, e, s.spawn_id)) return;
    detail::get_i32(p, e, s.max_alive);
    detail::get_f32(p, e, s.interval);
    detail::get_f32(p, e, s.radius);
    s.timer = 0.0f;
    s.alive = s.wanted = s.made = 0;
    s.failed = false;
}

inline void register_npc_components() {
    register_authorable(with_names<Faction>(make_authorable_custom<Faction>("Faction", &serialize_faction, &deserialize_faction)));
    register_authorable(make_authorable_custom<Aggro>("Aggro", &serialize_aggro, &deserialize_aggro));
    register_authorable(make_authorable_custom<Spawner>("Spawner", &serialize_spawner, &deserialize_spawner));
}

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::Faction)
    GWS_REFLECT_FIELD(faction)
GWS_REFLECT_END()
