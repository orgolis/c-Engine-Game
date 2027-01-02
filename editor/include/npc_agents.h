#pragma once

// ============================================================================
// EditorNpcAgents — perception → decision → movement, on the real navmesh.
//
// Every agent (an entity with an enabled NpcAgentComponent) runs, each frame:
//
// PERCEPTION. It sees its target inside its sight cone and range when nothing
//   solid is in between (the physics world: terrain, solid trees and rocks,
//   walls); it hears it close by (40% of its sight range) whichever way it
//   faces, and gunfire within its hearing range (notify_noise); being hurt
//   tells it too. Noticing the target alerts the others within its
//   alert_radius -- a camp fights together.
//
// DECISION. Its behaviour, a tree of steps in a text file (ecs/gameplay_behavior.h),
//   says what it does now. Without one of its own it has the one every agent has:
//   Patrol  walk to random points around where it started, pausing between.
//   Chase   go for the target -- or, out of sight, to where it was last
//           seen; there it Searches.
//   Search  look about that place for a few seconds, then Return.
//   Return  walk home (also when a chase took it beyond its leash_radius).
//   A file can ask for more: Stand, Attack (from where it stands), Flee, walk to or
//   follow an object.
//   Fighting is part of Chase: a melee agent closes to its attack range; a
//   ranged one (attack_range above 5, or keep_distance) keeps its distance,
//   backs off when the target comes too close and side-steps while its
//   attack recovers. It attacks only what it can see.
//
// THE ATTACK. With `ability` set (an ability block in the project's .items),
//   it winds up for the ability's cast time -- standing, facing the target,
//   its wind-up effect showing -- then the ability goes off from its chest at
//   where the target will be (ahead of it, for something that flies), through
//   the ability system: damage, reach, team (it does not hurt its own side),
//   and something thrown or spat flies (tick_ability_shots). Without one, the
//   AbilitySet slot `ability_index` is used at once, as before.
//
// MELEE (0.9.1). An agent with a Melee Fighter (a moveset, or a weapon with
//   one) fights with its moves instead: it closes to its first swing's reach,
//   circles while it waits, then presses a combo (now and then a heavy) --
//   sooner and longer the higher its aggression; a swing coming at it it
//   guards or sidesteps, as often as its defense says. They take turns: one
//   swings at a target while the others round it, waiting. Its presses go to the
//   melee (melee_input, stepped by melee_play.h); while a move or a reaction
//   plays, the move carries and turns it, not the agent.
//
// MOVEMENT. Paths come from the baked navmesh. The physics world keeps it out
//   of things the navmesh does not know -- it steers round trees and rocks
//   ahead of it and slides along what it touches -- and on the ground. Agents
//   keep apart from each other. Hurt, it staggers back for a moment.
//
// Without a navmesh it stands still; without a physics world it neither
// checks line of sight nor avoids anything (headless checks).
// ============================================================================

#include "ai/navmesh.h"
#include "ai/path_follow.h"
#include "ecs/gameplay_abilities.h"     // try_activate_ability (the AbilitySet path)
#include "ecs/gameplay_ability_cast.h"  // AbilityDef: an agent's attack as data
#include "ecs/gameplay_behavior.h"      // what it does when
#include "ecs/gameplay_melee.h"        // a melee fighter's presses
#include "ecs/gameplay_stealth.h"       // can_see: one perception rule, not two
#include "ecs/gameplay_tags.h"          // state.dead
#include "ecs/gameplay_weapons.h"       // WorldRayFn
#include "ecs_bridge.h"                 // OOP entity -> ECS entity, for casting
#include "entity.h"
#include "play_effects.h"               // the wind-up and the attack, seen
#include "scene.h"
#include "transform.h"

#include <utility>   // std::as_const: reads must not stamp the entity

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <functional>
#include <vector>

namespace schizo::editor {

class EditorNpcAgents {
public:
    enum class Mode : uint8_t { Patrol, Chase, Search, Return, Stand, Attack, Flee, WalkTo, Follow };
    /// It is at the target, or after it.
    static bool fighting(Mode m) { return m == Mode::Chase || m == Mode::Attack; }

    /// Tagged state.dead by the life system (ecs/gameplay_life.h).
    static bool dead(EcsSceneBridge& bridge, const schizo::scene::Transform* tf) {
        const uint32_t id = bridge.ecs_entity_id(tf);
        if (id == kNoEcsEntity) return false;
        const auto* tags = bridge.world().try_get<schizo::ecs::GameplayTags>(static_cast<schizo::ecs::Entity>(id));
        return tags && tags->has("state.dead");
    }

    /// A loud noise (a shot): agents within their hearing range of it come to look.
    void notify_noise(const glm::vec3& at) { noises_.push_back(at); }

    /// Tick every agent entity against `nav`. Does nothing without a baked
    /// navmesh — an agent with nowhere to walk should stand still, not
    /// teleport in straight lines, because that would hide a missing bake.
    void update(const std::shared_ptr<schizo::scene::Scene>& scene,
                const schizo::ai::NavMesh& nav,
                float dt,
                EcsSceneBridge* bridge = nullptr,
                const schizo::ecs::WorldRayFn* world = nullptr,
                PlayEffects* fx = nullptr,
                const std::function<schizo::ecs::WorldRayFn(schizo::ecs::Entity)>& object_ray = {}) {
        chasing_  = 0;
        active_   = 0;
        attacked_ = 0;
        alerted_  = 0;
        sources_.clear();
        melee_in_.clear();
        const std::vector<glm::vec3> noises = std::move(noises_);
        noises_.clear();
        if (!scene || dt <= 0.0f) return;
        const auto* scene_ray = world;
        // Melee fighters take turns: who is swinging at whom (its attack, or its charge) now.
        std::unordered_map<schizo::ecs::Entity, int> swinging_at;
        if (bridge)
            for (const auto& [aid, a] : agents_) {
                if (a->m_target == schizo::ecs::null_entity || a->m_self == schizo::ecs::null_entity) continue;
                const auto* f = bridge->world().valid(a->m_self) ? bridge->world().try_get<schizo::ecs::MeleeFighter>(a->m_self) : nullptr;
                const auto* ms = f ? schizo::ecs::find_moveset(f->moveset) : nullptr;
                if (!f || !ms || f->move < 0 || f->move >= static_cast<int>(ms->moves.size())) continue;
                const bool attacking = (f->act == schizo::ecs::MeleeFighter::Act::Move &&
                                        ms->moves[static_cast<size_t>(f->move)].kind == schizo::ecs::MeleeMove::Kind::Attack) ||
                                       f->act == schizo::ecs::MeleeFighter::Act::Charging;
                if (attacking || a->m_combo > 0) ++swinging_at[a->m_target];
            }
        const bool has_world = world && *world;

        // Everyone's position first: separation, and calling the others in.
        struct Seen { uint32_t id; glm::vec3 pos; float alert_radius; };
        std::vector<Seen> others;
        bool need_hostiles = false;
        const auto& all = scene->EntitiesWithAny<schizo::scene::NpcAgentComponent>();
        for (const auto& ent : all) {
            if (!ent || !ent->IsActiveInHierarchy()) continue;
            const auto* ag = std::as_const(*ent).GetNpcAgentComponent();
            if (!ag || !ag->enabled || !ent->GetTransform()) continue;
            if (bridge && dead(*bridge, ent->GetTransform())) continue;
            if (ag->target_name == "$hostile") need_hostiles = true;
            others.push_back({ent->GetId(), ent->GetTransform()->GetWorldPosition(), ag->alert_radius});
        }
        std::vector<std::pair<glm::vec3, glm::vec3>> calls;   // (who noticed, where the target is)

        unsigned path_budget = 4; // spread route planning across frames
        std::unordered_map<uint32_t, bool> seen;
        // Targets by name, looked up once an update (it was once an agent: a
        // name search over every object, for every agent, every frame).
        std::unordered_map<std::string, std::shared_ptr<schizo::scene::Entity>> targets;
        const auto named = [&](const std::string& name) -> const std::shared_ptr<schizo::scene::Entity>& {
            auto it = targets.find(name);
            if (it == targets.end()) it = targets.emplace(name, scene->GetEntityByName(name)).first;
            return it->second;
        };
        std::vector<std::shared_ptr<schizo::scene::Entity>> player_targets;
        std::vector<std::pair<schizo::ecs::Entity, std::shared_ptr<schizo::scene::Entity>>> combat_targets;
        // Only objects with tags can be one, and they are few. In the scene's order: of two just
        // as near, the first is taken.
        std::vector<std::pair<uint32_t, std::shared_ptr<schizo::scene::Entity>>> tagged;
        if (bridge && !others.empty()) {
            const auto add = [&](schizo::ecs::Entity e) {
                if (auto object = bridge->object_of(static_cast<uint32_t>(e)); object && object->IsActiveInHierarchy())
                    tagged.emplace_back(static_cast<uint32_t>(e), std::move(object));
            };
            auto& tw = bridge->world();
            tw.each<schizo::ecs::GameplayTags>([&](schizo::ecs::Entity e, const schizo::ecs::GameplayTags&) { add(e); });
            tw.each<schizo::ecs::Faction>([&](schizo::ecs::Entity e, const schizo::ecs::Faction&) { if (!tw.has<schizo::ecs::GameplayTags>(e)) add(e); });
        }
        std::sort(tagged.begin(), tagged.end(), [](const auto& a, const auto& b) {
            return a.second->GetTransform()->MirrorIndex() < b.second->GetTransform()->MirrorIndex();
        });
        for (const auto& [id, object] : tagged) {
            auto e=static_cast<schizo::ecs::Entity>(id);
            if (need_hostiles && bridge->world().valid(e) && bridge->world().has<schizo::ecs::CombatActor>(e)) {
                const auto* tags = bridge->world().try_get<schizo::ecs::GameplayTags>(e);
                const auto* hp = bridge->world().try_get<schizo::ecs::AttributeSet>(e);
                if (!(tags && (tags->has("status.hidden") || tags->has("state.dead"))) && (!hp || hp->get("Health",1)>0))
                    combat_targets.emplace_back(e, object);
            }
            if(id!=kNoEcsEntity&&bridge->world().valid(e))if(auto* tags=bridge->world().try_get<schizo::ecs::GameplayTags>(e);tags&&tags->has("team.player")&&!tags->has("status.hidden")&&!dead(*bridge,object->GetTransform()))player_targets.push_back(object);
        }
        for (const auto& ent : all) {
            if (!ent || !ent->IsActiveInHierarchy()) continue;
            const auto* ag = std::as_const(*ent).GetNpcAgentComponent();
            if (!ag || !ag->enabled) continue;
            auto* tf = ent->GetTransform();
            if (!tf) continue;
            if (bridge && dead(*bridge, tf)) continue;   // the dead do nothing

            const uint32_t id = ent->GetId();
            if (nav.empty() && ag->move_speed > 0) continue;
            // On a large map the ground there may still be on its way: until then it stands still.
            // (Asked for its height over the ground now, it would keep a wrong one for good.)
            if (place_ready && !place_ready(tf->GetWorldPosition())) { seen[id] = true; continue; }
            auto filtered = object_ray && bridge ? object_ray(static_cast<schizo::ecs::Entity>(bridge->ecs_entity_id(tf))) : schizo::ecs::WorldRayFn{};
            world = filtered ? &filtered : scene_ray;
            seen[id] = true;
            glm::vec3 pos = tf->GetWorldPosition();
            Agent& st = state(id, pos, ag->patrol_radius);

            // Where the ground is under it: once, so it keeps that height over the ground.
            if (has_world && !st.ground_known) {
                float g = 0.0f;
                if (ground_below(*world, pos, g)) { st.ground_offset = std::clamp(pos.y - g, 0.0f, 3.0f); }
                st.ground_known = true;
            }

            // --- perception ------------------------------------------------
            glm::vec3 target_pos(0.0f);
            bool has_target = false;
            schizo::scene::Entity* target_ent = nullptr;
            if (ag->target_name == "$hostile" && bridge) {
                const auto self = static_cast<schizo::ecs::Entity>(bridge->ecs_entity_id(tf));
                float nearest = ag->sight_range * ag->sight_range;
                const auto* summon = bridge->world().try_get<schizo::ecs::AbilityObjectPart>(self);
                for (const auto& [other, candidate] : combat_targets) {
                    if (candidate == ent ||
                        (summon && summon->owner == static_cast<schizo::ecs::Entity>(bridge->ecs_entity_id(candidate->GetTransform())))) continue;
                    const auto p = candidate->GetTransform()->GetWorldPosition();
                    const float distance = glm::dot(p-pos, p-pos);
                    if (distance > nearest || !schizo::ecs::are_hostile(bridge->world(), self, other)) continue;
                    nearest = distance; target_pos = p; target_ent = candidate.get(); has_target = true;
                }
            } else {
            if (const auto tgt = named(ag->target_name)) {
                if (tgt->IsActiveInHierarchy() && tgt.get() != ent.get() && !(bridge && dead(*bridge, tgt->GetTransform()))) {
                    if (auto* ttf = tgt->GetTransform()) {
                        target_pos = ttf->GetWorldPosition();
                        has_target = true;
                        target_ent = tgt.get();
                    }
                }
            }
            }
            const glm::vec3 fwd = glm::normalize(glm::vec3(tf->GetWorldMatrix() * glm::vec4(0, 0, 1, 0)));
            if(ag->target_name=="Player")for(const auto& candidate:player_targets){auto p=candidate->GetTransform()->GetWorldPosition();if(!has_target||glm::distance(p,pos)<glm::distance(target_pos,pos)){target_pos=p;target_ent=candidate.get();has_target=true;}}
            bool provoked = false;
            if (bridge)
                if (const auto self = static_cast<schizo::ecs::Entity>(bridge->ecs_entity_id(tf)); bridge->world().valid(self)) {
                    auto& fw = bridge->world();
                    // Whom its faction has nothing against, it leaves alone.
                    if (const auto* f = has_target && target_ent ? fw.try_get<schizo::ecs::Faction>(self) : nullptr; f && !f->faction.empty())
                        if (const uint32_t t = bridge->ecs_entity_id(target_ent->GetTransform()); t != kNoEcsEntity && !schizo::ecs::are_hostile(fw, self, static_cast<schizo::ecs::Entity>(t))) {
                            has_target = false;
                            target_ent = nullptr;
                        }
                    // Who hurt it goes first.
                    if (const auto angry = schizo::ecs::aggro_target(fw, self); angry != schizo::ecs::null_entity && st.ignore <= 0.0f)
                        if (const auto who = bridge->object_of(static_cast<uint32_t>(angry)); who && who->IsActiveInHierarchy()) {
                            target_pos = who->GetTransform()->GetWorldPosition();
                            target_ent = who.get();
                            has_target = provoked = true;
                        }
                }
            const glm::vec3 eye = pos + glm::vec3(0.0f, 0.6f, 0.0f);
            const float dist = has_target ? glm::length(target_pos - pos) : 1e9f;
            // The line of sight only when it can matter -- the target in sight
            // range, or a chase on -- not a ray across half the world for every
            // agent, every frame, to a player it could not have seen anyway.
            const bool could_see = has_target && schizo::ecs::can_see(pos, fwd, ag->sight_fov_deg, ag->sight_range, target_pos);
            const bool need_line = has_target && (could_see || fighting(st.mode) || dist <= ag->sight_range);
            const bool clear_line = need_line && (!has_world || line_clear(*world, eye, target_pos + glm::vec3(0.0f, 0.3f, 0.0f)));
            const bool in_view = could_see && clear_line;
            const bool heard = has_target && dist <= ag->hears_target_within();
            bool hurt = false;
            float health = 100.0f;             // percent
            schizo::ecs::Entity me = schizo::ecs::null_entity;
            if (bridge) {
                const uint32_t mid = bridge->ecs_entity_id(tf);
                if (mid != kNoEcsEntity) {
                    me = static_cast<schizo::ecs::Entity>(mid);
                    if (const auto* a = bridge->world().try_get<schizo::ecs::AttributeSet>(me)) {
                        const float h = a->get("Health", -1.0f);
                        hurt = st.last_health >= 0.0f && h < st.last_health;
                        st.last_health = h;
                        if (const auto* full = a->find("Health"); full && full->max > 0.0f) health = 100.0f * h / full->max;
                    }
                }
            }
            schizo::ecs::MeleeFighter* mf = nullptr;
            const schizo::ecs::MovesetDef* mset = nullptr;
            if (bridge && me != schizo::ecs::null_entity)
                if ((mf = bridge->world().try_get<schizo::ecs::MeleeFighter>(me))) {
                    std::string msid = mf->moveset;
                    if (!mf->weapon.empty())
                        if (const auto* mwd = schizo::ecs::find_weapon(mf->weapon); mwd && !mwd->moveset.empty()) msid = mwd->moveset;
                    mset = schizo::ecs::find_moveset(msid);
                }
            const bool melee_ai = mf && mset;
            const bool melee_busy = melee_ai && (mf->act == schizo::ecs::MeleeFighter::Act::Move || mf->act == schizo::ecs::MeleeFighter::Act::Charging);
            bool noise = false;
            if (has_target)
                for (const auto& n : noises) noise = noise || glm::length(n - pos) <= ag->hearing_range;
            st.ignore = std::max(0.0f, st.ignore - dt);
            const bool sensed = has_target && (in_view || heard || hurt || noise || provoked) && (st.ignore <= 0.0f || hurt);
            if (sensed) {
                st.last_seen = target_pos;
                st.since_seen = 0.0f;
                if (!st.aware) calls.push_back({pos, target_pos});
            } else {
                st.since_seen += dt;
            }
            const bool senses = sensed || std::exchange(st.called, false);
            if (senses) st.aware = st.alarmed = true;
            if (hurt && !melee_ai) {   // (a melee fighter's poise says whether it staggers)
                st.stagger = 0.22f;
                if (has_target) {
                    glm::vec3 away = pos - target_pos; away.y = 0.0f;
                    st.knock = glm::length(away) > 1e-3f ? glm::normalize(away) * 2.5f : glm::vec3(0.0f);
                }
            }
            // --- what to do: its behaviour says -------------------------------
            const auto flat = [&](const glm::vec3& to) { return glm::length(glm::vec2(to.x - pos.x, to.z - pos.z)); };
            schizo::ecs::AgentSenses now;
            now.target     = has_target;
            now.sees       = in_view;
            now.hears      = heard || noise;
            now.hurt       = hurt;
            now.senses     = senses;
            now.alarmed    = st.alarmed;
            now.trail_ends = flat(st.last_seen) < 1.5f || st.since_seen > 12.0f;
            now.from_home  = flat(st.spawn);
            now.home       = now.from_home < 1.5f;
            now.health     = health;
            now.distance   = dist;
            now.sight      = ag->sight_range;
            now.reach      = ag->attack_range;
            now.leash      = ag->leash_radius;
            now.dice       = rnd01(id);
            const auto how_far = [&named, &flat](const std::string& name) {
                const auto& object = named(name);
                return object && object->IsActiveInHierarchy() && object->GetTransform() ? flat(object->GetTransform()->GetWorldPosition()) : 1e9f;
            };
            now.far_to = std::cref(how_far);
            if (bridge && me != schizo::ecs::null_entity) {
                now.world = &bridge->world();
                now.self  = me;
                now.bus   = &bridge->events();
                if (target_ent)
                    if (const uint32_t t = bridge->ecs_entity_id(target_ent->GetTransform()); t != kNoEcsEntity) now.other = static_cast<schizo::ecs::Entity>(t);
            }
            const schizo::ecs::BehaviorDef* tree = ag->behavior.empty() ? nullptr : schizo::ecs::find_behavior(ag->behavior);
            const schizo::ecs::AgentWish& wish = st.mind.think(tree ? *tree : schizo::ecs::default_behavior(), schizo::ecs::definitions_version(), now, dt);
            if (wish.calm) st.alarmed = false;
            if (wish.forget >= 0.0f) {
                st.ignore = wish.forget;
                st.windup = 0.0f;
                st.aware  = false;
                if (bridge && me != schizo::ecs::null_entity) schizo::ecs::clear_threat(bridge->world(), me);
            }
            const Mode next_mode = mode_for(wish.doing);
            const bool begins = next_mode != st.mode;
            if (begins) {
                if (next_mode == Mode::Patrol && st.mode == Mode::Return) st.pause = 1.0f;
                if (next_mode == Mode::Search) st.wander = st.last_seen;
                st.flee_turn = 0;
                st.mode = next_mode;
                st.last_goal = glm::vec3(1e9f);
            }
            if (!senses && !fighting(st.mode) && st.mode != Mode::Flee) st.aware = false;
            const bool visible = has_target && fighting(st.mode) && (in_view || heard || (hurt && clear_line));
            if (fighting(st.mode)) ++alerted_;

            // --- the attack -------------------------------------------------
            const std::string& with = wish.ability.empty() ? ag->ability : wish.ability;
            const schizo::ecs::AbilityDef* def = with.empty() ? nullptr : schizo::ecs::find_ability_def(with);
            const float keep = ag->keep_distance >= 0.0f ? ag->keep_distance : (ag->attack_range > 5.0f ? ag->attack_range * 0.6f : 0.0f);
            const float range_xz = [&] { glm::vec3 d = target_pos - pos; d.y = 0.0f; return glm::length(d); }();
            // Knocked down (knock_down): it neither attacks nor aims until it is up.
            const bool down = st.down > 0.0f;
            if (down) { st.down -= dt; st.windup = 0.0f; }
            // Status tags (gameplay_status.h): status.stunned -- it does nothing;
            // status.disarmed -- it does not attack.
            bool stunned = false, disarmed = false;
            if (bridge && me != schizo::ecs::null_entity)
                if (const auto* tg = bridge->world().try_get<schizo::ecs::GameplayTags>(me)) {
                    stunned = tg->has("status.stunned");
                    disarmed = tg->has("status.disarmed");
                }
            if (stunned || disarmed) st.windup = 0.0f;
            const bool in_range = !down && !stunned && !disarmed && visible && ag->attack_range > 0.0f && range_xz <= ag->attack_range && clear_line;
            st.cooldown = std::max(0.0f, st.cooldown - dt);
            const glm::vec3 target_vel = st.prev_target_known && dt > 0.0f ? (target_pos - st.prev_target) / dt : glm::vec3(0.0f);
            st.prev_target = target_pos;
            st.prev_target_known = has_target;
            bool attacking = false;
            const float melee_reach = melee_ai ? first_reach(*mset) : 0.0f;
            if (melee_ai) {
                schizo::ecs::World& mw = bridge->world();
                schizo::ecs::MeleeInput mi;
                schizo::ecs::Entity tid = schizo::ecs::null_entity;
                if (target_ent)
                    if (const uint32_t t = bridge->ecs_entity_id(target_ent->GetTransform()); t != kNoEcsEntity) tid = static_cast<schizo::ecs::Entity>(t);
                if (visible && mw.valid(tid)) mi.target = tid;
                st.m_self = me;
                st.m_target = mi.target;
                st.m_think = std::max(0.0f, st.m_think - dt);
                st.m_react = std::max(0.0f, st.m_react - dt);
                st.m_guard = std::max(0.0f, st.m_guard - dt);
                st.m_gap = std::max(0.0f, st.m_gap - dt);
                const bool able = !down && !stunned && !disarmed && visible && mi.target != schizo::ecs::null_entity;
                const auto* sa = mw.try_get<schizo::ecs::AttributeSet>(me);
                const auto* sat = sa ? sa->find("Stamina") : nullptr;
                const float stamina = sat ? sat->current : 1e9f;
                glm::vec3 to_t = target_pos - pos;
                to_t.y = 0.0f;
                const glm::vec3 dir_t = glm::length(to_t) > 1e-3f ? glm::normalize(to_t) : fwd;
                // A swing coming at it: guard it or step out of its way (now and then).
                if (able && !melee_busy && st.m_react <= 0.0f) {
                    const auto* of = mw.try_get<schizo::ecs::MeleeFighter>(tid);
                    const schizo::ecs::MovesetDef* oms = of ? schizo::ecs::find_moveset(of->moveset) : nullptr;
                    if (of && oms && of->act == schizo::ecs::MeleeFighter::Act::Move && of->move >= 0 &&
                        of->move < static_cast<int>(oms->moves.size())) {
                        const auto& om = oms->moves[static_cast<size_t>(of->move)];
                        if (om.kind == schizo::ecs::MeleeMove::Kind::Attack && !om.hits.empty() && of->t < om.hits.front().from &&
                            range_xz < std::max(om.reach, 2.0f) + 1.2f) {
                            st.m_react = 1.0f;   // (once a swing)
                            if (rnd01(id * 131u + st.m_count++) < mf->defense) {
                                const bool can_guard = mset->find(schizo::ecs::MeleeMove::Kind::Guard, "") >= 0 && stamina > 15.0f;
                                if (can_guard && rnd01(id * 977u + st.m_count++) < 0.55f) {
                                    st.m_guard = 0.8f;
                                } else {
                                    mi.dodge = true;
                                    mi.moving = true;
                                    const float side = rnd01(id * 53u + st.m_count++) < 0.5f ? 1.0f : -1.0f;
                                    mi.move_dir = glm::normalize(glm::vec3(dir_t.z * side, 0.0f, -dir_t.x * side) - dir_t * 0.4f);
                                    st.m_combo = 0;
                                }
                            }
                        }
                    }
                }
                mi.guard = st.m_guard > 0.0f && able;
                // Its attack: in reach and facing it, the pause over -- a combo of presses,
                // each as the swing before has struck (it chains at the cancel point).
                const float facing = glm::dot(glm::normalize(glm::vec3(fwd.x, 0.0f, fwd.z) + glm::vec3(1e-5f)), dir_t);
                if (able && !mi.dodge && !mi.guard) {
                    const bool in_swing = melee_busy && mf->move >= 0 && mf->move < static_cast<int>(mset->moves.size()) &&
                                          mset->moves[static_cast<size_t>(mf->move)].kind == schizo::ecs::MeleeMove::Kind::Attack;
                    if (st.m_combo > 0 && in_swing && st.m_gap <= 0.0f) {
                        const auto& cm = mset->moves[static_cast<size_t>(mf->move)];
                        if (cm.hits.empty() || mf->t >= cm.hits.front().from) {
                            mi.light = true;
                            --st.m_combo;
                            st.m_gap = 0.25f;
                        }
                    } else if (!melee_busy && st.m_combo > 0 && st.m_gap <= 0.0f) {
                        st.m_combo = 0;   // the chain ended (it was not taken): a pause
                        st.m_think = (0.4f + rnd01(id * 17u + st.m_count++) * 1.0f) * (1.6f - std::clamp(mf->aggression, 0.0f, 1.0f));
                    } else if (!melee_busy && st.m_combo == 0 && st.m_think <= 0.0f && range_xz <= melee_reach + 0.35f &&
                               swinging_at[mi.target] == 0 &&   // (another is at it: wait a turn)
                               facing > 0.82f && stamina > 8.0f) {
                        const float a = std::clamp(mf->aggression, 0.0f, 1.0f);
                        const bool heavy = rnd01(id * 29u + st.m_count++) < 0.22f;
                        if (heavy) { mi.heavy = true; st.m_combo = 0; }
                        else { mi.light = true; st.m_combo = static_cast<int>(rnd01(id * 41u + st.m_count++) * (1.0f + 2.5f * a)); }
                        st.m_gap = 0.3f;
                        st.m_think = heavy ? (0.6f + rnd01(id * 7u + st.m_count++)) * (1.6f - a) : 0.0f;
                        ++st.shots;
                        ++attacked_;
                    }
                }
                attacking = melee_busy;
                melee_in_[me] = mi;
            } else if (def && bridge && me != schizo::ecs::null_entity) {
                glm::vec3 hand = eye + fwd * 0.45f;
                // A gun in its hands: the shot leaves from the gun's muzzle.
                if (muzzle_of) {
                    glm::vec3 mz;
                    if (muzzle_of(id, mz)) hand = mz;
                }
                if (st.windup > 0.0f) {
                    attacking = true;
                    st.windup -= dt;
                    if (fx) fx->ability_windup(*def, hand, dt);
                    if (st.windup <= 0.0f) {
                        st.windup = 0.0f;
                        // Where the target will be when it gets there.
                        glm::vec3 aim_at = target_pos + glm::vec3(0.0f, 0.2f, 0.0f);
                        if (def->speed > 0.0f) aim_at += target_vel * (glm::length(aim_at - hand) / def->speed);
                        if (def->arc > 0.0f && def->speed > 0.0f) {
                            const float tt = glm::length(aim_at - hand) / def->speed;
                            aim_at.y += 0.5f * def->arc * tt * tt;   // aim above, it falls on the way
                        }
                        schizo::ecs::AbilityCastInput ci;
                        ci.origin = hand;
                        ci.aim = glm::normalize(aim_at - hand);
                        ci.caster_pos = pos;
                        const schizo::ecs::AbilityFired f =
                            schizo::ecs::ability_detail::fire(bridge->world(), me, *def, -1, ci, world, &bridge->events());
                        if (fx) fx->ability_fired(*def, f, hand);
                        if (f.on_actor || f.targets > 0) sources_.push_back(pos);
                        st.cooldown = std::max(0.2f, def->cooldown);
                        ++st.shots;
                        ++attacked_;
                    }
                } else if (in_range && st.cooldown <= 0.0f && st.stagger <= 0.0f) {
                    st.windup = std::max(0.05f, def->cast_time > 0.0f ? def->cast_time : 0.3f);
                    attacking = true;
                }
            } else if (in_range && bridge && me != schizo::ecs::null_entity) {
                // The AbilitySet path: at once, gated by the ability's own cooldown.
                attacking = true;
                schizo::ecs::Entity target_id = schizo::ecs::null_entity;
                if (target_ent)
                    if (const uint32_t t = bridge->ecs_entity_id(target_ent->GetTransform()); t != kNoEcsEntity)
                        target_id = static_cast<schizo::ecs::Entity>(t);
                if (schizo::ecs::try_activate_ability(bridge->world(), me, static_cast<size_t>(ag->ability_index), target_id)) {
                    ++st.shots;
                    ++attacked_;
                    sources_.push_back(pos);
                }
            }

            st.aiming = !melee_ai && visible && (in_range || attacking);
            // Where its eyes (and its gun, when it aims) go: at the target it sees,
            // to where it last saw one while it hunts, nowhere in particular on patrol.
            if (visible) { st.look = target_pos + glm::vec3(0.0f, 0.4f, 0.0f); st.look_weight = 1.0f; }
            else if (fighting(st.mode) && st.since_seen < 6.0f) { st.look = st.last_seen + glm::vec3(0.0f, 0.4f, 0.0f); st.look_weight = 0.7f; }
            else st.look_weight = 0.0f;

            // --- where to go -------------------------------------------------
            glm::vec3 goal = pos;
            // MoveSpeed (a bonus stat): % faster -- or slower, a Frost Nova's chill.
            float speed = ag->move_speed;
            if (bridge && me != schizo::ecs::null_entity)
                speed *= std::max(0.15f, 1.0f + schizo::ecs::bonus_stat(bridge->world().try_get<schizo::ecs::AttributeSet>(me), "MoveSpeed") / 100.0f);
            bool  hold = false;   // stand (a wind-up, a stagger, a pause on patrol)
            switch (st.mode) {
                case Mode::Chase:
                    if (visible) {
                        glm::vec3 to = target_pos - pos; to.y = 0.0f;
                        const float d = glm::length(to);
                        const glm::vec3 dir = d > 1e-3f ? to / d : fwd;
                        if (melee_ai) {
                            if (d > melee_reach * 0.9f || st.m_think <= 0.0f) {
                                goal = target_pos;                   // close in (or step in to strike)
                                if (d <= melee_reach * 0.7f) hold = true;
                            } else if (d < 0.9f) {
                                goal = pos - dir * 2.0f;             // too close: a step back
                                speed *= 0.5f;
                            } else {
                                st.strafe_timer -= dt;               // waiting: round it
                                if (st.strafe_timer <= 0.0f) { st.strafe = -st.strafe; st.strafe_timer = 1.0f + rnd01(id + st.m_count) * 1.5f; }
                                goal = pos + glm::vec3(dir.z * st.strafe, 0.0f, -dir.x * st.strafe) * 3.0f;
                                speed *= 0.4f;
                            }
                            if (st.m_guard > 0.0f) speed *= 0.5f;
                        } else if (keep <= 0.0f) {
                            goal = target_pos;                       // melee: close in
                            if (in_range && d <= ag->attack_range * 0.8f) hold = true;
                        } else if (d < keep * 0.7f) {
                            goal = pos - dir * 4.0f;                 // too close: back off
                        } else if (d > ag->attack_range * 0.95f || !clear_line) {
                            goal = target_pos;                       // too far or blocked: come on
                        } else {
                            // In its band: side-step while the attack recovers.
                            st.strafe_timer -= dt;
                            if (st.strafe_timer <= 0.0f) { st.strafe = -st.strafe; st.strafe_timer = 1.2f + rnd01(id) * 1.6f; }
                            const glm::vec3 side(dir.z * st.strafe, 0.0f, -dir.x * st.strafe);
                            goal = pos + side * 3.0f;
                            speed *= 0.6f;
                        }
                    } else {
                        goal = st.last_seen;                         // where it was last seen
                    }
                    break;
                case Mode::Search:
                    speed *= 0.5f;
                    if (!begins && (st.follower.arrived() || !st.follower.active())) {
                        const float a = rnd01(id + static_cast<uint32_t>(wish.left * 97.0f)) * 6.2831853f;
                        st.wander = st.last_seen + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * 4.0f;
                        st.last_goal = glm::vec3(1e9f);
                    }
                    goal = st.wander;
                    break;
                case Mode::Return:
                    goal = st.spawn;
                    speed *= 0.65f;
                    break;
                case Mode::Stand:
                case Mode::Attack:
                    hold = true;
                    break;
                case Mode::Flee: {
                    // Away from it; where that is no way out, further and further to the sides.
                    if (st.follower.arrived() && st.last_goal.x < 1e8f) {
                        st.flee_turn = st.flee_turn > 0 ? -st.flee_turn : st.flee_turn > -3 ? 1 - st.flee_turn : 0;
                        st.last_goal = glm::vec3(1e9f);
                    }
                    glm::vec3 away = pos - (has_target ? target_pos : st.last_seen); away.y = 0.0f;
                    away = glm::length(away) > 1e-3f ? glm::normalize(away) : -fwd;
                    goal = pos + glm::angleAxis(static_cast<float>(st.flee_turn) * 0.8f, glm::vec3(0.0f, 1.0f, 0.0f)) * away * 8.0f;
                    break;
                }
                case Mode::WalkTo:
                case Mode::Follow:
                    if (const auto& to = named(wish.object); to && to->GetTransform()) goal = to->GetTransform()->GetWorldPosition();
                    if (st.mode == Mode::WalkTo) speed *= 0.65f;
                    hold = wish.near_enough;
                    break;
                case Mode::Patrol:
                    speed *= 0.5f;
                    if (st.pause > 0.0f) { st.pause -= dt; hold = true; }
                    goal = st.patrol_goal;
                    break;
            }
            if (attacking && def) hold = true;   // a wind-up is stood still for: it can be seen coming
            if (st.stagger > 0.0f) { st.stagger -= dt; hold = true; }
            if (melee_busy) hold = true;   // its move carries it
            if (down || stunned) hold = true;
            if (fighting(st.mode) && !in_range) ++chasing_;   // closing in (or going to where it was seen)

            // --- move along the navmesh, round what is in the way ------------
            st.path_retry = std::max(0.0f, st.path_retry - dt);
            if (st.ground != nav.ground()) {
                // The ground is another one: a door was shut, or opened.
                st.ground = nav.ground();
                if (!st.whole_way || (st.follower.active() && !way_is_free(nav, pos, st.follower))) { st.last_goal = glm::vec3(1e9f); st.path_retry = 0.0f; }
            }
            if (ag->move_speed > 0 && path_budget && st.path_retry <= 0 && (!st.follower.active() || glm::length(goal - st.last_goal) > 1.0f)) {
                --path_budget;
                st.path_retry = dist < 60 ? .25f : 1.f;
                std::vector<glm::vec3> path;
                if (nav.find_way(pos, goal, path, st.whole_way) || !path.empty()) {
                    st.follower.set_path(std::move(path));
                    st.last_goal = goal;
                }
                // No way there: it goes as near as it can, and asks again when the ground has changed or much later.
                if (!st.whole_way) st.path_retry = 2.0f;
            }
            glm::vec3 vel(0.0f);
            if (!hold) {
                const auto steer = st.follower.steer(pos, speed);
                if (steer.moving) vel = steer.velocity;
            }
            if (st.stagger > 0.0f) vel += st.knock * (st.stagger / 0.22f);
            vel.y = 0.0f;
            // Apart from the others.
            for (const auto& o : others) {
                if (o.id == id) continue;
                glm::vec3 d = pos - o.pos; d.y = 0.0f;
                const float l = glm::length(d);
                if (l > 1e-3f && l < 1.4f) vel += d / l * (1.4f - l) * 2.5f;
            }
            if (ag->move_speed <= 0 || down || stunned || melee_busy) vel = glm::vec3(0.0f);
            const float vlen = glm::length(vel);
            if (has_world && vlen > 0.05f) vel = avoid(*world, st, pos, vel, vlen);
            glm::vec3 next = pos + vel * dt;
            if (has_world && vlen > 0.05f) {
                // Slide along what it would walk into.
                const glm::vec3 knee = pos + glm::vec3(0.0f, -st.ground_offset + 0.5f, 0.0f);
                const glm::vec3 step = next - pos;
                const float sl = glm::length(step);
                float t = 0.0f;
                glm::vec3 n(0.0f);
                if (sl > 1e-5f && (*world)(knee, step / sl, sl + 0.35f, t, n) && std::fabs(n.y) < 0.7f) {   // not the ground
                    glm::vec3 nh(n.x, 0.0f, n.z);
                    if (glm::length(nh) > 1e-3f) {
                        nh = glm::normalize(nh);
                        const glm::vec3 slide = step - nh * std::min(0.0f, glm::dot(step, nh));
                        next = pos + slide;
                    }
                }
            }
            if (has_world && ag->move_speed > 0) {
                float g = 0.0f;
                if (ground_below(*world, next, g)) {
                    const float want = g + st.ground_offset;
                    next.y = next.y + (want - next.y) * std::min(1.0f, 12.0f * dt);
                }
            }
            if (glm::length(next - pos) > 1e-5f) {
                tf->SetLocalPosition(tf->GetLocalPosition() + (next - pos));
                ++active_;
            }
            // Face the target while fighting, else the way it walks (a stunned one stays as it is).
            if (!stunned && !melee_busy) {
                glm::vec3 look = (visible && (in_range || attacking || hold || (melee_ai && dist < 10.0f))) ? (target_pos - pos) : vel;
                if (st.mode == Mode::Search && glm::length(vel) < 0.1f) look = fwd;
                look.y = 0.0f;
                if (glm::dot(look, look) > 1e-4f) {
                    const glm::quat want = glm::angleAxis(std::atan2(look.x, look.z), glm::vec3(0.0f, 1.0f, 0.0f));
                    const glm::quat now = tf->GetWorldRotation();
                    tf->SetWorldRotation(glm::slerp(now, want, std::min(1.0f, (attacking ? 12.0f : 7.0f) * dt)));
                }
            }
            if (st.mode == Mode::Patrol && st.follower.arrived() && st.pause <= 0.0f) {
                advance_patrol(st, ag->patrol_radius, id);
                st.pause = 0.8f + rnd01(id + st.patrol_leg * 31u) * 2.2f;
            }
        }

        // A camp fights together: those near one that noticed come too.
        for (const auto& [from, where] : calls)
            for (const auto& o : others) {
                if (glm::length(o.pos - from) > o.alert_radius) continue;
                auto it = agents_.find(o.id);
                if (it == agents_.end()) continue;
                Agent& a = *it->second;
                if (!a.aware && a.ignore <= 0.0f) {
                    a.aware = a.called = true;
                    a.last_seen = where;
                    a.since_seen = 0.0f;
                }
            }

        for (auto it = agents_.begin(); it != agents_.end(); )
            it = seen.count(it->first) ? std::next(it) : agents_.erase(it);
    }

    size_t agent_count()  const { return agents_.size(); }
    size_t chasing()      const { return chasing_; }
    size_t attacks_this_frame() const { return attacked_; }
    size_t moving()       const { return active_; }
    size_t alerted()      const { return alerted_; }
    /// Where the agents that hit their target this frame stood (a HUD's hit direction).
    const std::vector<glm::vec3>& attack_sources() const { return sources_; }
    /// What an agent is doing, for its animation.
    struct AnimInfo {
        bool     aiming = false;      // at a target it can see, in reach
        uint32_t shots = 0;           // attacks made so far
        bool     staggered = false;   // just hurt
        glm::vec3 look{0.0f};         // what it looks at (world), when look_weight > 0
        float    look_weight = 0.0f;  // 1: a target in sight; less: where one was last seen
    };
    /// Knocked down for `seconds` more (a blast): it holds still, does not attack
    /// or aim. Whoever animates it keeps this up while it lies and gets up.
    void knock_down(uint32_t id, float seconds) {
        auto it = agents_.find(id);
        if (it != agents_.end()) it->second->down = std::max(it->second->down, seconds);
    }
    bool is_down(uint32_t id) const {
        auto it = agents_.find(id);
        return it != agents_.end() && it->second->down > 0.0f;
    }
    AnimInfo anim_of(uint32_t id) const {
        auto it = agents_.find(id);
        if (it == agents_.end()) return {};
        return {it->second->aiming, it->second->shots, it->second->stagger > 0.0f, it->second->look, it->second->look_weight};
    }
    /// Where an agent's attack leaves from when it holds a weapon (the gun's
    /// muzzle), set by whoever knows where the weapon is drawn. false: from
    /// its hand.
    std::function<bool(uint32_t entity_id, glm::vec3& at)> muzzle_of;

    /// Whether every collider round a place is there (ScenePlaybackManager::PlaceReady). Not set: always.
    std::function<bool(const glm::vec3& at)> place_ready;

    /// What a melee fighter presses this frame (taken once: melee_play.h steps it).
    schizo::ecs::MeleeInput melee_input(schizo::ecs::Entity e) {
        auto it = melee_in_.find(e);
        if (it == melee_in_.end()) return {};
        schizo::ecs::MeleeInput in = it->second;
        it->second.light = it->second.heavy = it->second.dodge = it->second.parry = false;
        return in;
    }

    /// An agent's mode (Patrol when it is not an agent).
    Mode mode_of(uint32_t id) const {
        auto it = agents_.find(id);
        return it == agents_.end() ? Mode::Patrol : it->second->mode;
    }
    /// The step of its behaviour it is at ("" when it is not an agent).
    const std::string& step_of(uint32_t id) const {
        static const std::string none;
        auto it = agents_.find(id);
        return it == agents_.end() ? none : it->second->mind.at();
    }
    void   clear() { agents_ = decltype(agents_)(); noises_.clear(); sources_.clear(); melee_in_ = decltype(melee_in_)(); chasing_ = active_ = attacked_ = alerted_ = 0; }

    /// Re-express every agent's cached world-space state after a floating-origin
    /// rebase.
    ///
    /// A rebase moves the entities but not the numbers agents remember about
    /// them. Each of these is a separate way for an agent to go wrong, and none
    /// of them reports an error:
    ///   * spawn/patrol_goal -- the patrol route stays anchored to the old
    ///     origin, so the agent walks back toward where it used to live;
    ///   * last_goal -- compared against the new goal to decide whether to
    ///     repath, so a stale value suppresses the repath that would have
    ///     corrected everything else;
    ///   * the follower's path -- waypoints steering toward the old world;
    ///   * where the target was last seen, and where it searches.
    /// The caller must translate the NavMesh by the same shift.
    void apply_origin_shift(const glm::vec3& d) {
        if (d == glm::vec3(0.0f)) return;
        for (auto& kv : agents_) {
            Agent& a = *kv.second;
            a.spawn       += d;
            a.patrol_goal += d;
            a.last_seen   += d;
            a.wander      += d;
            a.prev_target += d;
            if (a.last_goal.x < 1e8f) a.last_goal += d;   // leave the "never pathed" sentinel alone
            a.follower.translate(d);
        }
        for (auto& n : noises_) n += d;
    }

private:
    /// Is there still ground under the next forty metres of its path?
    static bool way_is_free(const schizo::ai::NavMesh& nav, const glm::vec3& pos, const schizo::ai::PathFollower& follower) {
        constexpr float kAhead = 40.0f, kStride = 0.4f, kLevel = 1.5f;
        glm::vec3 from = pos;
        float     far = 0.0f;
        for (size_t i = follower.next(); i < follower.path().size() && far < kAhead; ++i) {
            const glm::vec3 to = follower.path()[i];
            const float     l = glm::length(to - from);
            for (float d = kStride; d < l && far + d < kAhead; d += kStride)
                if (!nav.contains(glm::mix(from, to, d / l), kLevel)) return false;
            far += l;
            from = to;
        }
        return true;
    }

    struct Agent {
        schizo::ai::PathFollower follower;
        Mode      mode = Mode::Patrol;
        schizo::ecs::AgentMind mind;
        bool      aware = false;         // it has noticed the target, and told the others
        bool      alarmed = false;       // since then, until its behaviour says calm
        bool      called = false;        // by another, since its last tick
        int       flee_turn = 0;
        glm::vec3 spawn{0.0f};
        glm::vec3 patrol_goal{0.0f};
        float path_retry = 0;
        bool  whole_way = true;        // its path leads to its goal, not only near it
        uint64_t ground = 0;           // NavMesh::ground() when it last looked
        glm::vec3 last_goal{1e9f};     // forces a path on the first tick
        glm::vec3 last_seen{0.0f}, wander{0.0f}, prev_target{0.0f};
        bool      prev_target_known = false;
        int       patrol_leg = 0;
        float     since_seen = 0.0f, pause = 0.0f, ignore = 0.0f;
        float     cooldown = 0.0f, windup = 0.0f, stagger = 0.0f;
        float     down = 0.0f;           // knocked down: seconds it stays so (kept up by whoever animates it)
        glm::vec3 knock{0.0f};
        float     strafe = 1.0f, strafe_timer = 0.0f;
        float     last_health = -1.0f;   // to notice being hurt
        float     ground_offset = 0.0f;  // its height over the ground
        bool      ground_known = false;
        float     avoid_side = 1.0f;     // which way it went round the last thing in its way
        // What it is doing, for its animation: aiming at a target in sight,
        // and how many attacks it has made (a new one: play the shot).
        bool      aiming = false;
        uint32_t  shots = 0;
        glm::vec3 look{0.0f};
        float     look_weight = 0.0f;
        // A melee fighter: its pause before the next attack, the presses left in its
        // combo, the gap before the next, a guard held, a reaction's cooldown.
        float     m_think = 0.5f, m_gap = 0.0f, m_guard = 0.0f, m_react = 0.0f;
        int       m_combo = 0;
        schizo::ecs::Entity m_self = schizo::ecs::null_entity, m_target = schizo::ecs::null_entity;
        uint32_t  m_count = 0;
    };

    static Mode mode_for(schizo::ecs::AgentWish::Do d) {
        using Do = schizo::ecs::AgentWish::Do;
        switch (d) {
            case Do::Patrol: return Mode::Patrol;
            case Do::Chase:  return Mode::Chase;
            case Do::Attack: return Mode::Attack;
            case Do::Search: return Mode::Search;
            case Do::GoHome: return Mode::Return;
            case Do::Flee:   return Mode::Flee;
            case Do::WalkTo: return Mode::WalkTo;
            case Do::Follow: return Mode::Follow;
            case Do::Stand:  break;
        }
        return Mode::Stand;
    }

    Agent& state(uint32_t id, const glm::vec3& pos, float patrol_radius) {
        auto it = agents_.find(id);
        if (it != agents_.end()) return *it->second;
        auto a = std::make_unique<Agent>();
        a->spawn = pos;
        a->strafe = (id & 1u) ? 1.0f : -1.0f;
        Agent* raw = a.get();
        advance_patrol(*raw, patrol_radius, id);
        agents_[id] = std::move(a);
        return *raw;
    }

    // A random point around the spawn (a stable sequence per agent), so
    // patrolling is visibly a walk about the camp.
    static void advance_patrol(Agent& a, float r, uint32_t id) {
        a.patrol_leg = a.patrol_leg + 1;
        const float ang = rnd01(id * 7919u + static_cast<uint32_t>(a.patrol_leg) * 104729u) * 6.2831853f;
        const float rr = r * (0.4f + 0.6f * rnd01(id * 31u + static_cast<uint32_t>(a.patrol_leg) * 613u));
        a.patrol_goal = a.spawn + glm::vec3(std::cos(ang), 0.0f, std::sin(ang)) * rr;
        a.last_goal = glm::vec3(1e9f);   // force a re-path to the new leg
    }
    /// How far its first light swing reaches (its moveset's), for closing in.
    static float first_reach(const schizo::ecs::MovesetDef& ms) {
        const int i = ms.find(schizo::ecs::MeleeMove::Kind::Attack, "light");
        return i >= 0 ? std::max(1.0f, ms.moves[static_cast<size_t>(i)].reach) : 2.0f;
    }
    static float rnd01(uint32_t h) {
        h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
        return static_cast<float>(h & 0xFFFFFFu) / static_cast<float>(0x1000000);
    }
    static bool line_clear(const schizo::ecs::WorldRayFn& world, const glm::vec3& from, const glm::vec3& to) {
        const glm::vec3 d = to - from;
        const float l = glm::length(d);
        if (l < 0.5f) return true;
        float t = 0.0f;
        glm::vec3 n(0.0f);
        return !world(from, d / l, l - 0.4f, t, n);
    }
    static bool ground_below(const schizo::ecs::WorldRayFn& world, const glm::vec3& p, float& ground_y) {
        float t = 0.0f;
        glm::vec3 n(0.0f);
        if (!world(p + glm::vec3(0.0f, 2.5f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 8.0f, t, n)) return false;
        ground_y = p.y + 2.5f - t;
        return true;
    }
    /// Look ahead along `vel`; when something solid is there, turn to the
    /// nearest way past it (keeping to the side it chose last).
    glm::vec3 avoid(const schizo::ecs::WorldRayFn& world, Agent& st, const glm::vec3& pos, const glm::vec3& vel, float speed) {
        const glm::vec3 knee = pos + glm::vec3(0.0f, -st.ground_offset + 0.6f, 0.0f);
        const float ahead = 1.0f + speed * 0.35f;
        const glm::vec3 dir = vel / speed;
        auto blocked = [&](const glm::vec3& d) {
            float t = 0.0f;
            glm::vec3 n(0.0f);
            if (!world(knee, d, ahead, t, n)) return false;
            return std::fabs(n.y) < 0.7f;   // ground ahead (a slope) is not in the way
        };
        if (!blocked(dir)) return vel;
        static const float angles[] = {25.0f, 50.0f, 75.0f, 100.0f, 130.0f};
        for (float a : angles)
            for (float side : {st.avoid_side, -st.avoid_side}) {
                const float r = glm::radians(a * side);
                const glm::vec3 d(dir.x * std::cos(r) - dir.z * std::sin(r), 0.0f, dir.x * std::sin(r) + dir.z * std::cos(r));
                if (!blocked(d)) { st.avoid_side = side; return d * speed; }
            }
        return vel * 0.2f;   // boxed in: edge forward and let the slide work it out
    }

    std::unordered_map<uint32_t, std::unique_ptr<Agent>> agents_;
    std::vector<glm::vec3> noises_, sources_;
    std::unordered_map<schizo::ecs::Entity, schizo::ecs::MeleeInput> melee_in_;
    size_t chasing_ = 0, active_ = 0, attacked_ = 0, alerted_ = 0;
};

}  // namespace schizo::editor
