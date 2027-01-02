#include "water_surfaces.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include <spdlog/spdlog.h>

#include "dry_volume_component.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "profiler/live_switches.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "terrain_brushes.h"
#include "terrain_component.h"
#include "vulkan/vulkan_water_pass.h"
#include "water_component.h"
#include "water_shape.h"
#include "water_stamp.h"
#include "water_tools.h"

using gws::renderer::gpu::VulkanWaterPass;
using schizo::scene::DryVolumeComponent;
using schizo::scene::Scene;
using schizo::scene::TerrainComponent;
using schizo::scene::WaterComponent;

// The highest ground at a place, false where there is no terrain. Asked for a quarter of a million
// places at a time, on all cores: so it does not go through the scene for each of them.
static std::function<bool(float, float, float&)> ground_height(Scene& scene) {
    struct Ground { glm::vec3 at; float half; std::shared_ptr<const TerrainComponent> terrain; };
    std::vector<Ground> grounds;
    for (const auto& e : scene.EntitiesWithAny<TerrainComponent>())
        if (const auto ground = e && e->IsActiveInHierarchy() ? e->GetComponent<TerrainComponent>() : nullptr)
            grounds.push_back({e->GetTransform()->GetWorldPosition(), ground->GetSize() * 0.5f, ground});
    return [grounds = std::move(grounds)](float x, float z, float& height) {
        bool any = false;
        for (const Ground& g : grounds) {
            if (std::abs(x - g.at.x) > g.half || std::abs(z - g.at.z) > g.half) continue;
            const float here = g.at.y + g.terrain->SampleHeightLocal(x - g.at.x, z - g.at.z);
            height = any ? std::max(height, here) : here;
            any = true;
        }
        return any;
    };
}

// Dry volumes (W6.2): the pass takes the nearest few.
static void feed_dry_volumes(VulkanWaterPass& pass, Scene& scene, const glm::vec3& eye) {
    struct Dry { glm::mat4 to_unit; bool ellipsoid; float distance; };
    std::vector<Dry> dry;
    for (const auto& e : scene.EntitiesWithAny<DryVolumeComponent>()) {
        if (!e || !e->IsActiveInHierarchy()) continue;
        const auto volume = e->GetComponent<DryVolumeComponent>();
        const glm::mat4 m = e->GetTransform()->GetWorldMatrix();
        const bool ellipsoid = volume->GetShape() == DryVolumeComponent::Shape::Ellipsoid;
        dry.push_back({schizo::scene::water::make_dry_shape(m, volume->GetSize(), ellipsoid).to_unit, ellipsoid,
                       glm::length(glm::vec3(m[3]) - eye)});
    }
    std::sort(dry.begin(), dry.end(), [](const Dry& a, const Dry& b) { return a.distance < b.distance; });
    std::vector<glm::mat4> shapes;
    std::vector<bool> ellipsoids;
    for (const Dry& d : dry) { shapes.push_back(d.to_unit); ellipsoids.push_back(d.ellipsoid); }
    pass.set_dry_volumes(shapes, ellipsoids);
}

// Settle water's current (W4.6), baked into the terrains.
static void feed_settled_flow(VulkanWaterPass& pass, Scene& scene, uint64_t version) {
    std::vector<std::pair<glm::vec3, std::shared_ptr<TerrainComponent>>> grounds;
    for (const auto& e : scene.EntitiesWithAny<TerrainComponent>()) {
        const auto ground = e ? e->GetComponent<TerrainComponent>() : nullptr;
        if (ground && e->IsActiveInHierarchy() && ground->HasSettledFlow()) grounds.push_back({e->GetTransform()->GetWorldPosition(), ground});
    }
    if (grounds.empty()) { pass.set_settled_flow({}, 0); return; }
    pass.set_settled_flow([grounds](const glm::vec2& p, glm::vec2& flow) {
        for (const auto& [at, ground] : grounds)
            if (ground->SettledFlowAt(p.x - at.x, p.y - at.z, flow)) return true;
        return false;
    }, version);
}

// Every surface, in the scene's order. An object with both adds its own surface before the
// water of its terrain.
static void add_surfaces(VulkanWaterPass& pass, Scene& scene) {
    for (const auto& e : scene.EntitiesWithAny<WaterComponent, TerrainComponent>()) {
        if (!e || !e->IsActiveInHierarchy()) continue;
        const glm::vec3 at = e->GetTransform()->GetWorldPosition();
        if (const auto water = e->GetComponent<WaterComponent>()) {
            if (water->IsRiver()) {
                // One continuous ribbon along the river's path (world space).
                std::vector<glm::vec4> path;
                path.reserve(water->GetPath().size());
                for (const glm::vec4& q : water->GetPath()) path.push_back(glm::vec4(at.x + q.x, at.y + q.z, at.z + q.y, q.w));
                pass.add_river(path, water->GetDeepColor(), water->GetShallowColor(), water->GetWaveHeight(), water->GetWaveSpeed(),
                               water->GetWaveScale(), water->GetClarity(), water->GetReflectivity());
            } else if (water->HasMask()) {
                // A lake with a shape: water over its basin only.
                pass.add_lake(at, water->GetSize(), water->GetMaskNx(), water->GetMaskNz(), water->GetMask(), water->GetDeepColor(),
                              water->GetShallowColor(), water->GetWaveHeight(), water->GetWaveSpeed(), water->GetWaveScale(),
                              water->GetClarity(), water->GetReflectivity(), water->GetPriority());
            } else {
                pass.add_water(at, water->GetSize(), water->GetDeepColor(), water->GetShallowColor(), water->GetWaveHeight(),
                               water->GetWaveSpeed(), water->GetWaveScale(), water->GetClarity(), water->GetReflectivity(),
                               water->GetPriority());
            }
        }
        // A terrain's own water: one surface over its whole square.
        if (const auto ground = e->GetComponent<TerrainComponent>(); ground && ground->IsWaterEnabled())
            pass.add_water(at + glm::vec3(0.0f, ground->GetWaterLevel(), 0.0f), glm::vec2(ground->GetSize()), ground->GetWaterDeepColor(),
                           ground->GetWaterShallowColor(), ground->GetWaterWaveHeight(), ground->GetWaterWaveSpeed(),
                           ground->GetWaterWaveScale(), ground->GetWaterClarity(), ground->GetWaterReflectivity(), 0,
                           ground->IsWaterToHorizon());
    }
}

// A "Settle water" run (W4.6) that has ended: its result into the terrains.
static void take_settled_run(EditorState& st, const std::shared_ptr<Scene>& scene) {
    auto& job = st.settle_job;
    if (!job || !job->done) return;
    if (job->stop) {
        st.set_status("Settle water stopped; nothing changed");
    } else if (job->scene != scene.get()) {
        st.set_status("Settle water ran on the scene before: nothing changed");
    } else if (job->result.empty()) {
        st.set_status("Settle water: no water that moves");
    } else {
        const int n = BakeSettled(st, scene, job->result, job->by_itself ? nullptr : "Settle water");
        char msg[200];
        std::snprintf(msg, sizeof(msg), "Water settled: %zu places, up to %.1f m/s (%.1f s)",
                      job->result.cells, job->result.max_speed, job->ms / 1000.0);
        st.set_status(msg);
        std::vector<float> sp;
        for (const glm::vec2& v : job->result.flow)
            if (!std::isnan(v.x)) sp.push_back(glm::length(v));
        std::sort(sp.begin(), sp.end());
        auto pct = [&](float q) { return sp.empty() ? 0.0f : sp[static_cast<size_t>(q * (sp.size() - 1))]; };
        spdlog::info("[water] settle: {} steps, {} cells, scale {:.2f}, speed median {:.2f} / 95% {:.2f} / max {:.2f} m/s "
                     "(drawn: mean {:.2f}, max {:.2f}), {:.0f} ms, baked into {} terrain(s)",
                     job->result.steps, job->result.cells, job->result.scale, pct(0.5f), pct(0.95f),
                     job->result.max_speed, job->result.drawn_mean, job->result.drawn_max, job->ms, n);
    }
    job.reset();
}

// Once the water has been settled, a change to it or to the ground makes that current wrong. So it
// runs again when nothing has changed for two seconds. Opening a scene is no change.
static void settle_again(EditorState& st, Scene& scene) {
    if (st.scene_playback_manager && st.scene_playback_manager->IsPlaying()) return;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (st.water_field != st.settle_seen) {
        st.settle_seen = st.water_field;
        const auto grounds = scene.EntitiesWithAny<TerrainComponent>();
        const bool settled = std::any_of(grounds.begin(), grounds.end(), [](const auto& e) {
            const auto ground = e ? e->template GetComponent<TerrainComponent>() : nullptr;
            return ground && ground->HasSettledFlow();
        });
        if (!settled || !st.water_field) { st.settle_scene = nullptr; return; }
        uint64_t shape = 1469598103934665603ull;
        const auto mix = [&shape](const auto& values) {
            for (const auto& v : values) shape = (shape ^ static_cast<uint64_t>(static_cast<int64_t>(v * 100.0f))) * 1099511628211ull;
        };
        mix(st.water_field->depth);
        mix(st.water_field->river);
        if (st.settle_scene != &scene) { st.settle_scene = &scene; st.settle_shape = st.settle_done = shape; }
        if (shape != st.settle_shape) { st.settle_shape = shape; st.settle_since = now; }
    }
    if (!st.settle_keep || !st.settle_scene || st.settle_job || st.settle_shape == st.settle_done || now - st.settle_since < 2.0) return;
    st.settle_done = st.settle_shape;
    StartSettling(st, true);
}

void FeedWater(EditorState& st, VulkanWaterPass& pass, const glm::vec3& eye) {
    namespace ed = schizo::editor;
    const auto scene = st.editor_scene->GetScene();
    if (!scene) { pass.set_ground_height({}); pass.begin_surfaces(1); return; }
    // The ground under open water (0.9.27): the sea is water only where the land is below it.
    pass.set_ground_height(ground_height(*scene));
    const ed::WaterGround ground = ed::water_ground(*scene);   // the water field covers it (0.9.28)
    pass.set_ground_extent(ground.rect, ground.version);
    const int debug = ::gws::live::int_or(::gws::live::WaterDebug, 0);
    // The editor's depth view (W4.5) when the env does not pick one.
    pass.set_debug_view(debug ? debug : (st.terrain_tool == TerrainTool::Water && st.water_show_depth ? 11 : 0));
    feed_dry_volumes(pass, *scene, eye);
    st.water_field = pass.field();
    take_settled_run(st, scene);
    settle_again(st, *scene);
    // The surfaces only when something about them is new.
    const uint64_t settled = ed::settled_water_version(*scene);
    if (pass.begin_surfaces(ed::water_stamp(*scene, ground, settled))) {
        feed_settled_flow(pass, *scene, settled);
        add_surfaces(pass, *scene);
    }
}
