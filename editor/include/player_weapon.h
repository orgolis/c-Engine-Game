#pragma once
// ============================================================================
// player_weapon -- the player's gun in Play mode, and what its shots leave.
//
// PlayerWeapon reads the mouse and keys (left: fire, right: aim, R: reload),
// fires through ecs::trigger_weapon from the camera, lets rounds stop on level
// geometry (the physics world's ray cast), hands recoil to the view, and keeps
// what the HUD shows: the crosshair's spread, a hit marker, the ammunition.
//
// ShotEffects draws the marks rounds leave where they hit the world, fading
// after a while (draw items appended each frame, like foliage). The muzzle,
// the tracers and what a hit throws up are particles: PlayEffects
// (play_effects.h), from the project's effect blocks or the built-in ones.
// ============================================================================

#include <spdlog/spdlog.h>
#include <cstdlib>
#include "ecs/gameplay_item_file.h"   // weapon blocks in .items files
#include "ecs/gameplay_loadout.h"     // the guns carried
#include "ecs/gameplay_weapons.h"
#include "ecs_bridge.h"
#include "play_effects.h"             // muzzle, tracers, impacts as particles
#include "material_cache.h"
#include "primitive_meshes.h"
#include "scene_playback_manager.h"
#include "physics_ray.h"             // rounds stop on level geometry

#include "vulkan/vulkan_render_graph.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <vector>
#include "profiler/live_switches.h"   // debug switches, changeable live

namespace schizo::editor {

/// Where a shot or an ability starts and which way it goes. In first person
/// that is the eye along the view. When the camera is away from the player
/// (third person), the view finds what the crosshair is on, and the shot
/// leaves the player's chest towards it -- a camera behind the player would
/// otherwise fire through the player and from the wrong place.
inline void aim_from_view(ScenePlaybackManager& play, const glm::vec3& cam_pos, const glm::vec3& cam_fwd, float range,
                          const schizo::ecs::WorldRayFn& world, glm::vec3& origin, glm::vec3& dir) {
    dir = glm::normalize(cam_fwd);
    origin = cam_pos + dir * 0.3f;
    auto* player = play.GetPlayerEntity();
    if (!player) return;
    const glm::vec3 chest = player->GetTransform()->GetWorldPosition() + glm::vec3(0.0f, 0.45f, 0.0f);
    if (glm::length(chest - cam_pos) < 0.8f) return;   // first person
    float t = range;
    glm::vec3 n(0.0f);
    const glm::vec3 target = (world && world(cam_pos, dir, range, t, n)) ? cam_pos + dir * t : cam_pos + dir * range;
    const glm::vec3 to = target - chest;
    if (glm::dot(to, to) < 1e-4f) return;
    dir = glm::normalize(to);
    origin = chest + dir * 0.35f;
}

/// Cubes that glow in one colour: the edges of the room a building needs.
inline void append_glowing(const std::vector<glm::mat4>& cubes, const glm::vec3& color, float intensity, const PrimitiveMeshCache& prims,
                           MaterialGpuCache& mats, gws::renderer::gpu::MaterialPool* pool, gws::renderer::gpu::TextureManager* textures,
                           std::vector<gws::renderer::gpu::DrawItem>& out) {
    if (cubes.empty() || !prims.cube) return;
    gws::assets::MaterialDesc d;
    d.name = "glow";
    d.base_color = glm::vec4(color, 1.0f);
    d.emissive = color;
    d.emissive_intensity = intensity;
    auto* material = mats.get_or_create(d, pool, textures);
    for (const auto& m : cubes) {
        gws::renderer::gpu::DrawItem di;
        di.mesh = prims.cube.get();
        di.material = material;
        di.model = m;
        di.casts_shadow = false;
        if (di.mesh && di.material) out.push_back(di);
    }
}

class ShotEffects {
public:
    struct Effect {
        enum class Kind : uint8_t { Flash, Tracer, Impact } kind = Kind::Flash;
        glm::vec3 a{0.0f}, b{0.0f}, normal{0.0f, 1.0f, 0.0f};
        glm::vec3 color{1.0f};
        float     size = 0.1f;
        float     age = 0.0f, life = 0.05f;
        float     glow = 8.0f;        // a flash's emissive strength
    };

    /// The marks the rounds leave (the flash, tracers and sparks are particles).
    void add(const std::vector<schizo::ecs::ShotTrace>& shots, const schizo::ecs::WeaponDef& wd, const glm::vec3& /*muzzle*/) {
        for (const auto& s : shots) {
            if (s.hit == schizo::ecs::ShotTrace::Hit::World && wd.impact_size > 0.0f) {
                effects_.push_back({Effect::Kind::Impact, s.end, s.end, s.normal, glm::vec3(0.05f), wd.impact_size, 0.0f, kImpactLife});
                ++impacts_;
            }
        }
        // Keep the newest marks only.
        while (impacts_ > kMaxImpacts) {
            for (auto it = effects_.begin(); it != effects_.end(); ++it)
                if (it->kind == Effect::Kind::Impact) {
                    effects_.erase(it);
                    --impacts_;
                    break;
                }
        }
    }

    /// One effect of any kind (abilities use flashes and tracers too).
    void push(const Effect& e) {
        effects_.push_back(e);
        if (e.kind == Effect::Kind::Impact) ++impacts_;
    }

    void update(float dt) {
        for (Effect& e : effects_) e.age += dt;
        const size_t before = effects_.size();
        effects_.erase(std::remove_if(effects_.begin(), effects_.end(), [](const Effect& e) { return e.age >= e.life; }), effects_.end());
        if (effects_.size() != before) {
            impacts_ = 0;
            for (const Effect& e : effects_) impacts_ += e.kind == Effect::Kind::Impact ? 1 : 0;
        }
    }
    void clear() {
        effects_.clear();
        impacts_ = 0;
    }
    /// The world was moved (floating origin): the marks stay where they were made.
    void apply_shift(const glm::vec3& d) { for (Effect& e : effects_) { e.a += d; e.b += d; } }
    size_t count() const { return effects_.size(); }

    void append(const PrimitiveMeshCache& prims, MaterialGpuCache& mats, gws::renderer::gpu::VulkanDevice* device,
                gws::renderer::gpu::MaterialPool* pool, gws::renderer::gpu::TextureManager* textures,
                std::vector<gws::renderer::gpu::DrawItem>& out) {
        auto glow = [&](const glm::vec3& c, float intensity) {
            gws::assets::MaterialDesc d;
            d.name = "shot_glow";
            d.base_color = glm::vec4(c, 1.0f);
            d.emissive = c;
            d.emissive_intensity = intensity;
            return mats.get_or_create(d, pool, textures);
        };
        gws::assets::MaterialDesc mark;
        mark.name = "shot_mark";
        mark.base_color = glm::vec4(0.04f, 0.04f, 0.04f, 1.0f);
        mark.roughness = 1.0f;
        gws::renderer::gpu::Material* mark_mat = mats.get_or_create(mark, pool, textures);
        for (const Effect& e : effects_) {
            gws::renderer::gpu::DrawItem di;
            switch (e.kind) {
                case Effect::Kind::Flash: {
                    di.mesh = prims.sphere.get();
                    di.material = glow(e.color, e.glow);
                    const float s = e.size * (1.0f - 0.5f * e.age / e.life);
                    di.model = glm::scale(glm::translate(glm::mat4(1.0f), e.a), glm::vec3(s));
                    break;
                }
                case Effect::Kind::Tracer: {
                    // A streak a few metres long, travelling along the path.
                    const glm::vec3 path = e.b - e.a;
                    const float     len = glm::length(path);
                    if (len < 1e-3f) continue;
                    const glm::vec3 dir = path / len;
                    // It travels the whole path over its life, so even a close
                    // shot shows for a few frames.
                    const float     head = std::min(len, len * e.age / std::max(1e-4f, e.life) + 1.0f);
                    const float     streak = std::min(4.0f, head);
                    const glm::vec3 mid = e.a + dir * (head - streak * 0.5f);
                    di.mesh = prims.cube.get();
                    di.material = glow(e.color, 25.0f);
                    di.model = glm::translate(glm::mat4(1.0f), mid) * basis_along(dir) *
                               glm::scale(glm::mat4(1.0f), glm::vec3(e.size, e.size, streak));
                    break;
                }
                case Effect::Kind::Impact: {
                    // A dark disc lying on the surface, fading out at the end.
                    const float fade = std::min(1.0f, (e.life - e.age) / 2.0f);
                    if (fade <= 0.0f) continue;
                    di.mesh = prims.cylinder.get();
                    di.material = mark_mat;
                    di.model = glm::translate(glm::mat4(1.0f), e.a + e.normal * 0.01f) * basis_up(e.normal) *
                               glm::scale(glm::mat4(1.0f), glm::vec3(e.size * fade, 0.01f, e.size * fade));
                    break;
                }
            }
            di.casts_shadow = false;   // light and marks, not objects
            if (di.mesh && di.material) out.push_back(di);
        }
    }

private:
    static constexpr float  kTracerSpeed = 350.0f;   // metres per second, slower than a real round so it can be seen
    static constexpr float  kTracerMinLife = 0.07f;  // ... and never gone in under four frames
    static constexpr float  kImpactLife = 12.0f;
    static constexpr size_t kMaxImpacts = 64;

    /// Rotation taking +Z to `dir`.
    static glm::mat4 basis_along(const glm::vec3& dir) {
        const glm::vec3 up = std::fabs(dir.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
        const glm::vec3 x = glm::normalize(glm::cross(up, dir)), y = glm::cross(dir, x);
        glm::mat4 m(1.0f);
        m[0] = glm::vec4(x, 0); m[1] = glm::vec4(y, 0); m[2] = glm::vec4(dir, 0);
        return m;
    }
    /// Rotation taking +Y to `n`.
    static glm::mat4 basis_up(const glm::vec3& n) {
        const glm::vec3 ref = std::fabs(n.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 0, 1);
        const glm::vec3 z = glm::normalize(glm::cross(ref, n)), x = glm::cross(n, z);
        glm::mat4 m(1.0f);
        m[0] = glm::vec4(x, 0); m[1] = glm::vec4(n, 0); m[2] = glm::vec4(z, 0);
        return m;
    }

    std::deque<Effect> effects_;
    size_t             impacts_ = 0;
};

class PlayerWeapon {
public:
    std::function<void(const std::string&,const glm::vec3&,const glm::vec3&,uint32_t)> network_input;
    /// Blades with a moveset are swung by their moves (melee_play.h). Off (an online
    /// client, whose hits are the host's to decide): the single networked swing.
    bool use_movesets = true;
    struct Input {
        bool fire_pressed = false, fire_held = false, aim_held = false, reload_pressed = false;
        int  cycle = 0;         // +1 next gun, -1 previous
        bool last = false;      // the gun in hand before
        int  select = -1;       // the gun carried at this place
    };
    struct Hud {
        bool  armed = false;
        float spread_deg = 0.0f;          // the crosshair's gap
        float view_zoom = 1.0f;           // field-of-view scale while aiming
        bool  aiming = false;             // the aim button is held (a camera rig moves in)
        float hit_marker = 0.0f;          // seconds the hit marker still shows
        int   ammo = 0, reserve = 0;
        bool  reloading = false;
        float reload_progress = 0.0f;     // 0..1 while reloading
        int   magazine = 0;               // the gun's magazine size
        bool  fired = false;              // a round went this frame (creatures hear it)
        const char* name = "";
        std::string weapon_id;            // the gun in hand ("" with none)
    };
    /// Where the gun in hand's muzzle is in first person (the gun model seen
    /// there), set each frame by whoever draws it: shots and the flash leave
    /// from it. Unset: a little right of and below the eye.
    void set_view_muzzle(const glm::vec3& at) { view_muzzle_ = at; has_view_muzzle_ = true; }
    void clear_view_muzzle() { has_view_muzzle_ = false; }
    const Hud& hud() const { return hud_; }

    /// One Play frame. `camera` is the view the player looks through.
    void update(float dt, ScenePlaybackManager& play, EcsSceneBridge& bridge, const glm::vec3& cam_pos, const glm::vec3& cam_fwd,
                const Input& in, ShotEffects& fx, PlayEffects* pfx = nullptr) {
        namespace ecs = schizo::ecs;
        hud_.armed = false;
        hud_.aiming = false;
        hud_.fired = false;
        hud_.weapon_id.clear();
        hud_.hit_marker = std::max(0.0f, hud_.hit_marker - dt);
        auto* player = play.GetPlayerEntity();
        if (!player || !play.IsPlaying() || play.IsPaused()) return;
        const uint32_t id = bridge.ecs_entity_id(player->GetTransform());
        ecs::World&    w = bridge.world();
        const ecs::Entity e = static_cast<ecs::Entity>(id);
        if (id == kNoEcsEntity || !w.valid(e)) return;
        // Another gun carried: the one in hand goes away, that one is drawn.
        if (in.cycle != 0) ecs::cycle_weapon(w, e, in.cycle, &bridge.events());
        else if (in.last) ecs::last_weapon(w, e, &bridge.events());
        else if (in.select >= 0) ecs::select_weapon(w, e, in.select, &bridge.events());
        auto* ws = w.try_get<ecs::WeaponState>(e);
        const ecs::WeaponDef* wd = ws ? ecs::find_weapon(ws->weapon_id) : nullptr;
        if (!ws || !wd) return;
        // A blade with a moveset is swung by melee_play.h (its presses, its moves): in hand, no gun.
        if (!wd->moveset.empty() && use_movesets) {
            lunge_left_ = 0.0f;
            hud_.name = wd->name.c_str();
            hud_.weapon_id = wd->id;
            return;
        }

        if (auto* inv = w.try_get<ecs::Inventory>(e)) ecs::sync_ammo_with_inventory(*ws, *inv);
        ws->aiming = in.aim_held;
        // R reloads; so does pulling the trigger on an empty magazine.
        if (in.reload_pressed || ((in.fire_pressed || in.fire_held) && ws->ammo_in_mag <= 0)) ecs::reload_weapon(*ws);

        // Rounds stop on level geometry: the physics world's ray.
        const ecs::WorldRayFn world = physics_world_ray(play.GetPhysicsWorld());
        std::vector<ecs::ShotTrace> shots;
        glm::vec3 origin, fwd;
        aim_from_view(play, cam_pos, cam_fwd, wd->range, world, origin, fwd);
        const bool third_person = glm::length(origin - (cam_pos + glm::normalize(cam_fwd) * 0.3f)) > 0.05f;
        // A blade swung at someone just out of reach: the player lunges onto them first
        // (motion warping) and the swing goes off as the lunge lands, at them.
        // GWS_NO_LUNGE=1: no lunge.
        bool press = in.fire_pressed, held = in.fire_held;
        const bool no_lunge = ::gws::live::on(::gws::live::NoLunge);
        if (lunge_left_ > 0.0f) {
            lunge_left_ -= dt;
            press = held = false;
            if (lunge_left_ <= 0.0f) {
                press = true;
                const glm::vec3 to = lunge_at_ - origin;
                if (glm::length(to) > 1e-3f) fwd = glm::normalize(to);
            }
        } else if (wd->melee && in.fire_pressed && ws->cooldown <= 0.0f && !no_lunge) {
            glm::vec3 at(0.0f);
            float gap = 0.0f;
            if (ecs::melee_lunge_target(w, e, origin, fwd, *wd, &world, 1.8f, 30.0f, &at, &gap)) {
                glm::vec3 dir = at - origin;
                dir.y = 0.0f;
                if (glm::length(dir) > 1e-3f) {
                    const float travel = gap - (wd->melee_reach - 0.7f);   // to well inside the reach
                    play.DashPlayer(glm::normalize(dir), travel, 0.16f);
                    lunge_left_ = 0.16f;
                    lunge_at_ = at;
                    press = false;
                    if (::gws::live::on(::gws::live::LogAnim)) spdlog::info("[test] lunge: {:.2f} m onto a target {:.2f} m out of reach", travel, gap - wd->melee_reach);
                }
            } else if (::gws::live::on(::gws::live::LogAnim)) {
                // (why not: the nearest few, how far past the reach, how far round, their health)
                std::string seen;
                int listed = 0;
                w.each<ecs::CombatActor, ecs::Transform>([&](ecs::Entity o, ecs::CombatActor& oc, ecs::Transform& ot) {
                    if (o == e || listed >= 6) return;
                    const ecs::Entity owner = ecs::damage_owner(w, o);
                    const ecs::HitSphere hb = ecs::combat_hurtbox(oc, ot.position);
                    const glm::vec3 to = hb.center - origin;
                    const float len = glm::length(to);
                    if (len > 8.0f || len < 1e-4f) return;
                    const auto* a = w.try_get<ecs::AttributeSet>(owner);
                    seen += fmt::format(" [{}gap {:.2f} m, {:.0f} deg, health {:.0f}]", owner == e ? "mine, " : "", len - hb.radius,
                                        glm::degrees(std::acos(std::clamp(glm::dot(to / len, glm::normalize(fwd)), -1.0f, 1.0f))), a ? a->get("Health") : -1.0f);
                    ++listed;
                });
                spdlog::info("[test] lunge: none (reach {:.1f}) -- within 8 m:{}", wd->melee_reach, seen);
            }
        }
        const int fired = ecs::trigger_weapon(w, e, origin, fwd, *ws, press, held, &bridge.events(),
                                              ++seed_, &world, &shots);
        if(network_input)network_input(wd->id,origin,fwd,(in.fire_pressed?1u:0u)|(in.fire_held?2u:0u)|(in.reload_pressed?4u:0u)|(in.aim_held?8u:0u)|(fired>0?16u:0u));
        hud_.fired = fired > 0;
        if (fired > 0) {
            // The muzzle sits a little right of and below the eye.
            const glm::vec3 right = glm::normalize(glm::cross(fwd, glm::vec3(0, 1, 0)));
            const glm::vec3 muzzle = third_person ? origin + fwd * 0.3f
                                   : has_view_muzzle_ ? view_muzzle_
                                                      : cam_pos + fwd * 0.8f + right * 0.18f - glm::vec3(0, 0.15f, 0);
            fx.add(shots, *wd, muzzle);
            if (pfx) pfx->gun_fired(*wd, muzzle, fwd, shots);
            for (const auto& s : shots)
                if (s.hit == ecs::ShotTrace::Hit::Actor) hud_.hit_marker = 0.15f;
        }
        // Recoil: degrees to the same path as mouse movement (radians / sensitivity).
        float kp = 0.0f, ky = 0.0f;
        ecs::take_recoil(*ws, kp, ky);
        if (kp != 0.0f || ky != 0.0f) {
            const float per_px = 0.0025f;
            // Mouse Y down looks down, so an upward kick is a negative Y delta.
            play.OnMouseDelta(glm::radians(ky) / per_px, -glm::radians(kp) / per_px);
        }

        hud_.armed = true;
        hud_.spread_deg = ecs::current_spread(*wd, *ws) *
            (1.0f - std::clamp(ecs::bonus_stat(w.try_get<ecs::AttributeSet>(e), "WeaponHandling"), 0.0f, 60.0f) / 100.0f);
        hud_.view_zoom = 1.0f + (wd->ads_fov_scale - 1.0f) * ws->aim;
        hud_.aiming = ws->aiming;
        hud_.ammo = ws->ammo_in_mag;
        hud_.reserve = ws->reserve;
        hud_.reloading = ws->reloading > 0.0f;
        hud_.reload_progress = hud_.reloading && wd->reload_time > 1e-3f
                                   ? std::clamp(1.0f - ws->reloading / wd->reload_time, 0.0f, 1.0f) : 0.0f;
        hud_.magazine = wd->mag_size;
        hud_.name = wd->name.c_str();
        hud_.weapon_id = wd->id;
    }

    /// The world was moved (floating origin): so is whom a lunge is for.
    void apply_shift(const glm::vec3& d) { lunge_at_ += d; }

private:
    Hud      hud_;
    uint64_t seed_ = 1;
    float lunge_left_ = 0.0f;   // a lunge under way: seconds until the swing goes off
    glm::vec3 lunge_at_{0.0f};   // at whom
    glm::vec3 view_muzzle_{0.0f};
    bool      has_view_muzzle_ = false;
};

}  // namespace schizo::editor
