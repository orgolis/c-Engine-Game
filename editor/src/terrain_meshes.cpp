#include "terrain_meshes.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

#include <spdlog/spdlog.h>

#include "all_cores.h"
#include "primitive_meshes.h"
#include "jobs/task_runner.h"
#include "profiler/live_switches.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "terrain_component.h"
#include "terrain_piece_mesh.h"

namespace schizo::editor {

namespace gpu = gws::renderer::gpu;
using schizo::scene::TerrainComponent;
using schizo::scene::TerrainPiece;
using schizo::scene::TerrainTree;

// Half a pixel is the same for the ground and for everything else.
static_assert(primitive_lod::switch_distance(1.0f) == TerrainTree::kAwayForMetre);

namespace {

// Frames after which no picture that needs a thing can still be in the making. Two are.
constexpr std::uint64_t kKeep = 8;
// Frames after which a terrain that is switched off gives its memory back.
constexpr std::uint64_t kForget = 600;

}  // namespace

// The ground may have changed since the last time.
void TerrainMeshes::look(Ground& g, TerrainComponent& terrain) {
    const bool other = g.size != terrain.GetSize() || g.height_scale != terrain.GetHeightScale();
    if (g.version == terrain.Version() && !other) return;
    {
        GWS_PROFILE_ZONE("terrain.look");
        int x0, z0, x1, z1;
        if (terrain.ConsumeDirtyRect(x0, z0, x1, z1) && g.version != 0 && !other) g.pieces.look(terrain, x0, z0, x1, z1, on_all_cores);
        else                                                                      g.pieces.look(terrain, on_all_cores);
    }
    g.version      = terrain.Version();
    g.size         = terrain.GetSize();
    g.height_scale = terrain.GetHeightScale();
}

void TerrainMeshes::take_gone(Pieces& pieces) {
    for (auto& mesh : pieces.gone()) if (mesh) gone_.push_back({std::move(mesh), {}, frame_});
    pieces.gone().clear();
}

void TerrainMeshes::frame(schizo::scene::Scene& scene, gpu::VulkanDevice& device, VkCommandBuffer cmd,
                          const glm::vec3& eye, const std::function<glm::mat4(const schizo::scene::Entity&)>& place) {
    ++frame_;
    while (!gone_.empty() && gone_.front().frame + kKeep < frame_) gone_.pop_front();
    counts_ = {};
    drawn_.clear();
    views_.clear();
    jobs_.clear();
    for (const auto& entity : scene.EntitiesWithAny<TerrainComponent>()) {
        const auto terrain = entity ? entity->GetComponent<TerrainComponent>() : nullptr;
        if (!terrain) continue;
        Ground& g = grounds_[entity->GetId()];
        g.there = frame_;
        if (g.of.lock() != terrain) {                    // another one with the same number
            g.pieces.clear();
            g.version = 0;
            g.of = terrain;
        }
        if (!entity->IsActiveInHierarchy()) continue;
        g.drawn = frame_;
        look(g, *terrain);
        g.eye = glm::vec3(glm::inverse(place(*entity)) * glm::vec4(eye, 1.0f));
        drawn_.push_back(&g);
        views_.push_back({&g.pieces.tree(), g.eye});
    }
    for (auto it = grounds_.begin(); it != grounds_.end();) {
        Ground& g = it->second;
        if (g.there != frame_ || (g.pieces.size() > 0 && g.drawn + kForget < frame_)) { g.pieces.clear(); g.meshes.clear(); }
        take_gone(g.pieces);
        if (g.there != frame_) it = grounds_.erase(it); else ++it;
    }
    loading_ = false;
    if (drawn_.empty()) return;

    {
        GWS_PROFILE_ZONE("terrain.choose");
        counts_.reach = gws::live::on(gws::live::TerrainFull) ? 1e9f : schizo::scene::shared_reach(views_, gpu::Mesh::lod_distance_scale(), most_, less_);
        const bool at_once = gws::live::on(gws::live::LoadAtOnce) || gws::live::on(gws::live::TerrainFull);      // the old way: all of it now
        for (Ground* g : drawn_) {
            if (at_once) g->arrival.at_once();
            const float share = at_once ? 1.0f : g->arrival.share(g->pieces.tree(), g->eye, counts_.reach, kFirst, g->pieces.shown().empty());
            g->pieces.want(g->eye, counts_.reach * share);
            g->pieces.missing(missing_);
            loading_ = loading_ || !g->arrival.done();
            if (missing_.empty()) continue;
            const auto terrain = g->of.lock();
            for (const Pieces::Missing& m : missing_) jobs_.push_back({g, terrain.get(), m, nullptr, false});
        }
    }
    if (!jobs_.empty()) make(device, cmd);

    for (Ground* g : drawn_) {
        const bool holes = g->pieces.tree().any_holes();
        if (g->pieces.take_over() || holes != g->holes) {
            g->meshes.clear();
            for (const TerrainPiece& p : g->pieces.shown())
                if (Mesh* m = g->pieces.at(p).get()) {
                    // One can only be under the ground when it has a hole. Then it has another side.
                    m->set_double_sided(holes);
                    g->meshes.push_back(m);
                }
            g->holes = holes;
        }
        if (!g->arrival.done()) {
            g->pieces.missing(missing_);
            if (missing_.empty()) g->arrival.go_on();
        }
        take_gone(g->pieces);
        counts_.drawn += g->meshes.size();
    }
    counts_.terrains = drawn_.size();
    loading_ = loading_ || counts_.missing > 0;
}

// The missing pieces: all that have to be there now, and the nearest of the others.
void TerrainMeshes::make(gpu::VulkanDevice& device, VkCommandBuffer cmd) {
    GWS_PROFILE_ZONE("terrain.make");
    const auto start = std::chrono::steady_clock::now();
    const auto rest  = std::partition(jobs_.begin(), jobs_.end(), [](const Job& j) { return j.what.now; });
    const auto left  = static_cast<std::size_t>(jobs_.end() - rest);
    const auto fit   = gws::live::on(gws::live::LoadAtOnce) || gws::tasks::TaskRunner::waits_for_all() ? kMany : std::clamp(static_cast<std::size_t>(kFrameMs / piece_ms_), kSome, kMany);
    const auto some  = std::min(left, std::clamp(left / 4, kSome, fit));
    if (some < left) {
        std::nth_element(rest, rest + static_cast<std::ptrdiff_t>(some), jobs_.end(), [](const Job& a, const Job& b) { return a.what.distance < b.what.distance; });
        jobs_.erase(rest + static_cast<std::ptrdiff_t>(some), jobs_.end());
    }
    counts_.missing = left - some;

    gpu::UploadBatch batch(&device);
    batch.reserve(jobs_.size() * (sizeof(gpu::GroundVertex) * 65 * 69 + sizeof(std::uint32_t) * 6 * 64 * 68));
    on_all_cores(jobs_.size(), [&](std::size_t i) {
        Job& j = jobs_[i];
        struct Point { glm::vec3 position, normal; };
        const auto shape = schizo::scene::terrain_piece_mesh<Point>(*j.terrain, j.ground->pieces.tree(), j.what.piece);
        if (shape.idx.empty()) { j.made = true; return; }          // nothing but a hole
        std::vector<gpu::GroundVertex> points(shape.verts.size());
        std::transform(shape.verts.begin(), shape.verts.end(), points.begin(), [](const Point& p) { return gpu::GroundVertex{p.position, gpu::pack_normal(p.normal)}; });
        gpu::Submesh all{};
        all.lods.push_back({0, static_cast<std::uint32_t>(shape.idx.size()), 0.0f});
        j.mesh = gpu::Mesh::create_ground(&device, points, shape.idx, {all}, j.terrain->GetSize(), &batch);
        j.made = j.mesh != nullptr;
    });
    gone_.push_back({nullptr, batch.record(cmd), frame_});

    std::size_t failed = 0;
    for (Job& j : jobs_) {
        if (j.made) j.ground->pieces.put(j.what.piece, std::move(j.mesh));
        else        ++failed;
    }
    counts_.made = jobs_.size() - failed;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (jobs_.size() >= kSome) piece_ms_ = std::max(0.01, piece_ms_ + 0.25 * (ms / static_cast<double>(jobs_.size()) - piece_ms_));
    if (failed > 0 && most_ > 64) {
        most_ = std::max<std::size_t>(64, most_ * 3 / 4);
        spdlog::warn("[terrain] The graphics card has no room for {} pieces of ground. From now on there are {} at most, so the ground gets coarser sooner", failed, most_);
    }
    spdlog::debug("[terrain] {} pieces made in {:.2f} ms, {} still missing, reach {:.2f}", counts_.made,
                  ms, counts_.missing, counts_.reach);
}

const std::vector<const TerrainMeshes::Mesh*>& TerrainMeshes::of(std::uint32_t terrain) const {
    static const std::vector<const Mesh*> none;
    const auto it = grounds_.find(terrain);
    return it != grounds_.end() ? it->second.meshes : none;
}

void TerrainMeshes::clear() {
    grounds_.clear();
    gone_.clear();
}

}  // namespace schizo::editor
