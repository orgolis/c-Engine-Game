#include "play_vehicles.h"

#include "ecs/gameplay_damage.h"
#include "ecs_bridge.h"
#include "physics/jolt_physics.h"
#include "play_settings.h"
#include "play_ui.h"
#include "scene.h"
#include "scene_playback_manager.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <sstream>

namespace schizo::editor {

namespace {
using Object = std::shared_ptr<scene::Entity>;

ecs::Entity entity_of(EcsSceneBridge& bridge, const scene::Entity& o) { return static_cast<ecs::Entity>(bridge.ecs_entity_id(o.GetTransform())); }
glm::quat turn_of(float heading) { return glm::angleAxis(heading, glm::vec3(0, 1, 0)); }
float heading_of(const glm::quat& q) { const glm::vec3 f = q * glm::vec3(0, 0, 1); return std::atan2(f.x, f.z); }
bool is_guest(EcsSceneBridge& bridge) {
    const auto* policy = bridge.world().registry().ctx().find<ecs::DamageAuthority>();
    return policy && !policy->authoritative;
}
void parts_of(const Object& o, std::vector<Object>& out) {
    out.push_back(o);
    for (const auto& c : o->GetChildren()) if (c) parts_of(c, out);
}
std::string clock_text(float seconds) {
    if (seconds <= 0.0f) return "-";
    char b[32];
    std::snprintf(b, sizeof b, "%d:%05.2f", static_cast<int>(seconds) / 60, std::fmod(seconds, 60.0f));
    return b;
}
}  // namespace

bool drive_as_asked(ecs::World& w, ecs::Entity who, const std::string& asked) {
    const auto e = ecs::vehicle_of(w, who);
    if (e == ecs::null_entity) return false;
    std::istringstream in(asked);
    ecs::VehicleInput p;
    int feet = 0;
    if (!(in >> p.throttle >> p.steer >> feet) || !std::isfinite(p.throttle + p.steer)) return false;
    p.brake = (feet & 1) != 0;
    p.boost = (feet & 2) != 0;
    auto& v = w.get<ecs::Vehicle>(e);
    v.asked = p;
    v.asked_for = 0.5f;
    return true;
}

namespace {
/// Beside the vehicle, where there is room: its door, the other side, behind it, ahead of it, on top of it.
glm::vec3 beside(const PlayedGame& g, const scene::Entity& vehicle, const ecs::VehicleDef* d, const std::vector<uint32_t>& own) {
    const glm::vec3 door = d ? d->door : glm::vec3(1.8f, 0.5f, 0.0f), at = vehicle.GetTransform()->GetWorldPosition();
    const glm::quat turn = turn_of(heading_of(vehicle.GetTransform()->GetWorldRotation()));
    const float off = std::max(std::abs(door.x), 1.0f);
    const auto* physics = g.play.GetPhysicsWorld();
    for (const glm::vec3 side : {door, glm::vec3(-door.x, door.y, door.z), glm::vec3(0, door.y, -2.0f * off), glm::vec3(0, door.y, 2.0f * off)}) {
        const glm::vec3 to = at + turn * side;
        if (physics) {
            const glm::vec3 from = at + glm::vec3(0.0f, 0.6f, 0.0f), way = to + glm::vec3(0.0f, 0.6f, 0.0f) - from;
            if (physics->raycast(from, way, glm::length(way), own).hit) continue;                    // not through a wall
            if (physics->overlaps_box(to + glm::vec3(0.0f, 0.6f, 0.0f), glm::vec3(0.35f, 0.6f, 0.35f), glm::quat(1, 0, 0, 0))) continue;
        }
        return to + glm::vec3(0.0f, 0.4f, 0.0f);
    }
    return at + glm::vec3(0.0f, 2.5f, 0.0f);
}
}  // namespace

void VehicleDriving::move(const PlayedGame& g, ecs::Entity e, float dt) {
    auto& w = g.bridge.world();
    auto& v = w.get<ecs::Vehicle>(e);
    const auto* d = ecs::find_vehicle(v.vehicle_id);
    const Object o = g.bridge.object_of(static_cast<uint32_t>(e));
    auto* physics = g.play.GetPhysicsWorld();
    if (!d || !o || !o->GetTransform() || !physics || !o->IsActiveInHierarchy()) return;
    auto* t = o->GetTransform();
    glm::vec3 at = t->GetWorldPosition();
    if (!g.play.PlaceReady(at, 4.0f)) return;                        // the ground is still to come

    auto [it, fresh] = bodies_.try_emplace(static_cast<uint32_t>(e));
    Body& body = it->second;
    if (fresh || !v.known) {
        std::vector<Object> parts;
        parts_of(o, parts);
        body.room = room_of_objects(parts, *t);
        body.parts.clear();
        for (const auto& p : parts) body.parts.push_back(p->GetId());
        if (!v.known) v.heading = heading_of(t->GetWorldRotation());
        v.known = true;
        body.up = t->GetWorldRotation() * glm::vec3(0, 1, 0);
        g.play.CarryObject(*o);                                      // from now on it moves
    }
    // (A body that is moved for the first time becomes another one.)
    body.own.clear();
    for (const uint32_t p : body.parts) if (const uint32_t b = g.play.BodyForEntity(p)) body.own.push_back(b);

    v.asked_for = std::max(0.0f, v.asked_for - dt);
    const ecs::VehicleInput in = v.asked_for > 0.0f ? v.asked : ecs::VehicleInput{};
    const bool stands = v.speed == 0.0f && v.falls == 0.0f && in.throttle == 0.0f;
    body.rests = stands ? body.rests + dt : 0.0f;
    if (body.rests > 1.0f && std::fmod(body.rests, 0.5f) >= dt) {    // parked: it looks now and then whether the ground is there
        v.boost = std::min(v.max_boost, v.boost + v.max_boost / std::max(0.1f, d->boost_fills) * dt);
        return;
    }
    if (v.falls == 0.0f) ecs::step_vehicle(v, *d, in, dt);

    const glm::vec3 half = 0.5f * (body.room.high - body.room.low), middle = 0.5f * (body.room.low + body.room.high);
    glm::quat turn = glm::quatLookAt(-glm::normalize(glm::cross(turn_of(v.heading) * glm::vec3(1, 0, 0), body.up)), body.up);
    const glm::vec3 ahead = turn * glm::vec3(0, 0, 1);

    // Ahead: how far it can go. What the physics moves is pushed, and does not stop it.
    glm::vec3 way = ahead * (v.speed * dt);
    if (v.speed != 0.0f) {
        const float to = v.speed > 0.0f ? 1.0f : -1.0f;
        float free = std::abs(v.speed) * dt;
        glm::vec3 wall(0.0f);
        for (const float height : {0.3f, 0.75f})
            for (const float across : {-0.95f, 0.0f, 0.95f}) {
                const glm::vec3 from = at + turn * (middle + glm::vec3(across * half.x, (2.0f * height - 1.0f) * half.y, 0.0f));
                std::vector<uint32_t> through = body.own;
                for (int tries = 0; tries < 4; ++tries) {
                    const auto hit = physics->raycast(from, ahead * to, half.z + free + 0.05f, through);
                    if (!hit.hit) break;
                    const uint32_t id = g.play.EntityForBody(hit.body);
                    if (id == 0 || physics->is_dynamic(hit.body)) { through.push_back(hit.body); continue; }
                    if (hit.normal.y > 0.6f) break;                  // a slope: it drives up
                    const float room = std::max(0.0f, hit.distance - half.z - 0.05f);
                    if (room < free) { free = room; wall = hit.normal; }
                    break;
                }
            }
        way = ahead * (to * free);
        if (wall != glm::vec3(0.0f)) {
            wall.y = 0.0f;
            wall = glm::length(wall) > 1e-3f ? glm::normalize(wall) : -ahead * to;
            const glm::vec3 going = ahead * to;
            const float into = std::clamp(-glm::dot(going, wall), 0.0f, 1.0f), hard = std::abs(v.speed) * into;
            if (into > 0.7f) v.speed = hard > 4.0f ? -v.speed * 0.15f : 0.0f;       // head on: it stops, and bounces back a little
            else {                                                                 // along it: it turns into the wall's way
                const glm::vec3 along = glm::normalize(going + wall * into);
                const float want = heading_of(glm::quatLookAt(-(along * to), glm::vec3(0, 1, 0)));
                v.heading += std::clamp(std::remainder(want - v.heading, 6.2831853f), -3.0f * dt, 3.0f * dt);
                v.speed *= 1.0f - into * std::min(1.0f, 4.0f * dt);
                way += (along * std::abs(v.speed) * dt - way) * 0.5f + wall * 0.01f;
            }
            if (hard > 3.0f) {
                ecs::GameplayEvent ev;
                ev.name = "vehicle.crash"; ev.instigator = v.driver; ev.target = e; ev.value = hard; ev.param = v.vehicle_id;
                g.bridge.events().publish(ev);
            }
        }
    }
    at += way;

    // Under it: the ground at its four corners.
    glm::vec3 hits[4];
    int under = 0;
    float sum = 0.0f;
    const float climbs = std::clamp(half.y, 0.4f, 1.0f), bottom = body.room.low.y;
    for (int i = 0; i < 4; ++i) {
        const glm::vec3 c = turn_of(v.heading) * glm::vec3((i & 1 ? 0.8f : -0.8f) * half.x, 0.0f, (i & 2 ? 0.8f : -0.8f) * half.z);
        const glm::vec3 from = at + c + glm::vec3(0.0f, bottom + climbs, 0.0f);
        const float down = climbs + 0.35f + std::max(0.0f, v.falls) * dt + 0.6f * half.z;
        std::vector<uint32_t> through = body.own;
        hits[i] = {from.x, 1e9f, from.z};
        for (int tries = 0; tries < 4; ++tries) {
            const auto hit = physics->raycast(from, {0, -1, 0}, down, through);
            if (!hit.hit) break;
            if (g.play.EntityForBody(hit.body) == 0 && physics->is_dynamic(hit.body)) { through.push_back(hit.body); continue; }
            if (hit.normal.y < 0.4f) break;
            hits[i] = hit.position;
            sum += hit.position.y;
            ++under;
            break;
        }
    }
    glm::vec3 up(0, 1, 0);
    float ground = -1e9f;
    if (under >= 2) {
        const float mean = sum / static_cast<float>(under);
        for (auto& h : hits) if (h.y > 1e8f) h.y = mean;
        up = glm::cross(hits[2] - hits[1], hits[3] - hits[0]);
        up = glm::length(up) > 1e-5f ? glm::normalize(up) : glm::vec3(0, 1, 0);
        if (up.y < 0.0f) up = -up;
        ground = mean - bottom;
    }
    const float drop = at.y - ground;
    if (under < 2 || (v.falls > 0.0f ? drop > v.falls * dt : drop > 0.35f + 0.3f * std::abs(v.speed) * dt)) {
        v.falls += 9.81f * dt;                                       // in the air
        at.y -= v.falls * dt;
        up = body.up;
    } else {
        v.falls = 0.0f;
        at.y = drop < 0.0f ? ground : at.y - std::min(drop, std::max(4.0f, std::abs(v.speed)) * dt);
    }
    body.up = glm::normalize(glm::mix(body.up, up, 1.0f - std::exp(-12.0f * dt)));
    turn = glm::quatLookAt(-glm::normalize(glm::cross(turn_of(v.heading) * glm::vec3(1, 0, 0), body.up)), body.up);
    t->SetWorldPosition(at);
    t->SetWorldRotation(turn);
    g.play.CarryObject(*o);
}

void VehicleDriving::show_gate(ecs::World& w, ecs::Entity player) {
    gate_.clear();
    const auto* p = w.try_get<ecs::RaceProgress>(player);
    if (!p || !ecs::racing(*p)) return;
    const auto gates = ecs::gates_of(w, p->track_id);
    if (gates.empty()) return;
    const size_t next = static_cast<size_t>(std::clamp(p->next_checkpoint, 0, static_cast<int>(gates.size()) - 1));
    const glm::vec3 to = gates[next].position, from = gates[(next + gates.size() - 1) % gates.size()].position;
    glm::vec3 way = to - from;
    way.y = 0.0f;
    way = glm::length(way) > 0.1f ? glm::normalize(way) : glm::vec3(0, 0, 1);
    const glm::vec3 side = glm::cross(glm::vec3(0, 1, 0), way);
    constexpr int kParts = 40;
    const float r = gates[next].radius, piece = 6.2831853f * r / kParts;
    for (int i = 0; i < kParts; ++i) {
        const float a = 6.2831853f * (static_cast<float>(i) + 0.5f) / kParts;
        const glm::vec3 out = std::cos(a) * side + std::sin(a) * glm::vec3(0, 1, 0), along = -std::sin(a) * side + std::cos(a) * glm::vec3(0, 1, 0);
        const glm::mat4 m(glm::vec4(along * piece * 1.02f, 0), glm::vec4(out * 0.18f, 0), glm::vec4(way * 0.18f, 0), glm::vec4(to + out * r, 1));
        gate_.push_back(m);
    }
}

void VehicleDriving::frame(const PlayedGame& g, PlayUi& ui, const std::string& project, const Input& in, float dt, const GoodsDo& ask) {
    auto& w = g.bridge.world();
    const auto* player = g.play.GetPlayerEntity();
    const auto  pe = player ? entity_of(g.bridge, *player) : ecs::null_entity;
    const auto  file = [&](const char* name) { return (std::filesystem::path(project) / "ui" / name).generic_string(); };
    if (!player || !w.valid(pe)) { driving_ = false; g.play.SetSeat(nullptr); return; }
    const bool guest = is_guest(g.bridge);

    hands_full_ = driving_ || (hands_full_ && in.held);              // (the key that got them out gets nobody in again)
    ecs::Entity e = ecs::vehicle_of(w, pe);
    if (e != ecs::null_entity && ((in.leave && driving_) || !in.alive)) {
        if (!(ask && ask("leave_vehicle", ""))) ecs::leave_vehicle(w, pe, &g.bridge.events());
        e = ecs::vehicle_of(w, pe);
    }
    if (e != ecs::null_entity) {
        auto& v = w.get<ecs::Vehicle>(e);
        v.asked = in.pedals;
        v.asked_for = 0.25f;
        tells_ -= dt;
        if (guest && ask && tells_ <= 0.0f) {
            char b[64];
            std::snprintf(b, sizeof b, "%.2f %.2f %d", in.pedals.throttle, in.pedals.steer, (in.pedals.brake ? 1 : 0) | (in.pedals.boost ? 2 : 0));
            ask("drive", b);
            tells_ = 0.05f;
        }
    }

    if (!guest) {
        std::vector<ecs::Entity> all;
        w.each<ecs::Vehicle>([&](ecs::Entity x, ecs::Vehicle& v) {
            if (v.driver != ecs::null_entity && ecs::vehicle_of(w, v.driver) != x) v.driver = ecs::null_entity;
            all.push_back(x);
        });
        for (const auto x : all) move(g, x, dt);
    }

    // The player's seat, and the camera behind it.
    const Object car = e == ecs::null_entity ? nullptr : g.bridge.object_of(static_cast<uint32_t>(e));
    const auto* d = car ? ecs::find_vehicle(w.get<ecs::Vehicle>(e).vehicle_id) : nullptr;
    if (car && d) {
        const auto* t = car->GetTransform();
        const float heading = heading_of(t->GetWorldRotation());
        ScenePlaybackManager::Seat seat;
        seat.position = t->GetWorldPosition() + t->GetWorldRotation() * d->seat;
        seat.rotation = turn_of(heading + 3.14159265f);              // a person's front is -Z
        seat.look = heading + 3.14159265f;
        seat.turned = driving_ ? std::remainder(heading - heading_, 6.2831853f) : 0.0f;
        seat.enters = !driving_;
        seat.follow = std::abs(w.get<ecs::Vehicle>(e).speed) > 3.0f;
        const auto it = bodies_.find(static_cast<uint32_t>(e));
        if (it != bodies_.end()) seat.own = it->second.own;
        g.play.SetSeat(&seat);
        heading_ = heading;
        in_ = car->GetId();
        rig_ = ecs::CameraRig{};
        rig_.orbit = true;
        hides_driver_ = d->hides_driver;
        rig_.shoulder = rig_.aim_shoulder = 0.0f;
        rig_.distance = rig_.aim_distance = d->camera_distance;
        rig_.height = d->camera_height - d->seat.y;
        rig_.return_speed = 12.0f;
        driving_ = true;
    } else {
        g.play.SetSeat(nullptr);
        if (const Object was = driving_ && g.scene ? g.scene->GetEntityById(in_) : nullptr; was && in.alive) {
            const auto x = entity_of(g.bridge, *was);
            const auto* v = w.valid(x) ? w.try_get<ecs::Vehicle>(x) : nullptr;
            std::vector<uint32_t> own;
            std::vector<Object> parts;
            parts_of(was, parts);
            for (const auto& part : parts) if (const uint32_t b = g.play.BodyForEntity(part->GetId())) own.push_back(b);
            g.play.TeleportPlayer(beside(g, *was, v ? ecs::find_vehicle(v->vehicle_id) : nullptr, own), turn_of(heading_ + 3.14159265f));
        }
        driving_ = false;
    }

    // What it shows.
    const auto* p = w.try_get<ecs::RaceProgress>(pe);
    finished_for_ = p && p->finished ? finished_for_ + dt : 0.0f;
    const bool race = p && !p->track_id.empty() && finished_for_ < 8.0f;
    if (driving_ != ui.shown(file("vehicle_hud.ui"))) driving_ ? (void)ui.show(file("vehicle_hud.ui")) : ui.hide(file("vehicle_hud.ui"));
    if (race != ui.shown(file("race_hud.ui"))) race ? (void)ui.show(file("race_hud.ui")) : ui.hide(file("race_hud.ui"));
    show_gate(w, pe);
}

bool VehicleDriving::value(ecs::World& w, ecs::Entity player, const std::string& source, ui::UiValue& out) const {
    const bool vehicle = source.rfind("vehicle.", 0) == 0;
    if (!vehicle && source.rfind("race.", 0) != 0) return false;
    out.found = true;
    out.text = " ";
    if (!w.valid(player)) return true;
    const std::string what = source.substr(source.find('.') + 1);
    if (vehicle) {
        const auto  e = ecs::vehicle_of(w, player);
        const auto* v = e == ecs::null_entity ? nullptr : &w.get<ecs::Vehicle>(e);
        const auto* d = v ? ecs::find_vehicle(v->vehicle_id) : nullptr;
        if (!d) return true;
        if (what == "speed") {                                       // km/h
            out.value = std::abs(v->speed) * 3.6f;
            out.max = d->max_speed * std::max(1.0f, d->boost_mult) * 3.6f;
            out.text = std::to_string(static_cast<int>(std::lround(out.value)));
        } else if (what == "boost") {
            out.value = d->boost_mult > 1.0f ? v->boost : 0.0f;
            out.max = std::max(1.0f, v->max_boost);
            out.text = std::to_string(static_cast<int>(std::lround(100.0f * out.value / out.max)));
        } else if (what == "name") out.text = d->name.empty() ? d->id : d->name;
        else if (what == "keys") {
            const auto& keys = play_settings();
            out.text = "<b>" + keys.button_name("jump") + "</>  {text.engine.drive.brake}" + (d->boost_mult > 1.0f ? "      <b>" + keys.button_name("sprint") + "</>  {text.engine.drive.boost}" : "") +
                       "      <b>" + keys.button_name("interact") + "</>  {text.engine.drive.get_out}";
        }
        return true;
    }
    const auto* p = w.try_get<ecs::RaceProgress>(player);
    const auto* t = p ? ecs::find_track(p->track_id) : nullptr;
    if (!t) return true;
    if (what == "name") out.text = t->name.empty() ? t->id : t->name;
    else if (what == "lap") {
        out.value = static_cast<float>(std::min(p->lap + 1, t->laps));
        out.max = static_cast<float>(t->laps);
        out.text = std::to_string(std::min(p->lap + 1, t->laps)) + " / " + std::to_string(t->laps);
    } else if (what == "time") { out.value = p->time; out.text = clock_text(p->time); }
    else if (what == "lap_time") { out.value = p->lap_time; out.text = clock_text(p->lap_time); }
    else if (what == "best" || what == "record") {
        float best = 0.0f;
        for (const auto& r : p->records) if (r.track == p->track_id) best = what == "best" ? r.lap : r.whole;
        out.value = best;
        out.text = clock_text(best);
    } else if (what == "rank") {
        const auto all = ecs::racers_of(w, p->track_id);
        out.value = static_cast<float>(ecs::race_rank(w, player, all));
        out.max = static_cast<float>(all.size());
        out.text = all.size() < 2 ? " " : std::to_string(static_cast<int>(out.value)) + " / " + std::to_string(all.size());
    } else if (what == "state") {
        out.value = p->finished ? 1.0f : 0.0f;
        out.text = p->finished ? ui::engine_says("engine.race.finished", {clock_text(p->time)}) : " ";
    }
    return true;
}

}  // namespace schizo::editor
