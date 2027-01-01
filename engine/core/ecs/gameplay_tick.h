#pragma once
// ============================================================================
// tick_all_gameplay() — the ONE gameplay frame.
//
// Extracted from EcsSceneBridge::tick_gameplay for the same reason the
// registration list was extracted (see register_all.h): a headless runner needs
// to tick exactly what the editor ticks, and a second copy of this list would
// drift. A headless test that silently ticks fewer systems than play mode is
// worse than no headless test, because it reports green while covering less.
//
// Add a gameplay system here once and the editor, the headless runner and any
// automated play session all get it.
// ============================================================================
#include "world.h"

#include "gameplay_dialogue.h"
#include "gameplay_abilities.h"
#include "gameplay_building.h"
#include "gameplay_combat.h"
#include "gameplay_crafting.h"
#include "gameplay_economy.h"
#include "gameplay_effects.h"
#include "gameplay_events.h"
#include "gameplay_melee.h"
#include "gameplay_npc.h"
#include "gameplay_perks.h"
#include "gameplay_progression.h"
#include "gameplay_state_machine.h"
#include "gameplay_stealth.h"
#include "gameplay_survival.h"
#include "gameplay_triggers.h"
#include "gameplay_vehicles.h"
#include "gameplay_weapons.h"

namespace schizo::ecs {

// Frame-data combat runs at a FIXED 60 Hz regardless of the caller's frame
// rate, so startup/active/recovery windows stay deterministic. `combat_accum`
// carries the leftover time between calls and belongs to the caller.
inline constexpr float kCombatStep = 1.0f / 60.0f;

inline void tick_all_gameplay(World& w,
                              GameplayEventBus& bus,
                              TimerManager& timers,
                              float& combat_accum,
                              float dt) {
    tick_effects(w, dt);                    // active effects: periodic ticks + expiry
    tick_perks_and_statuses(w, dt, &bus);   // statuses, ability zones, perks (0.8.68)
    tick_abilities(w, dt);                  // ability cooldowns
    tick_regen(w, dt);                      // G3: resource regeneration
    tick_state_machines(w, &bus, dt);       // G1: FSM start/age/timeout -> events

    combat_accum += dt;
    for (int guard = 0; combat_accum >= kCombatStep && guard < 8; ++guard) {
        tick_combat(w, bus);                // G2: frame-data melee at a fixed step
        combat_accum -= kCombatStep;
    }

    tick_triggers(w, bus);                  // enter/exit -> events
    tick_harvest(w, dt);                    // G5: harvest-node respawn cooldowns
    {   // Who has a faction can be made angry.
        std::vector<Entity> calm;
        for (const auto e : w.view<Faction>()) if (!w.has<Aggro>(e) && w.has<AttributeSet>(e)) calm.push_back(e);
        for (const auto e : calm) w.add<Aggro>(e, Aggro{});
    }
    tick_aggro(w, dt);
    tick_spawners(w, dt, &bus);             // G8: encounter spawner requests
    tick_weapons(w, dt, &bus);                    // G12: weapon cooldown / reload
    tick_projectiles(w, dt, &bus);          // G12: projectile travel + hits
    if (const auto* policy = w.registry().ctx().find<DamageAuthority>(); !policy || policy->authoritative)
        tick_race(w, dt, &bus);             // G13: race clocks / gates / laps (a guest's are the host's)
    if (const auto* policy = w.registry().ctx().find<DamageAuthority>(); !policy || policy->authoritative)
        tick_talks(w, &bus);                // who walks away is done talking
        tick_factory(w, dt, &bus);          // G14: extractors / machines / conveyors / power (a guest's are the host's)
    tick_survival(w, dt, &bus);             // G15: needs / sanity / flashlight / fear
    tick_stealth(w, dt, &bus);              // G16: vision cones / awareness
    timers.tick(dt);                        // one-shot / repeating timers
    bus.flush();                            // dispatch everything queued this frame
}

// What a run leaves behind that belongs to no entity: events on their way, timers,
// the combat clock, and what waits in the world's context for the next frame or for
// the host to show. Who listens on the bus stays. A system that gets a new list like
// these adds it here, or the next Play starts with what the last one had left in it.
inline void clear_gameplay_run(World& w,
                               GameplayEventBus& bus,
                               TimerManager& timers,
                               float& combat_accum) {
    bus.drop_queued();
    timers.clear();
    combat_accum = 0.0f;
    auto& ctx = w.registry().ctx();
    ctx.erase<PendingActions>();
    ctx.erase<ShieldBreaks>();
    ctx.erase<ActionVisuals>();
    ctx.erase<Explosions>();
    ctx.erase<MeleeHits>();
    ctx.erase<AbilityObjectRequests>();
    if (auto* tap = ctx.find<PerkEventTap>()) tap->events->clear();   // it goes on listening
}

} // namespace schizo::ecs
