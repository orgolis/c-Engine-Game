#pragma once

// ============================================================================
// Vehicles, and races.
// ============================================================================
//
//   vehicle hatchback                 track harbour
//     name Hatchback                    name Round the Harbour
//     speed 45                          laps 3
//     accelerates 16                  end
//     turns 100
//     boost 1.6
//     seat 0.4 0.5 0
//     camera 7
//     camera_height 2
//   end
//
// Files: assets/gameplay/vehicles/*.vehicle, assets/gameplay/tracks/*.track.
//
// An object with a Vehicle is one that can be driven: who uses it gets in, and out again.
// drive_vehicle() is how it answers to the pedals; walls and ground are the editor's part
// (play_vehicles.h). Where a track goes, objects with a Race Gate say: gate 1 is start and
// finish, and whoever goes through it begins the race.

#include "world.h"
#include "components.h"           // Transform, LocalToWorld
#include "definition_text.h"
#include "gameplay_events.h"
#include "authorable_components.h"
#include "component_serialize.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace schizo::ecs {

struct VehicleDef {
    std::string id, name;
    float max_speed    = 40.0f;   // m/s
    float accel        = 15.0f;   // m/s^2
    float brake_decel  = 25.0f;
    float reverse_speed = 10.0f;
    float turn_rate    = 90.0f;   // deg/s (at speed)
    float drag         = 5.0f;    // engine braking toward 0 when off-throttle
    float boost_mult   = 1.5f;    // top-speed multiplier while boosting
    float boost_accel  = 25.0f;   // extra accel while boosting
    std::string about;
    float boost_lasts  = 5.0f;    // s, from full to empty
    float boost_fills  = 20.0f;   // s
    glm::vec3 seat{0.0f, 0.5f, 0.0f};      // where the driver is, from the vehicle's middle
    glm::vec3 door{1.8f, 0.5f, 0.0f};      // where they get out
    float camera_distance = 7.0f, camera_height = 2.0f;
    bool  hides_driver = false;
    bool operator==(const VehicleDef&) const = default;
};
inline const def::Fields& vehicle_fields() {
    using D = VehicleDef;
    using def::field;
    static const def::Fields f = def::describe<D>("vehicle", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text(),
        }),
        def::under("Driving", {
            field<&D::max_speed>("speed", "top speed").unit("m/s").range(0, 400),
            field<&D::accel>("accelerates", "accelerates").unit("m/s2").range(0, 200),
            field<&D::brake_decel>("brakes", "brakes").unit("m/s2").range(0, 400),
            field<&D::drag>("rolls_out", "rolls out").unit("m/s2").range(0, 200).hint("How fast it gets slower with no foot on the pedal."),
            field<&D::reverse_speed>("backwards", "backwards").unit("m/s").range(0, 100),
            field<&D::turn_rate>("turns", "turns").unit("deg/s").range(0, 720),
        }),
        def::under("Boost", {
            field<&D::boost_mult>("boost", "top speed times").range(1, 10).hint("1: it has no boost."),
            field<&D::boost_accel>("boost_accelerates", "accelerates more by").unit("m/s2").range(0, 400),
            field<&D::boost_lasts>("boost_lasts", "lasts").unit("s").range(0.1, 600),
            field<&D::boost_fills>("boost_fills", "is full again after").unit("s").range(0.1, 3600),
        }),
        def::under("The driver", {
            field<&D::seat>("seat", "sits at").unit("m").hint("From the middle of the vehicle: to its left, up, forward."),
            field<&D::door>("door", "gets out at").unit("m").hint("From the middle of the vehicle. The other side, when there is no room."),
            field<&D::hides_driver>("closed", "hides who sits in it").hint("For a car with a roof."),
            field<&D::camera_distance>("camera", "camera behind by").unit("m").range(1, 100),
            field<&D::camera_height>("camera_height", "camera above by").unit("m").range(0, 50),
        }),
    });
    return f;
}
inline std::vector<VehicleDef> parse_vehicles_text(const std::string& text) { return def::read_blocks<VehicleDef>(vehicle_fields(), text); }

inline std::vector<VehicleDef>& vehicle_registry() { static std::vector<VehicleDef> r; return r; }
inline void register_vehicle(const VehicleDef& d) {
    for (auto& e : vehicle_registry()) if (e.id == d.id) { e = d; return; }
    vehicle_registry().push_back(d);
}
inline const VehicleDef* find_vehicle(const std::string& id) {
    for (const auto& e : vehicle_registry()) if (e.id == id) return &e;
    return nullptr;
}

struct VehicleInput { float throttle = 0.0f; float steer = 0.0f; bool brake = false; bool boost = false; };

struct Vehicle {
    std::string vehicle_id;
    float speed = 0.0f;       // signed, along heading (runtime)
    float heading = 0.0f;     // radians yaw (runtime)
    float boost = 100.0f;     // nitro 0..max (runtime)
    float max_boost = 100.0f;
    // Runtime: who drives, and what the pedals say.
    Entity driver = null_entity;
    VehicleInput asked;
    float asked_for = 0.0f;   // seconds this still counts
    float falls = 0.0f;       // m/s
    bool  known = false;      // its heading was taken from how it stands
};
/// Who sits in one, and in which. Gone with the Play.
struct Driving { Entity vehicle = null_entity; };

inline glm::vec3 heading_forward(float h) { return glm::vec3(std::sin(h), 0.0f, std::cos(h)); }

/// One step of how it answers: the new speed, heading and boost. How far it goes is speed * dt.
inline void step_vehicle(Vehicle& v, const VehicleDef& d, const VehicleInput& in, float dt) {
    const bool  boosting = in.boost && v.boost > 0.0f && d.boost_mult > 1.0f;
    const float accel = d.accel + (boosting ? d.boost_accel : 0.0f);
    const float top   = d.max_speed * (boosting ? d.boost_mult : 1.0f);

    if (in.throttle != 0.0f) {
        // Out of a boost it rolls back to its top speed, it does not jump there.
        const float next = v.speed + std::clamp(in.throttle, -1.0f, 1.0f) * accel * dt;
        v.speed = v.speed > top ? std::max(top, v.speed - d.drag * dt) : std::min(next, top);
    } else {                                   // engine braking toward 0
        const float s = std::max(0.0f, std::abs(v.speed) - d.drag * dt);
        v.speed = std::copysign(s, v.speed);
    }
    if (in.brake) {
        const float s = std::max(0.0f, std::abs(v.speed) - d.brake_decel * dt);
        v.speed = std::copysign(s, v.speed);
    }
    v.speed = std::max(v.speed, -d.reverse_speed);

    const float speed_factor = std::min(1.0f, std::abs(v.speed) / 5.0f);   // can't turn stationary
    const float dir = v.speed >= 0.0f ? 1.0f : -1.0f;                      // reverse inverts steering
    v.heading += glm::radians(d.turn_rate) * std::clamp(in.steer, -1.0f, 1.0f) * dt * speed_factor * dir;

    if (boosting) v.boost = std::max(0.0f, v.boost - v.max_boost / std::max(0.1f, d.boost_lasts) * dt);
    else          v.boost = std::min(v.max_boost, v.boost + v.max_boost / std::max(0.1f, d.boost_fills) * dt);
}

// Integrate the arcade drive model one step on the entity's Transform, for a world without
// walls and ground (a server, a check).
//
// Driving CLAIMS AUTHORITY over the transform. This system integrates position
// and heading every frame, so it is the owner of both; without the claim the
// editor's scene mirror overwrites the result the same frame and the vehicle
// does not move -- silently, with nothing reporting an error. The rule is
// general: a system that integrates a transform declares it owns it, so any
// caller gets the right behaviour without remembering to say so.
inline void drive_vehicle(World& w, Entity e, const VehicleInput& in, float dt) {
    Vehicle*   v = w.try_get<Vehicle>(e);
    Transform* t = w.try_get<Transform>(e);
    if (!v || !t) return;
    const VehicleDef* d = find_vehicle(v->vehicle_id);
    if (!d) return;
    if (!w.has<EcsAuthoritative>(e)) w.tag<EcsAuthoritative>(e);
    step_vehicle(*v, *d, in, dt);
    t->position += heading_forward(v->heading) * v->speed * dt;
    t->rotation = glm::angleAxis(v->heading, glm::vec3(0.0f, 1.0f, 0.0f));
}

/// The one somebody sits in (null_entity: none).
inline Entity vehicle_of(World& w, Entity who) {
    const Driving* d = w.try_get<Driving>(who);
    return d && w.valid(d->vehicle) && w.has<Vehicle>(d->vehicle) ? d->vehicle : null_entity;
}
inline void leave_vehicle(World& w, Entity who, GameplayEventBus* bus = nullptr) {
    const Entity v = vehicle_of(w, who);
    w.remove<Driving>(who);
    if (v == null_entity) return;
    if (Vehicle& it = w.get<Vehicle>(v); it.driver == who) it.driver = null_entity;
    if (bus) { GameplayEvent ev; ev.name = "vehicle.left"; ev.instigator = who; ev.target = v; ev.param = w.get<Vehicle>(v).vehicle_id; bus->publish(ev); }
}
/// False: somebody sits in it already.
inline bool enter_vehicle(World& w, Entity who, Entity vehicle, GameplayEventBus* bus = nullptr) {
    Vehicle* v = w.valid(vehicle) ? w.try_get<Vehicle>(vehicle) : nullptr;
    if (!v || !w.valid(who) || who == vehicle) return false;
    if (v->driver != who && v->driver != null_entity && vehicle_of(w, v->driver) == vehicle) return false;
    if (vehicle_of(w, who) == vehicle) return true;
    leave_vehicle(w, who, bus);
    w.get<Vehicle>(vehicle).driver = who;
    w.add<Driving>(who, Driving{vehicle});
    if (bus) { GameplayEvent ev; ev.name = "vehicle.entered"; ev.instigator = who; ev.target = vehicle; ev.param = w.get<Vehicle>(vehicle).vehicle_id; bus->publish(ev); }
    return true;
}

// ---------------- races ----------------
struct RaceTrack  {
    std::string id, name, about;
    int laps = 3;
    bool operator==(const RaceTrack&) const = default;
};
inline const def::Fields& track_fields() {
    using D = RaceTrack;
    using def::field;
    static const def::Fields f = def::describe<D>("race_track", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text(),
            field<&D::laps>("laps", "laps").range(1, 999).at_least(1),
        }),
    });
    return f;
}
inline std::vector<RaceTrack> parse_tracks_text(const std::string& text) { return def::read_blocks<RaceTrack>(track_fields(), text); }
inline std::vector<RaceTrack>& track_registry() { static std::vector<RaceTrack> r; return r; }
inline void register_track(const RaceTrack& t) {
    for (auto& e : track_registry()) if (e.id == t.id) { e = t; return; }
    track_registry().push_back(t);
}
inline const RaceTrack* find_track(const std::string& id) {
    for (const auto& e : track_registry()) if (e.id == id) return &e;
    return nullptr;
}

/// A place a race goes through. Gate 1 is start and finish.
struct RaceGate { std::string track; int number = 1; float radius = 8.0f; };
struct GatePlace { glm::vec3 position{0.0f}; float radius = 8.0f; int number = 1; };
/// The gates of a track in their order.
inline std::vector<GatePlace> gates_of(World& w, const std::string& track) {
    std::vector<GatePlace> all;
    w.each<RaceGate, LocalToWorld>([&](Entity, RaceGate& g, LocalToWorld& at) {
        if (g.track == track) all.push_back({glm::vec3(at.value[3]), g.radius, g.number});
    });
    std::sort(all.begin(), all.end(), [](const GatePlace& a, const GatePlace& b) {
        return a.number != b.number ? a.number < b.number : a.position.x != b.position.x ? a.position.x < b.position.x : a.position.z < b.position.z;
    });
    return all;
}

/// Somebody's best on a track, in seconds (0: none yet).
struct RaceRecord { std::string track; float lap = 0.0f, whole = 0.0f; };
struct RaceProgress {
    std::string track_id;
    int   next_checkpoint = 0;   // the gate they are on the way to, from 0
    int   lap = 0;               // done
    float time = 0.0f;           // total elapsed
    float lap_time = 0.0f;       // current lap elapsed
    float best_lap = 0.0f;       // of this race; 0 = none yet
    bool  finished = false;
    bool  outside = false;       // away from the last gate, so that it can count again
    std::vector<RaceRecord> records;       // kept in a saved game
};
inline RaceRecord& record_of(RaceProgress& p, const std::string& track) {
    for (auto& r : p.records) if (r.track == track) return r;
    p.records.push_back({track, 0.0f, 0.0f});
    return p.records.back();
}
inline bool racing(const RaceProgress& p) { return !p.track_id.empty() && !p.finished; }

/// Begins a race, the clock running. False: there is no such track, or it has no gates.
inline bool start_race(World& w, Entity who, const std::string& track, GameplayEventBus* bus = nullptr) {
    if (!w.valid(who) || !find_track(track)) return false;
    const auto gates = gates_of(w, track);
    if (gates.empty()) return false;
    if (!w.has<RaceProgress>(who)) w.add<RaceProgress>(who, RaceProgress{});
    RaceProgress& p = w.get<RaceProgress>(who);
    auto records = std::move(p.records);
    p = RaceProgress{};
    p.records = std::move(records);
    p.track_id = track;
    p.next_checkpoint = gates.size() > 1 ? 1 : 0;
    if (bus) { GameplayEvent ev; ev.name = "race.start"; ev.instigator = ev.target = who; ev.param = track; bus->publish(ev); }
    return true;
}
inline void stop_race(World& w, Entity who, GameplayEventBus* bus = nullptr) {
    RaceProgress* p = w.valid(who) ? w.try_get<RaceProgress>(who) : nullptr;
    if (!p || p->track_id.empty()) return;
    const std::string track = p->track_id;
    const bool given_up = !p->finished;
    p->track_id.clear();
    p->finished = false;
    if (given_up && bus) { GameplayEvent ev; ev.name = "race.stop"; ev.instigator = ev.target = who; ev.param = track; bus->publish(ev); }
}

/// The clocks, the gates, the laps, the finish. Who drives through gate 1 of a track begins it.
inline void tick_race(World& w, float dt, GameplayEventBus* bus = nullptr) {
    if (w.registry().view<RaceGate>().empty()) return;
    std::map<std::string, std::vector<GatePlace>> tracks;
    for (const auto& t : track_registry()) if (auto g = gates_of(w, t.id); !g.empty()) tracks.emplace(t.id, std::move(g));
    const auto place = [&](Entity e, glm::vec3& at) {
        const Entity v = vehicle_of(w, e);
        const LocalToWorld* m = w.try_get<LocalToWorld>(v == null_entity ? e : v);
        if (!m) return false;
        at = glm::vec3(m->value[3]);
        return true;
    };
    // Those who could begin one: they drive, and are in none, or done with it.
    std::vector<std::pair<Entity, std::string>> begin;
    w.each<Driving>([&](Entity e, Driving&) {
        glm::vec3 at;
        const RaceProgress* p = w.try_get<RaceProgress>(e);
        if ((p && racing(*p)) || !place(e, at)) return;
        for (const auto& [id, gates] : tracks) {
            if (glm::distance(at, gates.front().position) > gates.front().radius) continue;
            if (p && p->finished && p->track_id == id && !p->outside) continue;      // it has just crossed the finish
            begin.emplace_back(e, id);
            break;
        }
    });
    for (const auto& [e, id] : begin) start_race(w, e, id, bus);

    w.each<RaceProgress>([&](Entity e, RaceProgress& p) {
        const RaceTrack* track = find_track(p.track_id);
        const auto it = tracks.find(p.track_id);
        glm::vec3 at;
        if (!track || it == tracks.end() || !place(e, at)) return;
        const auto& gates = it->second;
        const auto tell = [&](const char* name, float value) {
            if (bus) { GameplayEvent ev; ev.name = name; ev.instigator = ev.target = e; ev.value = value; ev.param = p.track_id; bus->publish(ev); }
        };
        const size_t last = (static_cast<size_t>(p.next_checkpoint) + gates.size() - 1) % gates.size();
        if (glm::distance(at, gates[last].position) > gates[last].radius * 1.25f) p.outside = true;
        if (p.finished) return;
        p.time += dt;
        p.lap_time += dt;
        if (p.next_checkpoint >= static_cast<int>(gates.size())) p.next_checkpoint = 0;
        const auto& gate = gates[static_cast<size_t>(p.next_checkpoint)];
        if (glm::distance(at, gate.position) > gate.radius || (gates.size() == 1 && !p.outside)) return;
        p.outside = false;
        if (p.next_checkpoint != 0) {
            p.next_checkpoint = (p.next_checkpoint + 1) % static_cast<int>(gates.size());
            tell("race.checkpoint", static_cast<float>(p.next_checkpoint == 0 ? gates.size() : static_cast<size_t>(p.next_checkpoint)));
            return;
        }
        ++p.lap;
        p.next_checkpoint = gates.size() > 1 ? 1 : 0;
        const auto better = [](float& best, float now) { if (best <= 0.0f || now < best) best = now; };
        better(p.best_lap, p.lap_time);
        RaceRecord& record = record_of(p, p.track_id);
        better(record.lap, p.lap_time);
        tell("race.lap", p.lap_time);
        p.lap_time = 0.0f;
        if (p.lap >= track->laps) {
            p.finished = true;
            better(record.whole, p.time);
            tell("race.finish", p.time);
        }
    });
}

// How far along the track a racer is (higher = further): lap, then gate,
// then how near the next gate is.
inline float race_progress_score(World& w, Entity e) {
    const RaceProgress* p = w.try_get<RaceProgress>(e);
    if (!p || p->track_id.empty()) return -1.0f;
    if (p->finished) return 1.0e8f - p->time;            // who was first through the finish
    const auto gates = gates_of(w, p->track_id);
    const int n = static_cast<int>(gates.size());
    if (n == 0) return -1.0f;
    const int gone = p->next_checkpoint == 0 ? n - 1 : p->next_checkpoint - 1;     // gates of this lap behind them
    float score = static_cast<float>(p->lap) * 1000.0f + static_cast<float>(gone) * 10.0f;
    const Entity v = vehicle_of(w, e);
    if (const LocalToWorld* at = w.try_get<LocalToWorld>(v == null_entity ? e : v); at && p->next_checkpoint < n)
        score -= std::min(9.0f, glm::distance(glm::vec3(at->value[3]), gates[static_cast<size_t>(p->next_checkpoint)].position) * 0.005f);
    return score;
}
inline int race_rank(World& w, Entity racer, const std::vector<Entity>& racers) {
    const float mine = race_progress_score(w, racer);
    int rank = 1;
    for (Entity o : racers) if (o != racer && race_progress_score(w, o) > mine) ++rank;
    return rank;
}
/// All who are in the same race.
inline std::vector<Entity> racers_of(World& w, const std::string& track) {
    std::vector<Entity> all;
    w.each<RaceProgress>([&](Entity e, RaceProgress& p) { if (p.track_id == track) all.push_back(e); });
    return all;
}

// ---------------- saved ----------------
inline void serialize_vehicle(const void* obj, std::vector<uint8_t>& out) {
    const auto& v = *static_cast<const Vehicle*>(obj);
    detail::put_str(out, v.vehicle_id);
    detail::put_f32(out, v.max_boost);
}
inline void deserialize_vehicle(void* obj, const uint8_t* data, size_t n) {
    auto& v = *static_cast<Vehicle*>(obj);
    const uint8_t* p = data; const uint8_t* e = data + n;
    if (!detail::get_str(p, e, v.vehicle_id)) return;
    detail::get_f32(p, e, v.max_boost);
    v.speed = 0.0f; v.heading = 0.0f; v.boost = v.max_boost; v.known = false; v.falls = 0.0f;
}
inline void serialize_race(const void* obj, std::vector<uint8_t>& out) {
    const auto& p = *static_cast<const RaceProgress*>(obj);
    detail::put_str(out, p.track_id);
    detail::put_i32(out, p.next_checkpoint);
    detail::put_i32(out, p.lap);
    detail::put_f32(out, p.time);
    detail::put_f32(out, p.lap_time);
    detail::put_f32(out, p.best_lap);
    detail::put_i32(out, (p.finished ? 1 : 0) | (p.outside ? 2 : 0));
    detail::put_i32(out, static_cast<int32_t>(p.records.size()));
    for (const auto& r : p.records) { detail::put_str(out, r.track); detail::put_f32(out, r.lap); detail::put_f32(out, r.whole); }
}
inline void deserialize_race(void* obj, const uint8_t* data, size_t n) {
    auto& rp = *static_cast<RaceProgress*>(obj);
    rp = RaceProgress{};
    const uint8_t* p = data; const uint8_t* e = data + n;
    int32_t flags = 0, records = 0;
    if (!detail::get_str(p, e, rp.track_id) || !detail::get_i32(p, e, rp.next_checkpoint) || !detail::get_i32(p, e, rp.lap) ||      // (before 0.9.65 only the track)
        !detail::get_f32(p, e, rp.time) || !detail::get_f32(p, e, rp.lap_time) || !detail::get_f32(p, e, rp.best_lap) ||
        !detail::get_i32(p, e, flags) || !detail::get_i32(p, e, records)) return;
    rp.next_checkpoint = std::max(0, rp.next_checkpoint);
    rp.finished = (flags & 1) != 0;
    rp.outside  = (flags & 2) != 0;
    for (int32_t i = 0; i < records; ++i) {
        RaceRecord r;
        if (!detail::get_str(p, e, r.track) || !detail::get_f32(p, e, r.lap) || !detail::get_f32(p, e, r.whole)) return;
        rp.records.push_back(std::move(r));
    }
}
inline void serialize_race_gate(const void* obj, std::vector<uint8_t>& out) {
    const auto& g = *static_cast<const RaceGate*>(obj);
    detail::put_str(out, g.track); detail::put_i32(out, g.number); detail::put_f32(out, g.radius);
}
inline void deserialize_race_gate(void* obj, const uint8_t* data, size_t n) {
    auto& g = *static_cast<RaceGate*>(obj);
    const uint8_t* p = data; const uint8_t* e = data + n;
    if (detail::get_str(p, e, g.track) && detail::get_i32(p, e, g.number)) detail::get_f32(p, e, g.radius);
}
}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::Vehicle)
    GWS_REFLECT_FIELD(vehicle_id)
    GWS_REFLECT_FIELD(max_boost)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::RaceGate)
    GWS_REFLECT_FIELD(track)
    GWS_REFLECT_FIELD(number)
    GWS_REFLECT_FIELD(radius)
GWS_REFLECT_END()

namespace schizo::ecs {
inline void register_vehicle_components() {
    register_authorable(with_names<Vehicle>(make_authorable_custom<Vehicle>("Vehicle", &serialize_vehicle, &deserialize_vehicle)));
    register_authorable(set_by_the_game(make_authorable_custom<RaceProgress>("Race Progress", &serialize_race, &deserialize_race)));
    register_authorable(with_names<RaceGate>(make_authorable_custom<RaceGate>("Race Gate", &serialize_race_gate, &deserialize_race_gate)));
}

}  // namespace schizo::ecs
