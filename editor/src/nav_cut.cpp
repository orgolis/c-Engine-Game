#include "nav_cut.h"

#include "npc_agent_component.h"
#include "profiler/profiler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace schizo::editor {

namespace {
constexpr float       kRound     = 0.25f;     // seconds for one look at everything
constexpr std::size_t kMostLooks = 1000;      // but no more than that many a tick
constexpr float       kSame      = 0.004f;    // metres: nearer than that a box has not moved
constexpr float       kGround    = 60.0f;     // metres: a box that wide and deep is the ground itself

bool same(const NavPiece& a, const NavPiece& b) {
    if (a.floor != b.floor) return false;
    // All eight corners: turned, moved and grown in one.
    for (int k = 0; k < 8; ++k) {
        const glm::vec3 at((k & 1) ? 1.0f : -1.0f, (k & 2) ? 1.0f : -1.0f, (k & 4) ? 1.0f : -1.0f);
        const glm::vec3 d = glm::vec3(a.place * glm::vec4(at * a.half, 1.0f)) - glm::vec3(b.place * glm::vec4(at * b.half, 1.0f));
        if (glm::dot(d, d) > kSame * kSame) return false;
    }
    return true;
}
glm::mat4 shifted(glm::mat4 m, const glm::vec3& by) {
    m[3] += glm::vec4(by, 0.0f);
    return m;
}
bool is_ground(const NavPiece& p) {
    return p.floor && glm::length(glm::vec3(p.place[0])) * p.half.x * 2.0f > kGround && glm::length(glm::vec3(p.place[2])) * p.half.z * 2.0f > kGround;
}
}  // namespace

struct NavCutter::Job {
    schizo::ai::NavMesh                         mesh;
    std::vector<std::pair<glm::mat4, glm::vec3>> boxes;      // without what the world was moved by
    schizo::ai::NavMesh::Change                 change;
    std::vector<glm::vec3>                      near_to;     // not empty: the first one; the nearest to these, when it is too much
    std::size_t                                 most = 0, tiles = 0;
    std::uint64_t                               ground = 0;
    double                                      ms = 0.0;
    std::atomic<bool>                           done{false};

    void run() {
        const auto from = std::chrono::steady_clock::now();
        const glm::vec3 moved = mesh.moved();
        std::vector<schizo::ai::NavBox> all;
        all.reserve(boxes.size());
        for (const auto& [place, half] : boxes) all.push_back(schizo::ai::NavBox::of(shifted(place, moved), half));
        if (most > 0 && mesh.tiles_for(change.where) > most) {
            const auto away = [&](const schizo::ai::NavMesh::Change::Span& s) {
                float best = std::numeric_limits<float>::max();
                const glm::vec3 middle = (s.lo + s.hi) * 0.5f;
                for (const glm::vec3& p : near_to) { const glm::vec3 d = p - middle; best = std::min(best, glm::dot(d, d)); }
                return best;
            };
            std::vector<std::pair<float, std::size_t>> order;
            order.reserve(change.where.size());
            for (std::size_t i = 0; i < change.where.size(); ++i) order.emplace_back(away(change.where[i]), i);
            std::sort(order.begin(), order.end());
            std::vector<schizo::ai::NavMesh::Change::Span> sorted;
            sorted.reserve(order.size());
            for (const auto& [d, i] : order) sorted.push_back(change.where[i]);
            std::size_t fits = 0, too_many = sorted.size();
            while (fits + 1 < too_many) {
                const std::size_t half = (fits + too_many) / 2;
                const std::vector<schizo::ai::NavMesh::Change::Span> some(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(half));
                (mesh.tiles_for(some) > most ? too_many : fits) = half;
            }
            sorted.resize(fits);
            change.where = std::move(sorted);
        }
        tiles = mesh.cut(all, change);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        done.store(true, std::memory_order_release);
    }
};

void NavCutter::reset() {
    scene_.reset();
    ground_ = 0;
    known_.clear();
    pending_ = {};
    job_.reset();          // (one that still runs keeps its own)
    next_ = 0;
    due_ = 0.0f;
    cuts_ = 0;
}

// What the bake has seen: everything as it stands now.
void NavCutter::begin(const schizo::scene::Scene& scene, const schizo::ai::NavMesh& nav) {
    GWS_PROFILE_ZONE("nav_cut.begin");
    reset();
    moved_ = nav.moved();
    ground_ = nav.ground();
    for (const auto& object : scene.GetEntities()) {
        NavPiece piece;
        if (!object || !nav_piece_of(*object, piece)) continue;
        piece.place = shifted(piece.place, -moved_);
        Known& k = known_[object->GetId()];
        k.now = k.as = piece;
        k.counts = true;
        k.round = round_;
        if (is_ground(piece)) continue;            // cut where something stands on it, not because it is there
        const auto box = schizo::ai::NavBox::of(shifted(piece.place, moved_), piece.half);
        pending_.where.push_back({box.lo, box.hi});
    }
}

void NavCutter::gone(std::uint32_t id, Known& k) {
    if (!k.counts) return;
    k.counts = false;
    const auto box = schizo::ai::NavBox::of(shifted(k.as.place, moved_), k.as.half);
    pending_.where.push_back({box.lo, box.hi});
    if (!k.as.floor) return;
    // Not built yet: then it is not even begun.
    const auto coming = std::find_if(pending_.come.begin(), pending_.come.end(), [&](const schizo::ai::NavFloor& f) { return f.id == id; });
    if (coming != pending_.come.end()) pending_.come.erase(coming);
    else pending_.gone.push_back(id);
}

void NavCutter::look(const schizo::scene::Entity& object) {
    const std::uint32_t id = object.GetId();
    NavPiece piece;
    const bool there = nav_piece_of(object, piece);
    const auto it = known_.find(id);
    if (!there) {
        if (it != known_.end()) { gone(id, it->second); known_.erase(it); }
        return;
    }
    piece.place = shifted(piece.place, -moved_);
    if (it == known_.end()) { Known& k = known_[id]; k.now = piece; k.round = round_; return; }
    Known& k = it->second;
    k.round = round_;
    if (k.counts) {
        if (!same(piece, k.as)) gone(id, k);
    } else if (same(piece, k.now)) {
        k.counts = true;
        k.as = piece;
        const auto box = schizo::ai::NavBox::of(shifted(piece.place, moved_), piece.half);
        pending_.where.push_back({box.lo, box.hi});
        if (piece.floor && schizo::ai::NavTerrain::stands_upright(piece.place)) pending_.come.push_back({shifted(piece.place, moved_), piece.half, id});
    }
    k.now = piece;
}

void NavCutter::start(const schizo::scene::Scene* first, const schizo::ai::NavMesh& nav) {
    auto job = std::make_shared<Job>();
    job->mesh = nav;
    job->ground = nav.ground();
    job->change = std::exchange(pending_, {});
    job->boxes.reserve(known_.size());
    for (const auto& [id, k] : known_) if (k.counts) job->boxes.emplace_back(k.as.place, k.as.half);
    if (first) {
        job->most = most_tiles;
        for (const auto& object : first->GetEntities())
            if (object)
                if (const auto* agent = std::as_const(*object).GetNpcAgentComponent(); agent && agent->enabled)
                    job->near_to.push_back(glm::vec3(object->GetTransform()->GetWorldMatrix()[3]));
    }
    job_ = job;
    if (at_once) { job->run(); return; }
    if (!running_) { runner_.start(1); running_ = true; }
    runner_.submit("Navmesh", [job](gws::tasks::TaskContext&) { job->run(); });
}

void NavCutter::update(const std::shared_ptr<schizo::scene::Scene>& scene, schizo::ai::NavMesh& nav, float dt) {
    if (!scene || nav.empty()) { if (!known_.empty() || job_) reset(); return; }
    const bool first = nav.ground() != ground_ || scene_.lock() != scene;
    if (first) { begin(*scene, nav); scene_ = scene; }
    if (nav.moved() != moved_) {
        // The world was moved: so is what is still to be done.
        const glm::vec3 d = nav.moved() - moved_;
        moved_ = nav.moved();
        for (auto& w : pending_.where) { w.lo += d; w.hi += d; }
        for (auto& f : pending_.come) f.place = shifted(f.place, d);
    }
    if (!first) {
        GWS_PROFILE_ZONE("nav_cut.look");
        const auto& all = scene->EntitiesWithAny<schizo::scene::ColliderComponent>();
        due_ = std::min(due_ + static_cast<float>(all.size()) * std::min(dt / kRound, 1.0f), static_cast<float>(std::min(kMostLooks, all.size())));
        for (; due_ >= 1.0f && !all.empty(); due_ -= 1.0f) {
            if (next_ >= all.size()) {
                // Once round. Who was not met is no longer there, or has no collider any more.
                for (auto it = known_.begin(); it != known_.end();) {
                    if (it->second.round == round_) { ++it; continue; }
                    const auto object = scene->GetEntityById(it->first);
                    NavPiece piece;
                    if (object && nav_piece_of(*object, piece)) { ++it; continue; }      // the list was another one meanwhile
                    gone(it->first, it->second);
                    it = known_.erase(it);
                }
                ++round_;
                next_ = 0;
            }
            look(*all[next_++]);
        }
        if (all.empty() && !known_.empty()) {
            for (auto& [id, k] : known_) gone(id, k);
            known_.clear();
        }
    }
    runner_.poll();                                  // (what is finished leaves its list)
    if (!job_ && !pending_.empty()) start(first ? scene.get() : nullptr, nav);
    if (job_ && job_->done.load(std::memory_order_acquire)) {
        const std::shared_ptr<Job> job = std::move(job_);
        job_.reset();
        if (job->ground == nav.ground()) {           // (else it was cut for another mesh)
            job->mesh.translate(nav.moved() - job->mesh.moved());
            nav = std::move(job->mesh);
            ground_ = nav.ground();
            ++cuts_;
            if (job->most > 0) spdlog::info("[nav] {} tiles cut round {} boxes in {:.0f} ms", job->tiles, job->boxes.size(), job->ms);
            else spdlog::debug("[nav] {} tiles cut in {:.1f} ms", job->tiles, job->ms);
        }
    }
}

}  // namespace schizo::editor
