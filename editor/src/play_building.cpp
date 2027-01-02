#include "play_building.h"

#include "ability_objects.h"
#include "collider_body.h"
#include "collider_component.h"
#include "ecs/gameplay_building.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_weapons.h"
#include "ecs_bridge.h"
#include "play_settings.h"
#include "play_ui.h"
#include "project_paths.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "scene_serializer.h"
#include "script_component.h"
#include "snapping.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <sstream>

namespace schizo::editor {

namespace {
using Object = std::shared_ptr<scene::Entity>;

ecs::Entity entity_of(EcsSceneBridge& bridge, const scene::Entity& o) { return static_cast<ecs::Entity>(bridge.ecs_entity_id(o.GetTransform())); }
glm::quat turn_of(float yaw) { return glm::angleAxis(glm::radians(yaw), glm::vec3(0, 1, 0)); }
glm::vec3 place_of(EcsSceneBridge& bridge, ecs::Entity e) {
    const auto o = bridge.object_of(static_cast<uint32_t>(e));
    return o ? o->GetTransform()->GetWorldPosition() : glm::vec3(1e9f);
}
bool is_guest(EcsSceneBridge& bridge) {
    const auto* policy = bridge.world().registry().ctx().find<ecs::DamageAuthority>();
    return policy && !policy->authoritative;
}
std::string named(const std::string& item) {
    const auto* d = ecs::find_item(item);
    return d && !d->name.empty() ? d->name : item;
}
std::map<std::string, RoomBox>& rooms() { static std::map<std::string, RoomBox> all; return all; }
std::string prefab_file(const std::string& prefab) { return (project_root() / prefab).string(); }

void take_out(const PlayedGame& g, const std::vector<Object>& objects) {
    if (g.scene) for (const auto& o : g.scene->RemoveEntities(objects).objects) g.play.RemoveBodyForEntity(o.entity->GetId());
}
}  // namespace

RoomBox room_of_objects(const std::vector<Object>& parts, const scene::Transform& root) {
    RoomBox box;
    const glm::vec3 middle = root.GetWorldPosition();
    const glm::quat back = glm::inverse(root.GetWorldRotation());
    glm::vec3 low(1e9f), high(-1e9f);
    for (const auto& part : parts) {
        const auto c = part->GetComponent<scene::ColliderComponent>();
        if (!c || c->IsTrigger()) continue;
        physics::BodyDesc d;
        glm::vec3 half(0.5f);
        if (collider_body(*c, *part->GetTransform(), false, d)) {
            using physics::ShapeType;
            half = d.shape == ShapeType::Box      ? d.half_extents
                 : d.shape == ShapeType::Sphere   ? glm::vec3(d.radius)
                 : d.shape == ShapeType::Capsule  ? glm::vec3(d.radius, 0.5f * d.height + d.radius, d.radius)
                                                  : glm::vec3(d.radius, 0.5f * d.height, d.radius);
        } else {
            half *= glm::abs(mirrored_size(*part->GetTransform()));       // a mesh: as large as its object
            d.position = part->GetTransform()->GetWorldPosition();
            d.rotation = part->GetTransform()->GetWorldRotation();
        }
        const glm::mat3 r = glm::mat3_cast(back * d.rotation);
        const glm::vec3 out = glm::abs(r[0]) * half.x + glm::abs(r[1]) * half.y + glm::abs(r[2]) * half.z, at = back * (d.position - middle);
        low  = glm::min(low, at - out);
        high = glm::max(high, at + out);
    }
    if (low.x <= high.x) { box.low = low; box.high = high; }
    return box;
}

RoomBox room_of(const std::string& prefab) {
    if (const auto it = rooms().find(prefab); it != rooms().end()) return it->second;
    RoomBox box;
    std::vector<Object> parts;
    const auto apart = std::make_shared<scene::Scene>("room");
    if (const Object root = SceneSerializer::LoadPrefab(prefab_file(prefab), apart, nullptr, &parts)) box = room_of_objects(parts, *root->GetTransform());
    return rooms()[prefab] = box;
}

bool has_room(const PlayedGame& g, const RoomBox& room, const glm::vec3& at, float yaw) {
    const auto* physics = g.play.GetPhysicsWorld();
    if (!physics) return true;
    // Free of the ground it stands on, which need not be quite level, and of what it touches.
    glm::vec3 low = room.low + glm::vec3(0.02f), high = room.high - glm::vec3(0.02f);
    low.y = std::min(room.low.y + 0.35f, 0.5f * (room.low.y + room.high.y));
    const glm::vec3 half = glm::max(0.5f * (high - low), glm::vec3(0.01f));
    const glm::vec3 middle = at + turn_of(yaw) * (0.5f * (low + high));
    if (physics->overlaps_box(middle, half, turn_of(yaw))) return false;
    // Nor where the player stands: a character is no body.
    const auto* player = g.play.GetPlayerEntity();
    if (!player) return true;
    const glm::vec3 to = glm::inverse(turn_of(yaw)) * (player->GetTransform()->GetWorldPosition() - middle);
    return std::abs(to.x) > half.x + 0.35f || std::abs(to.z) > half.z + 0.35f || to.y > half.y + 1.0f || to.y < -half.y - 1.5f;
}

std::shared_ptr<scene::Entity> build_at(const PlayedGame& g, ecs::Entity builder, const std::string& id, const glm::vec3& at,
                                        float yaw, std::string* why) {
    const auto no = [&](const std::string& reason) { if (why) *why = reason; return nullptr; };
    auto& w = g.bridge.world();
    const auto* d = ecs::find_buildable(id);
    if (!d || !w.valid(builder)) return no("{text.engine.build.unknown}");
    if (is_guest(g.bridge)) return no("{text.engine.build.host_builds}");
    if (glm::distance(place_of(g.bridge, builder), at) > d->reach + 3.0f) return no("{text.engine.build.too_far}");
    if (!g.play.PlaceReady(at, 2.0f) || !has_room(g, room_of(d->prefab), at, yaw)) return no("{text.engine.build.no_room}");
    if (!ecs::pay_for_building(w, builder, id)) return no("{text.engine.build.something_missing}");
    const Object root = place_prefab(g.scene, g.bridge, g.play, d->prefab, at, turn_of(yaw));
    if (!root) {                                                       // (its prefab cannot be read: the log says why)
        ecs::exchange_items(w, builder, {}, d->cost);
        return no("{text.engine.build.no_prefab}");
    }
    // (It has no entity of its own before the next step: until then its components wait.)
    if (const auto own = g.bridge.components_of(*root, /*make=*/true)) own.world->add<ecs::Building>(static_cast<ecs::Entity>(own.entity), ecs::Building{id, builder});
    return root;
}

bool take_down(const PlayedGame& g, ecs::Entity builder, const std::shared_ptr<scene::Entity>& building) {
    auto& w = g.bridge.world();
    if (!building || is_guest(g.bridge) || !w.valid(builder)) return false;
    const auto e = entity_of(g.bridge, *building);
    if (!w.valid(e) || !w.has<ecs::Building>(e)) return false;
    if (const auto* with = w.try_get<ecs::DealsWith>(builder); with && with->other == e) ecs::deal_with(w, builder, ecs::null_entity);
    const glm::vec3 at = building->GetTransform()->GetWorldPosition();
    int n = 0;
    for (const auto& item : ecs::take_down_building(w, builder, e, &g.bridge.events())) {
        const float a = static_cast<float>(n++) * 2.4f;                // around where it stood
        if (g.lay_down) g.lay_down(at + 0.6f * glm::vec3(std::cos(a), 0.0f, std::sin(a)), item);
    }
    take_out(g, {building});
    return true;
}

bool build_as_asked(const PlayedGame& g, ecs::Entity builder, const std::string& what, const std::string& asked) {
    std::istringstream in(asked);
    std::string id;
    glm::vec3 at{0.0f};
    float yaw = 0.0f;
    if (what == "build" && !(in >> id)) return false;
    if (!(in >> at.x >> at.y >> at.z) || !std::isfinite(at.x + at.y + at.z)) return false;
    at += g.play.OriginShift();
    if (what == "build") return (in >> yaw) && std::isfinite(yaw) && build_at(g, builder, id, at, yaw);
    // take_down: the one that stands there, near who asks.
    if (glm::distance(place_of(g.bridge, builder), at) > 30.0f) return false;
    Object found;
    g.bridge.world().each<ecs::Building>([&](ecs::Entity e, ecs::Building&) {
        if (glm::distance(place_of(g.bridge, e), at) < 0.25f) found = g.bridge.object_of(static_cast<uint32_t>(e));
    });
    return take_down(g, builder, found);
}

// ---------------- the player's own ----------------

void BuildMode::put_away(const PlayedGame& g) {
    if (!shown_.empty()) take_out(g, {shown_.front()});
    shown_.clear();
    edges_.clear();
    id_.clear();
    why_.clear();
}

void BuildMode::reset(const PlayedGame* g) {
    if (g) put_away(*g);
    rooms().clear();
    *this = BuildMode{};
}

std::shared_ptr<scene::Entity> BuildMode::aimed_building(const PlayedGame& g, const glm::vec3& eye, const glm::vec3& ahead) const {
    const auto* physics = g.play.GetPhysicsWorld();
    if (!physics) return nullptr;
    const auto hit = physics->raycast(eye, ahead, 12.0f);
    if (!hit.hit) return nullptr;
    const uint32_t id = g.play.EntityForBody(hit.body);
    for (Object o = g.scene->GetEntityById(id); o; o = o->GetParent()) {
        const auto e = entity_of(g.bridge, *o);
        if (g.bridge.world().valid(e) && g.bridge.world().has<ecs::Building>(e)) return o;
    }
    return nullptr;
}

void BuildMode::frame(const PlayedGame& g, PlayUi& ui, const std::string& project, const glm::vec3& eye, const glm::vec3& ahead,
                      const Input& in, const GoodsDo& ask) {
    const auto file = [&](const char* name) { return (std::filesystem::path(project) / "ui" / name).generic_string(); };
    auto& w = g.bridge.world();
    const auto* player = g.play.GetPlayerEntity();
    const auto  pe = player ? entity_of(g.bridge, *player) : ecs::null_entity;
    if (!player || !w.valid(pe)) { put_away(g); return; }

    if (in.open) {
        if (active()) put_away(g);
        else if (ui.shown(file("build.ui"))) ui.hide(file("build.ui"));
        else if (!ui.modal() && !ecs::buildable_registry().empty()) ui.show(file("build.ui"));
    }
    if (!chosen_.empty()) {
        put_away(g);
        const auto* d = ecs::find_buildable(chosen_);
        if (d && ecs::knows_building(w, pe, *d)) {
            ui.hide(file("build.ui"));
            // The prefab itself, as something to look at only.
            if (SceneSerializer::LoadPrefab(prefab_file(d->prefab), g.scene, nullptr, &shown_)) {
                for (const auto& part : shown_) {
                    if (auto s = part->GetComponent<scene::ScriptComponent>()) s->SetEnabled(false);
                    part->SetName("[net] preview");                    // (what the host does not send)
                }
                id_ = chosen_;
            }
        }
        chosen_.clear();
    }
    const bool want = active();
    if (want != ui.shown(file("build_hud.ui"))) want ? (void)ui.show(file("build_hud.ui")) : ui.hide(file("build_hud.ui"));
    if (!want) return;
    const auto* d = ecs::find_buildable(id_);
    if (!d || in.cancel || ui.modal() || shown_.empty() || !g.scene->GetEntityById(shown_.front()->GetId())) { put_away(g); return; }

    if (in.turn && d->turn > 0.0f) turned_ = std::fmod(turned_ + d->turn, 360.0f);
    const glm::vec3 feet = player->GetTransform()->GetWorldPosition();
    const glm::vec3 look = glm::length(ahead) > 0.0f ? glm::normalize(ahead) : glm::vec3(0, 0, -1);
    // Not what is between the camera and the player: from beside the head on. (Looking down has to stay the same.)
    const glm::vec3 head(feet.x, glm::clamp(eye.y, feet.y - 1.0f, feet.y + 2.0f), feet.z);
    const glm::vec3 from = eye + look * std::max(0.0f, glm::dot(head - eye, look));
    const float yaw = d->turn > 0.0f ? turned_ : glm::degrees(std::atan2(-look.x, -look.z));
    const RoomBox room = room_of(d->prefab);
    const glm::vec3 shift = g.play.OriginShift();

    glm::vec3 at = from + look * d->reach;
    bool on_ground = false;
    if (const auto* physics = g.play.GetPhysicsWorld()) {
        const auto hit = physics->raycast(from, look, d->reach);
        const bool side = hit.hit && hit.normal.y < 0.5f;
        if (hit.hit) at = hit.position + (side ? hit.normal * std::max(0.05f, 0.5f * d->grid) : glm::vec3(0.0f));
        const glm::vec3 snapped = snap_position(at - shift, d->grid) + shift;
        at.x = snapped.x; at.z = snapped.z;
        const auto ground = physics->raycast(at + glm::vec3(0, hit.hit && !side ? 1.0f : 0.1f, 0), {0, -1, 0}, 40.0f);
        on_ground = ground.hit && ground.distance > 0.0f;
        if (on_ground) at.y = ground.position.y - room.low.y;
    }
    why_ = !on_ground ? "{text.engine.build.no_ground}" : glm::distance(feet, at) > d->reach + 2.0f ? "{text.engine.build.too_far}" : !has_room(g, room, at, yaw) ? "{text.engine.build.no_room}" : "";
    if (why_.empty() && !ecs::can_build(w, pe, id_)) {
        const auto* bag = w.try_get<ecs::Inventory>(pe);
        for (const auto& c : d->cost) {
            const int have = bag ? ecs::inventory_count(*bag, c.item_id) : 0;
            if (have < c.quantity) why_ += (why_.empty() ? "Missing: " : ", ") + std::to_string(c.quantity - have) + " " + named(c.item_id);
        }
    }

    const Object& root = shown_.front();
    root->SetActive(true);
    root->GetTransform()->SetWorldPosition(at);
    root->GetTransform()->SetWorldRotation(turn_of(yaw));

    // The room it needs, as twelve edges.
    edges_.clear();
    const glm::mat4 m = glm::translate(glm::mat4(1.0f), at) * glm::mat4_cast(turn_of(yaw));
    const glm::vec3 size = room.high - room.low, middle = 0.5f * (room.low + room.high);
    const float thick = 0.03f;
    for (int axis = 0; axis < 3; ++axis)
        for (int corner = 0; corner < 4; ++corner) {
            const int a = (axis + 1) % 3, b = (axis + 2) % 3;
            glm::vec3 p = middle, s(thick);
            p[a] += (corner & 1 ? 0.5f : -0.5f) * size[a];
            p[b] += (corner & 2 ? 0.5f : -0.5f) * size[b];
            s[axis] = size[axis] + thick;
            edges_.push_back(m * glm::translate(glm::mat4(1.0f), p) * glm::scale(glm::mat4(1.0f), s));
        }

    const auto told = [&](const std::string& start, const glm::vec3& p, const char* end) {
        char b[160];
        std::snprintf(b, sizeof b, "%s%.3f %.3f %.3f%s", start.c_str(), p.x - shift.x, p.y - shift.y, p.z - shift.z, end);
        return std::string(b);
    };
    if (in.place && why_.empty()) {
        const std::string turned = " " + std::to_string(yaw);
        if (!(ask && ask("build", told(id_ + " ", at, turned.c_str())))) build_at(g, pe, id_, at, yaw, &why_);
    }
    const Object other = aimed_building(g, from, look);
    can_remove_ = other != nullptr;
    if (in.remove && other)
        if (!(ask && ask("take_down", told("", other->GetTransform()->GetWorldPosition(), "")))) take_down(g, pe, other);
}

bool BuildMode::value(const std::string& source, ui::UiValue& out) const {
    if (source.rfind("build.", 0) != 0) return false;
    const auto* d = ecs::find_buildable(id_);
    out.found = true;
    out.value = active() && fits() ? 1.0f : 0.0f;
    const auto& keys = play_settings();
    const std::string what = source.substr(6);
    if (what == "name") out.text = d ? (d->name.empty() ? d->id : d->name) : "";
    else if (what == "about") out.text = d ? d->about : "";
    else if (what == "why") out.text = why_;
    else if (what == "keys")
        out.text = "<b>" + keys.button_name("fire") + "</>  {text.engine.build.title}" + (d && d->turn > 0.0f ? "      <b>" + keys.button_name("reload") + "</>  {text.engine.build.turn}" : "") +
                   (can_remove_ ? "      <b>" + keys.button_name("take_down") + "</>  {text.engine.build.take_down}" : "") + "      <b>" + keys.button_name("build") + "</>  {text.engine.build.stop}";
    if (out.text.empty()) out.text = " ";
    return true;
}

void building_rows(ecs::World& w, ecs::Entity player, std::vector<ui::UiSlot>& out) {
    const auto* bag = w.try_get<ecs::Inventory>(player);
    for (const auto& d : ecs::buildable_registry()) {
        if (!ecs::knows_building(w, player, d)) continue;
        ui::UiSlot s;
        s.id     = d.id;
        s.name   = d.name.empty() ? d.id : d.name;
        s.detail = d.kind;
        s.icon   = d.icon;
        s.can    = true;                                     // (one can look where it would stand without having the things)
        s.marked = ecs::can_build(w, player, d.id);
        s.stats  = s.marked ? "{text.engine.build.yes}" : "-";
        s.info   = d.about;
        if (!d.cost.empty()) s.info += std::string(s.info.empty() ? "" : "\n\n") + "<b>{text.engine.build.costs}</>";
        for (const auto& c : d.cost) {
            const int have = bag ? ecs::inventory_count(*bag, c.item_id) : 0;
            s.info += std::string("\n") + (have < c.quantity ? "<c=1,0.55,0.5>" : "<c=0.6,0.95,0.65>") + std::to_string(std::min(have, c.quantity)) +
                      " / " + std::to_string(c.quantity) + "</>  " + named(c.item_id);
        }
        out.push_back(std::move(s));
    }
    std::stable_sort(out.begin(), out.end(), [](const ui::UiSlot& a, const ui::UiSlot& b) { return a.detail < b.detail; });
}

}  // namespace schizo::editor
