#include "debug_view.h"

#include "asset_path_util.h"
#include "camera_component.h"
#include "collider_component.h"
#include "collider_mesh.h"
#include "ecs_bridge.h"
#include "editor_state.h"
#include "fog_volume_component.h"
#include "light_component.h"
#include "npc_agent_component.h"
#include "play_ui.h"                 // ui_output_srgb
#include "scene.h"
#include "play_cameras.h"
#include "play_joints.h"
#include "scene_playback_manager.h"

#include "ecs/components.h"
#include "ecs/gameplay_hit_parts.h"
#include "ecs/gameplay_stealth.h"
#include "ecs/gameplay_triggers.h"
#include "ecs/world.h"
#include "physics/jolt_physics.h"
#include "profiler/profiler.h"
#include "vulkan/vulkan_debug_lines.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_g_buffer.h"
#include "vulkan/vulkan_post_processing.h"
#include "vulkan/vulkan_render_graph.h"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace sc = schizo::scene;
using gws::renderer::gpu::DebugLine;

namespace {

constexpr float kFar = ColliderLines::kFar;      // lights, agents and volumes too
constexpr float kNavRadius = 60.0f, kNavAgain = 10.0f;

// The models of the Mesh colliders, read by a thread of its own: a large one takes a second.
// It also looks every two seconds whether a file has changed.
class ColliderModels {
public:
    ~ColliderModels() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    /// Null until it has been read.
    const ModelEdges* get(const std::string& path) {
        const auto [at, first] = mine_.try_emplace(path);
        if (first) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                files_.try_emplace(path);
                news_ = true;
            }
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
            wake_.notify_all();
        }
        return at->second.get();
    }
    /// Takes over what has been read. The number of times there was something.
    uint64_t take() {
        std::vector<std::pair<std::string, std::unique_ptr<ModelEdges>>> ready;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ready.swap(ready_);
        }
        for (auto& [path, model] : ready) {
            if (model->triangles > ModelEdges::kMostTriangles)
                spdlog::info("View > Show: '{}' has {} triangles, its collider is shown as the box around them", path, model->triangles);
            mine_[path] = std::move(model);
        }
        return version_ += ready.empty() ? 0 : 1;
    }

private:
    struct File {
        std::string disk;
        std::filesystem::file_time_type time{};
        bool read = false;
    };
    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stop_) {
            news_ = false;
            std::vector<std::pair<std::string, File>> files(files_.begin(), files_.end());
            for (auto& [path, was] : files) {
                if (stop_) return;
                lock.unlock();
                // (the same name is another file in another project)
                File now;
                now.disk = resolve_asset_path(path);
                std::error_code none;
                now.time = std::filesystem::last_write_time(utf8_path(now.disk), none);
                now.read = true;
                std::unique_ptr<ModelEdges> model;
                if (!was.read || now.disk != was.disk || now.time != was.time) {
                    std::vector<glm::vec3> corners;
                    collider_triangles(path, corners);      // the log says why not
                    model = std::make_unique<ModelEdges>(model_edges(corners));
                }
                lock.lock();
                if (!model) continue;
                files_[path] = now;
                ready_.emplace_back(path, std::move(model));
            }
            wake_.wait_for(lock, std::chrono::seconds(2), [this] { return stop_ || news_; });
        }
    }

    std::unordered_map<std::string, std::unique_ptr<ModelEdges>> mine_;      // the main thread's
    uint64_t version_ = 0;
    std::mutex mutex_;                                                       // for all below
    std::condition_variable wake_;
    std::unordered_map<std::string, File> files_;
    std::vector<std::pair<std::string, std::unique_ptr<ModelEdges>>> ready_;
    bool stop_ = false, news_ = false;
    std::thread thread_;
};

bool same(const lines::List& a, const lines::List& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(DebugLine)) == 0);
}

/// Where the physics has an object's body, or the player's capsule.
ColliderLines::Body body_of(ScenePlaybackManager& play, const sc::Entity& e) {
    ColliderLines::Body b;
    auto* world = play.GetPhysicsWorld();
    if (!world) return b;
    constexpr uint32_t kNone = 0xFFFFFFFFu;
    if (&e == play.GetPlayerEntity()) {
        if (const uint32_t id = play.PlayerCharacter(); id != kNone) {
            b.there    = true;
            b.position = world->character_position(id);
            b.height   = world->character_height(id);
        }
    } else if (const uint32_t id = play.BodyForEntity(e.GetId()); id != kNone) {
        const auto state = world->get_state(id);
        b.there    = true;
        b.position = state.position;
        b.rotation = state.rotation;
    }
    return b;
}

/// What is looked at in this frame.
struct Look {
    EditorState& st;
    std::shared_ptr<sc::Scene> scene;
    EcsSceneBridge* bridge = nullptr;
    ScenePlaybackManager* play = nullptr;      // while it plays
    DebugShow show;
    glm::vec3 eye{0.0f};
    float aspect = 1.0f;                       // of the picture
    std::optional<uint32_t> only;
};

template <typename T, typename Fn>
void each_near(const Look& look, Fn&& fn) {
    for (const auto& e : look.scene->EntitiesWithAny<T>()) {
        if (!e || !e->IsActiveInHierarchy() || !e->GetTransform() || !belongs_to(*e, look.only)) continue;
        fn(std::as_const(*e), std::as_const(*e->GetTransform()));
    }
}
/// The gameplay components are in the ECS: `fn(component, its transform, the entity)`.
template <typename T, typename Fn>
void each_component(const Look& look, Fn&& fn) {
    if (!look.bridge) return;
    look.bridge->world().each<T, schizo::ecs::Transform>([&](schizo::ecs::Entity e, T& c, schizo::ecs::Transform& at) {
        if (look.only) {
            const auto object = look.bridge->object_of(static_cast<uint32_t>(e));
            if (!object || !belongs_to(*object, look.only)) return;
        }
        fn(c, at, e);
    });
}
bool near_enough(const Look& look, const glm::vec3& at, float reach) { return look.only || glm::distance(look.eye, at) - reach <= kFar; }

void add_lights(const Look& look, lines::List& to) {
    each_near<sc::LightComponent>(look, [&](const sc::Entity& e, const sc::Transform&) {
        const auto light = e.GetComponent<sc::LightComponent>();
        if (light && near_enough(look, light->GetPosition(), light->GetRange())) lines::light(to, *light);
    });
}

void add_senses(const Look& look, lines::List& to) {
    each_near<sc::NpcAgentComponent>(look, [&](const sc::Entity& e, const sc::Transform& at) {
        const auto* agent = e.GetNpcAgentComponent();
        if (!agent || !agent->enabled || !near_enough(look, at.GetWorldPosition(), agent->sight_range)) return;
        lines::Aware aware = lines::Aware::Calm;
        if (look.play) {
            if (look.bridge && EditorNpcAgents::dead(*look.bridge, e.GetTransform())) return;
            using Mode = EditorNpcAgents::Mode;
            const Mode mode = look.st.npc_agents.mode_of(e.GetId());
            aware = look.st.npc_agents.anim_of(e.GetId()).look_weight >= 1.0f ? lines::Aware::Sees
                  : EditorNpcAgents::fighting(mode) || mode == Mode::Search ? lines::Aware::Alert : lines::Aware::Calm;
        }
        lines::senses(to, *agent, at.GetWorldMatrix(), aware);
    });
    // The other kind of guard: Vision Cone, Awareness and Hearing (gameplay_stealth.h).
    each_component<schizo::ecs::VisionCone>(look, [&](const schizo::ecs::VisionCone& sees, const schizo::ecs::Transform& at, schizo::ecs::Entity e) {
        if (!near_enough(look, at.position, sees.range)) return;
        const auto* knows = look.bridge->world().try_get<schizo::ecs::Awareness>(e);
        const auto state = knows ? knows->state : schizo::ecs::Alertness::Unaware;
        lines::cone(to, at.position, schizo::ecs::entity_forward(at), sees.fov_deg * 0.5f, sees.range, 4,
                    state == schizo::ecs::Alertness::Alert ? lines::kSees : state == schizo::ecs::Alertness::Suspicious ? lines::kAlert : lines::kCalm);
    });
    each_component<schizo::ecs::Hearing>(look, [&](const schizo::ecs::Hearing& hears, const schizo::ecs::Transform& at, schizo::ecs::Entity) {
        if (near_enough(look, at.position, hears.radius)) lines::circle(to, at.position, {hears.radius, 0.0f, 0.0f}, {0.0f, 0.0f, hears.radius}, lines::kHears);
    });
}

/// What a shot can meet: more damage, more red.
void add_hit_parts(const Look& look, lines::List& to) {
    if (!look.bridge) return;
    for (const auto e : look.bridge->world().view<schizo::ecs::HitParts>()) {
        const auto& h = look.bridge->world().get<schizo::ecs::HitParts>(e);
        if (!h.ready() || !near_enough(look, h.middle, h.reach)) continue;
        if (look.only) {
            const auto object = look.bridge->object_of(static_cast<uint32_t>(e));
            if (!object || !belongs_to(*object, look.only)) continue;
        }
        for (size_t i = 0; i < h.placed.size(); ++i) {
            const auto& p = h.placed[i];
            schizo::physics::BodyDesc d;
            const glm::vec3 way = p.b - p.a;
            d.shape    = glm::length(way) > 1e-3f ? schizo::physics::ShapeType::Capsule : schizo::physics::ShapeType::Sphere;
            d.position = (p.a + p.b) * 0.5f;
            d.radius   = p.radius;
            d.height   = glm::length(way);
            if (d.height > 1e-3f) d.rotation = glm::quat(glm::vec3(0.0f, 1.0f, 0.0f), way / d.height);      // (from the one to the other)
            const float more = h.parts[i].damage;
            lines::body(to, d, more > 1.0f ? lines::kSees : more < 1.0f ? lines::kCalm : lines::kAlert);
        }
    }
}

void add_triggers(const Look& look, lines::List& to) {
    each_component<schizo::ecs::TriggerVolume>(look, [&](const schizo::ecs::TriggerVolume& volume, const schizo::ecs::Transform& at, schizo::ecs::Entity) {
        if (near_enough(look, at.position, volume.shape == 1 ? volume.radius : glm::length(volume.half_extents))) lines::trigger(to, volume, at.position);
    });
}

/// Joints: the point, its axis and how far it goes, and a line to what it hangs on.
void add_joints(const Look& look, lines::List& to) {
    if (!look.scene) return;
    each_component<schizo::ecs::ObjectJoint>(look, [&](const schizo::ecs::ObjectJoint& j, const schizo::ecs::Transform&, schizo::ecs::Entity e) {
        const auto own = look.bridge->object_of(static_cast<uint32_t>(e));
        if (!own || j.broken) return;
        const auto* t = own->GetTransform();
        const glm::quat turn = t->GetWorldRotation();
        const glm::vec3 at = t->GetWorldPosition() + turn * (t->GetWorldScale() * j.point);
        if (!near_enough(look, at, 2.0f)) return;
        const auto line = [&](const glm::vec3& a, const glm::vec3& b) { to.push_back({a, b, lines::kMoving}); };
        for (int k = 0; k < 3; ++k) { glm::vec3 d(0.0f); d[k] = 0.08f; line(at - d, at + d); }
        const auto other = joint_partner(j, *look.scene, *own);
        if (j.kind == schizo::ecs::ObjectJoint::Spring) {
            // A zigzag between its ends.
            const auto* o = other ? other->GetTransform() : nullptr;
            const glm::vec3 end = o ? o->GetWorldPosition() + o->GetWorldRotation() * (o->GetWorldScale() * j.other_point) : j.other_point;
            const glm::vec3 along = end - at;
            if (glm::length(along) < 1e-3f) return;
            const glm::vec3 side = glm::normalize(glm::cross(along, std::fabs(along.y) > 0.9f * glm::length(along) ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0))) * 0.1f;
            glm::vec3 from = at;
            for (int k = 1; k <= 12; ++k) {
                const glm::vec3 next = at + along * (static_cast<float>(k) / 12.0f) + (k == 12 ? glm::vec3(0.0f) : k % 2 ? side : -side);
                line(from, next);
                from = next;
            }
            return;
        }
        if (other) line(at, other->GetTransform()->GetWorldPosition());
        if (j.kind != schizo::ecs::ObjectJoint::Hinge && j.kind != schizo::ecs::ObjectJoint::Slider) return;
        const glm::vec3 axis = turn * (glm::length(j.axis) > 1e-5f ? glm::normalize(j.axis) : glm::vec3(0, 1, 0));
        if (j.kind == schizo::ecs::ObjectJoint::Slider) {
            const float now = look.play ? j.at : 0.0f;
            line(at + axis * ((j.limited ? j.least : -1.0f) - now), at + axis * ((j.limited ? j.most : 1.0f) - now));
            return;
        }
        line(at - axis * 0.5f, at + axis * 0.5f);
        // From the middle of the object, as far round as it may go.
        glm::vec3 arm = t->GetWorldPosition() - at;
        arm -= axis * glm::dot(arm, axis);
        if (glm::length(arm) < 0.05f) return;
        const float least = j.limited ? j.least : -180.0f, most = j.limited ? j.most : 180.0f, now = look.play ? j.at : 0.0f;
        glm::vec3 from = at;
        for (int k = 0; k <= 24; ++k) {
            const glm::vec3 next = at + glm::angleAxis(glm::radians(least + (most - least) * static_cast<float>(k) / 24.0f - now), axis) * arm;
            if (k > 0 || j.limited) line(from, next);
            from = next;
        }
        if (j.limited) line(from, at);
    });
}

/// Camera Areas: the box, and where the camera stands for a player in the middle of it.
void add_camera_areas(const Look& look, lines::List& to) {
    if (!look.scene) return;
    each_component<schizo::ecs::CameraArea>(look, [&](const schizo::ecs::CameraArea& area, const schizo::ecs::Transform&, schizo::ecs::Entity e) {
        const auto own = look.bridge->object_of(static_cast<uint32_t>(e));
        if (!own) return;
        const glm::vec3 at = own->GetTransform()->GetWorldPosition();
        if (!near_enough(look, at, glm::length(area.size) * 0.5f)) return;
        const glm::mat3 turned(own->GetTransform()->GetWorldRotation());
        lines::box(to, at, glm::mat3(turned[0] * area.size.x * 0.5f, turned[1] * area.size.y * 0.5f, turned[2] * area.size.z * 0.5f), lines::kTrigger);
        const auto there = camera_area_scene(area, *look.scene, own, at - glm::vec3(0.0f, area.size.y * 0.5f - 0.9f, 0.0f));
        const auto line = [&](const glm::vec3& a, const glm::vec3& b) { to.push_back({a, b, lines::kTrigger}); };
        for (size_t i = 0; there.rail.size() > 1 && i + 1 < there.rail.size() * 8 - 7; ++i)
            line(schizo::ecs::curve_point(there.rail, static_cast<float>(i) / 8.0f), schizo::ecs::curve_point(there.rail, static_cast<float>(i + 1) / 8.0f));
        const auto shot = schizo::ecs::camera_area_shot(area, there, [](const glm::vec3&, const glm::vec3&, float) { return -1.0f; });
        glm::vec3 corner[4];
        for (int k = 0; k < 4; ++k) corner[k] = shot.position + shot.rotation * glm::vec3(k == 0 || k == 3 ? -0.8f : 0.8f, k < 2 ? -0.45f : 0.45f, -1.2f);
        for (int k = 0; k < 4; ++k) { line(shot.position, corner[k]); line(corner[k], corner[(k + 1) % 4]); }
    });
}

void add_fog(const Look& look, lines::List& to) {
    bool some = false;
    each_near<sc::FogVolumeComponent>(look, [&](const sc::Entity& e, const sc::Transform& at) {
        const auto fog = e.GetComponent<sc::FogVolumeComponent>();
        if (!fog) return;
        some = true;
        const glm::mat4 world = at.GetWorldMatrix();
        const FogPlace place = fog_place(*fog, world);
        if (near_enough(look, place.centre, glm::length(place.half_size))) lines::fog_volume(to, *fog, world);
    });
    const auto& air = look.scene->GetAtmosphere();
    if (!air.fog && !some) return;
    lines::fog_end(to, look.eye, air.range, air.height_base);
    // The cells of the game's camera. From inside they would lie on the picture's edge: not in Play.
    if (look.play) return;
    const auto player = look.scene->GetEntityByName("Player");
    const auto camera = player ? ScenePlaybackManager::CameraOf(*player) : nullptr;
    if (!camera || !camera->GetTransform()) return;
    const glm::vec3 at = camera->GetTransform()->GetWorldPosition();
    const glm::quat turned = camera->GetTransform()->GetWorldRotation();
    const auto lens = std::as_const(*camera).GetComponent<sc::CameraComponent>();
    lines::froxels(to, glm::lookAt(at, at + turned * glm::vec3(0.0f, 0.0f, -1.0f), turned * glm::vec3(0.0f, 1.0f, 0.0f)),
                   lens ? lens->GetProjectionMatrix(look.aspect) : sc::CameraComponent().GetProjectionMatrix(look.aspect), air.range);
}

}  // namespace

struct DebugView::Parts {
    ColliderLines  colliders;
    ColliderModels models;
    lines::List    nav, others, other_was;
    uint64_t       nav_version = 0;
    glm::vec3      nav_eye{0.0f};
    lines::List    all;                    // the colliders', the navmesh's, the others'
    size_t         settled = 0;            // how many of them are not the others'
    uint64_t       version = 0;            // another one whenever `all` is
    size_t         said_left_out = 0;
    gws::renderer::gpu::VulkanDebugLines drawn;

    void gather(const Look& look);
    /// All the lines, so that none of them is there again when something else is switched on.
    void forget() {
        colliders.clear();
        nav.clear();
        others.clear();
        all.clear();
        nav_version = 0;
        settled = said_left_out = 0;
    }
};

void DebugView::Parts::gather(const Look& look) {
    bool changed = false;
    if (look.show.colliders || look.show.triggers) {
        ColliderLines::From from;
        from.eye      = look.eye;
        from.solid    = look.show.colliders;
        from.triggers = look.show.triggers;
        from.only     = look.only;
        from.models   = models.take();
        from.model    = [this](const std::string& path) { return models.get(path); };
        if (look.play) from.body = [play = look.play](const sc::Entity& e) { return body_of(*play, e); };
        changed = colliders.update(*look.scene, from);
        if (colliders.left_out() > 0 && said_left_out == 0)
            spdlog::info("View > Show: {} colliders are not shown, the nearest ones have {} lines", colliders.left_out(), colliders.all().size());
        said_left_out = colliders.left_out();
    } else if (!colliders.all().empty()) {
        colliders.clear();
        changed = true;
    }

    const uint64_t nav_now = look.show.navmesh ? look.st.scene_navmesh.version() : 0;
    if (nav_now != nav_version || (nav_now != 0 && glm::distance(nav_eye, look.eye) > kNavAgain)) {
        nav.clear();
        if (nav_now != 0) lines::navmesh(nav, look.st.scene_navmesh, look.eye, kNavRadius);
        nav_version = nav_now;
        nav_eye     = look.eye;
        changed     = true;
    }

    other_was.swap(others);
    others.clear();
    if (look.show.triggers) add_triggers(look, others);
    if (look.show.triggers) add_camera_areas(look, others);
    if (look.show.lights)   add_lights(look, others);
    if (look.show.senses)   add_senses(look, others);
    if (look.show.colliders) add_hit_parts(look, others);
    if (look.show.colliders) add_joints(look, others);
    if (look.show.fog)      add_fog(look, others);

    if (!changed && same(others, other_was)) return;
    if (changed) {
        all = colliders.all();
        all.insert(all.end(), nav.begin(), nav.end());
        settled = all.size();
    }
    all.resize(settled);
    all.insert(all.end(), others.begin(), others.end());
    ++version;
}

DebugView::DebugView() = default;
DebugView::~DebugView() = default;

DebugView& debug_view() {
    static DebugView one;
    return one;
}

void DebugView::begin(const std::string& kept, bool watched, bool game) {
    chosen_  = show_from_text(kept);
    watched_ = watched;
    game_    = game;
    if (const char* test = std::getenv("GWS_TEST_SHOW")) tested_ = show_from_text(test);
}

void DebugView::menu() {
    if (!ImGui::BeginMenu("Show")) return;
    const auto item = [](const char* name, bool& on, const char* tip) {
        ImGui::MenuItem(name, nullptr, &on);
        ImGui::SetItemTooltip("%s", tip);
    };
    ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);      // several of them at once
    item("Colliders", chosen_.colliders, "What is solid, within 150 m: green stays where it is, blue is moved by the physics.\n"
                                         "In Play they are where the physics has them, and grey is what has no body.\n"
                                         "The ground and solid plants are not drawn.");
    item("Triggers", chosen_.triggers, "Colliders that are triggers, and Trigger Volumes.");
    item("Lights", chosen_.lights, "How far a light reaches. A spot has two cones: full light in the inner one, none outside the outer one.");
    item("Navmesh", chosen_.navmesh, "Where agents can walk, within 60 m; its borders are brighter.\n"
                                     "There is one in Play, and after Bake Navmesh in the Tools menu.");
    item("Senses", chosen_.senses, "How far agents see, and how wide; the circles are how far they hear.\n"
                                   "In Play: green knows of nobody, yellow is looking, red sees its target.");
    item("Fog", chosen_.fog, "Fog volumes, where the scene's fog ends, and the cells it is worked out in for the player's camera.");
    ImGui::Separator();
    item("Only the selected object", chosen_.only_selected, "Of the objects, the selected one and what belongs to it, however far away.");
    ImGui::PopItemFlag();
    ImGui::EndMenu();
}

void DebugView::draw(EditorState& st, gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd,
                     const gws::renderer::gpu::VulkanPostProcessing& picture, const gws::renderer::gpu::VulkanGBuffer& scene,
                     const gws::renderer::gpu::CameraData& camera) {
    GWS_PROFILE_ZONE("debug_view");
    DebugShow show = watched_ ? chosen_ : DebugShow{};
    for (bool DebugShow::* on : {&DebugShow::colliders, &DebugShow::triggers, &DebugShow::lights, &DebugShow::navmesh,
                                 &DebugShow::senses, &DebugShow::fog, &DebugShow::only_selected})
        show.*on = show.*on || tested_.*on;
    const auto open = st.editor_scene ? st.editor_scene->GetScene() : nullptr;
    if (game_ || !show.any() || !open) {
        if (parts_) parts_->forget();
        return;
    }
    if (!parts_) parts_ = std::make_unique<Parts>();

    Look look{st, open};
    look.bridge = st.bridge_of(open);
    look.play   = st.scene_playback_manager && st.scene_playback_manager->IsPlaying() ? st.scene_playback_manager.get() : nullptr;
    look.show   = show;
    look.eye    = camera.position;
    look.aspect = static_cast<float>(picture.output_width()) / static_cast<float>(std::max(picture.output_height(), 1u));
    if (show.only_selected) look.only = st.selected_entity_id;
    parts_->gather(look);

    gws::renderer::gpu::VulkanDebugLines::Target target;
    target.picture = picture.get_output_image();
    target.format  = picture.output_format();
    target.width   = picture.output_width();
    target.height  = picture.output_height();
    target.depth   = scene.get_depth_view();
    target.linear  = ui_output_srgb();
    parts_->drawn.draw(&device, cmd, target, camera.proj * camera.view, parts_->all, parts_->version);
}

void DebugView::resized() {
    if (parts_) parts_->drawn.forget_target();
}

void DebugView::shutdown() {
    if (parts_) parts_->drawn.destroy();
    parts_.reset();
}

}  // namespace schizo::editor
