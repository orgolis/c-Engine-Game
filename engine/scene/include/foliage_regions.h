#pragma once

// ============================================================================
// The plants around a place, square by square, without waiting for them.
//
// FoliageComponent::Scatter places every plant of a map at once. This keeps only the regions of
// each layer that are near enough to be drawn, and says what is to be done next as pieces of work
// (Job) that any thread can do: the nearest regions first. A plant stands where Scatter puts it,
// to the last bit.
//
// A job never looks at the terrain itself, which the main thread may be changing: it has a copy of
// the ground it needs (FoliageGround), some kilobytes, and the layer as it was. When the ground,
// the paint, a mask or the layer has changed there since, its result is thrown away. A brush is
// not left to a job: what stands under it is placed anew in the same frame.
//
// How many plants a layer loses where more than kFoliageMost would grow depends on all of the map.
// Until all of them are counted, in the background too, the share is a guess from 256 cells; then
// the regions are placed again with the right one, one by one, if it is another. So in the end the
// plants are those of Scatter. FoliageComponent keeps that share for everybody who asks.
//
//   main thread, once a frame:  regions.look(...); regions.want(...);
//                               while (there is a free worker) if (auto job = regions.next(tc)) ...
//   worker:                     job->run(stopped);
//   main thread:                regions.put(*job);
//
// No threads in here. Checked by tools/terrainbrush_check.
// ============================================================================

#include "foliage.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

namespace schizo::scene {

/// A copy of a rectangle of the ground, for work beside the main thread. It answers what a
/// TerrainComponent answers, for places in there.
class FoliageGround {
public:
    /// `x0` .. `z1`: local places. `paint`: the paint too.
    FoliageGround(const TerrainComponent& tc, float x0, float z0, float x1, float z1, bool paint)
        : size_(tc.GetSize()), scale_(tc.GetHeightScale()), res_(tc.GetResolution()), dots_(tc.SplatResolution()) {
        // Heights are asked up to a cell around a plant (its slope), and the point after that.
        const auto from = [&](float at, int n, int more) { return std::clamp(static_cast<int>(std::floor((at + size_ * 0.5f) / size_ * static_cast<float>(n))) - more, 0, n); };
        const auto to   = [&](float at, int n, int more) { return std::clamp(static_cast<int>(std::ceil((at + size_ * 0.5f) / size_ * static_cast<float>(n))) + more, 0, n); };
        const auto rect = [&](Part& p, int n, int more, int last) {
            p.x0 = std::min(from(x0, n, more), last);
            p.z0 = std::min(from(z0, n, more), last);
            p.w = std::min(to(x1, n, more), last) - p.x0 + 1;
            p.h = std::min(to(z1, n, more), last) - p.z0 + 1;
        };
        const auto copy = [](auto& out, const auto& all, const Part& p, size_t across, size_t each) {
            out.resize(static_cast<size_t>(p.w) * p.h * each);
            for (int z = 0; z < p.h; ++z)
                std::copy_n(all.begin() + static_cast<std::ptrdiff_t>((static_cast<size_t>(p.z0 + z) * across + p.x0) * each), static_cast<size_t>(p.w) * each,
                            out.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(z) * p.w * each));
        };
        rect(points_, res_, 3, res_);
        rect(cells_, res_, 1, res_ - 1);
        copy(heights_, tc.Heights(), points_, static_cast<size_t>(tc.VertsPerSide()), 1);
        copy(holes_, tc.Holes(), cells_, static_cast<size_t>(res_), 1);
        if (!paint) return;
        rect(dots_there_, dots_, 1, dots_ - 1);
        copy(paint_, tc.Splat(), dots_there_, static_cast<size_t>(dots_), kSplatChannels);
    }

    float GetSize() const { return size_; }
    int   GetResolution() const { return res_; }
    int   SplatResolution() const { return dots_; }
    float CellSize() const { return size_ / static_cast<float>(res_); }
    float SampleHeightLocal(float lx, float lz) const {
        return TerrainComponent::SampleHeights(lx, lz, size_, res_, scale_, [this](int ix, int iz) {
            return heights_[points_.at(std::clamp(ix, 0, res_), std::clamp(iz, 0, res_))];
        });
    }
    bool    HasHole(int cx, int cz) const { return holes_[cells_.at(cx, cz)] != 0; }
    size_t  bytes() const { return heights_.size() * sizeof(float) + holes_.size() + paint_.size(); }
    uint8_t Paint(int x, int z, int layer) const { return paint_[dots_there_.at(x, z) * kSplatChannels + static_cast<size_t>(layer)]; }

private:
    struct Part {
        int x0 = 0, z0 = 0, w = 0, h = 0;
        size_t at(int x, int z) const {
            return static_cast<size_t>(std::clamp(z - z0, 0, h - 1)) * static_cast<size_t>(w) + static_cast<size_t>(std::clamp(x - x0, 0, w - 1));
        }
    };
    float size_, scale_;
    int   res_, dots_;
    Part  points_, cells_, dots_there_;
    std::vector<float>   heights_;
    std::vector<uint8_t> holes_, paint_;
};
inline uint8_t foliage_paint_at(const FoliageGround& g, int x, int z, int layer) { return g.Paint(x, z, layer); }

namespace foliage_detail {
inline void run_each(const FoliageEach& each, std::size_t n, const std::function<void(std::size_t)>& one) {
    if (each && n > 1) each(n, one);
    else for (std::size_t i = 0; i < n; ++i) one(i);
}
}  // namespace foliage_detail

class FoliageRegions : public std::enable_shared_from_this<FoliageRegions> {
public:
    /// One piece of work. run() on any thread, all else on the main thread.
    class Job {
    public:
        void run(const std::function<bool()>& stopped = {}) {
            const auto stop = [&] { return stopped && stopped(); };
            if (what_ == What::Place) {
                const foliage_detail::Growth<FoliageGround> g = growth(*grounds_[0], *of_[0].from);
                plants_.top = g.top;
                plants_.reach = g.top * 0.5f;
                plants_.kept = kept_;
                plants_.cells.assign(static_cast<size_t>(cells_) * cells_, FoliageCell{glm::vec3(1e30f), glm::vec3(-1e30f), {}});
                for (int z = z0_; z < std::min(z0_ + cells_, g.side); ++z) {
                    if (stop()) return;
                    for (int x = x0_; x < std::min(x0_ + cells_, g.side); ++x) {
                        FoliageCell& c = plants_.cells[static_cast<size_t>(z - z0_) * cells_ + (x - x0_)];
                        g.fill(c, x, z);
                        c.items.shrink_to_fit();
                        plants_.count += c.items.size();
                    }
                }
                plants_.arrange(cells_);
            } else if (what_ == What::Guess) {
                const foliage_detail::Growth<FoliageGround> all = growth(*grounds_[0], *of_[0].from);
                for (size_t i = 0; i < grounds_.size(); ++i) {
                    if (stop()) return;
                    count(growth(*grounds_[i], *of_[0].from), places_[i].first, places_[i].second, of_[0].n);
                }
                guess_ = static_cast<double>(of_[0].n) * all.side * all.side / static_cast<double>(grounds_.size());
            } else {
                for (Of& o : of_) {
                    const foliage_detail::Growth<FoliageGround> g = growth(*grounds_[0], *o.from);
                    for (int z = z0_; z < std::min(z0_ + cells_, g.side); ++z) {
                        if (stop()) return;
                        for (int x = x0_; x < std::min(x0_ + cells_, g.side); ++x) count(g, x, z, o.n);
                    }
                }
            }
            done_ = true;
        }

    private:
        friend class FoliageRegions;
        enum class What { Place, Guess, Count };
        struct Of { size_t layer; std::shared_ptr<const FoliageLayer> from; size_t n = 0; };
        foliage_detail::Growth<FoliageGround> growth(const FoliageGround& ground, const FoliageLayer& l) const {
            foliage_detail::Growth<FoliageGround> g(ground, l);
            g.kept = kept_;
            return g;
        }
        template <class G> static void count(const G& g, int x, int z, size_t& n) {
            g.grow(x, z, [&n](uint32_t, uint32_t, float, float, float) { ++n; });
        }
        What     what_ = What::Place;
        uint64_t id_ = 0;
        std::vector<Of> of_;
        std::vector<std::shared_ptr<const FoliageGround>> grounds_;
        std::vector<std::pair<int, int>> places_;     // Guess: the cell in each of them
        int      x0_ = 0, z0_ = 0, cells_ = 0;        // the first cell, and how many a side
        uint32_t at_ = 0;                             // the region, or the tile
        float    kept_ = 1.0f;
        double   guess_ = 0.0;
        FoliageScatter plants_;
        bool     done_ = false;
    };

    /// What the plants are made of, as it is now. What stood under a change (a brush) and is there is
    /// placed anew here, on this thread and by `each`; where all has changed, what is there stays
    /// until its successor comes.
    void look(FoliageComponent& fc, const TerrainComponent& tc, const FoliageEach& each = {}) {
        const FoliageComponent::Made now = fc.made_of(tc);
        fc.kept_.resize(fc.layers_.size(), -1.0f);
        if (!(now == made_) || layers_.size() != fc.layers_.size()) {
            const FoliageComponent::Since since(tc, made_, now);
            const bool other = now.of != made_.of || now.res != made_.res || now.size != made_.size;
            if (layers_.size() != fc.layers_.size()) match(fc);
            for (size_t i = 0; i < layers_.size(); ++i) {
                const FoliageLayer& l = fc.layers_[i];
                Layer& a = layers_[i];
                if (l.density <= 0.0f || tc.GetSize() <= 0.0f) { a = Layer{}; continue; }
                a.draw = l.draw_distance;
                a.top = l.size * std::max(l.min_scale, l.max_scale);
                glm::vec4 where;
                if (!a.from || !since.only_at(tc, *a.from, l, where)) {
                    if (other || !a.from || l.kind != a.from->kind) {      // (grass must not stand there as trees for a moment)
                        a = Layer{};
                        a.draw = l.draw_distance;
                        a.top = l.size * std::max(l.min_scale, l.max_scale);
                        a.cells = region_cells(l);
                    }
                    a.from = std::make_shared<const FoliageLayer>(l);
                    a.side = std::max(1, static_cast<int>(std::ceil(tc.GetSize() / kFoliageCell)));
                    a.across = (a.side + a.cells - 1) / a.cells;
                    for (auto& [at, region] : a.there) { region.right = false; region.job = 0; }
                    a.many = most(tc, l) > static_cast<double>(kFoliageMost);
                    a.fresh = a.many;
                    a.known = !a.many;
                    a.kept = 1.0f;
                    a.guess = 0;
                    fc.kept_[i] = a.many ? -1.0f : 1.0f;
                    count_again(a);
                } else if (where.x <= where.z) {
                    if (!(l.mask == a.from->mask)) a.from = std::make_shared<const FoliageLayer>(l);
                    a.many = a.many || most(tc, l) > static_cast<double>(kFoliageMost);
                    touch(a, tc, where, each);
                }
            }
            made_ = now;
            next_tile_ = 0;
            dirty_ = true;
        }
        for (size_t i = 0; i < layers_.size(); ++i)      // Scatter() has counted them in the meantime
            if (Layer& a = layers_[i]; a.fresh && fc.kept_[i] >= 0.0f) { a.fresh = false; share(a, fc.kept_[i]); }
    }

    /// The regions there should be for an eye at this local place that looks along `ahead`: as far as each
    /// layer is drawn, times `scale`, and a little further. Those far behind that go.
    void want(const glm::vec3& eye, const glm::vec3& ahead, float scale) {
        const glm::vec2 at(eye.x, eye.z);
        glm::vec2 way(ahead.x, ahead.z);
        way = glm::dot(way, way) > 1e-6f ? glm::normalize(way) : glm::vec2(0.0f);
        if (!dirty_ && scale == scale_ && glm::distance(at, eye_) < 4.0f) return;
        dirty_ = false;
        eye_ = at;
        scale_ = scale;
        todo_.clear();
        near_ = 0;
        waiting_ = 0;
        const float half = made_.size * 0.5f;
        for (size_t i = 0; i < layers_.size(); ++i) {
            Layer& a = layers_[i];
            if (!a.from) continue;
            const float step = static_cast<float>(a.cells) * kFoliageCell;
            const float need = a.draw * scale + a.top * 0.5f;      // (a cell's box reaches that far beyond it)
            const float soon = need + std::max(kFoliageCell, need * 0.1f), gone = soon * 1.25f + step;
            const auto away = [&](int x, int z, glm::vec2* to = nullptr) {
                const glm::vec2 lo(static_cast<float>(x) * step - half, static_cast<float>(z) * step - half);
                const glm::vec2 d = glm::clamp(at, lo, lo + glm::vec2(step)) - at;
                if (to) *to = lo + glm::vec2(step * 0.5f) - at;
                return glm::length(d);
            };
            for (auto it = a.there.begin(); it != a.there.end();)
                if (away(static_cast<int>(it->first) % a.across, static_cast<int>(it->first) / a.across) > gone) it = a.there.erase(it); else ++it;
            const auto first = [&](float v) { return std::clamp(static_cast<int>(std::floor((v - soon + half) / step)), 0, a.across - 1); };
            const auto last  = [&](float v) { return std::clamp(static_cast<int>(std::floor((v + soon + half) / step)), 0, a.across - 1); };
            for (int z = first(at.y); z <= last(at.y); ++z)
                for (int x = first(at.x); x <= last(at.x); ++x) {
                    glm::vec2   to;
                    const float d = away(x, z, &to);
                    if (d > soon) continue;
                    const uint32_t key = static_cast<uint32_t>(z * a.across + x);
                    const auto there = a.there.find(key);
                    if (there != a.there.end() && there->second.right) continue;
                    if (d <= need) ++near_;
                    if (there != a.there.end() && there->second.job) { ++waiting_; continue; }
                    todo_.push_back({glm::dot(to, way) < 0.0f ? d * 1.5f : d, static_cast<uint32_t>(i), key});
                }
        }
        // The nearest last: they are taken from the end.
        std::sort(todo_.begin(), todo_.end(), [](const Todo& x, const Todo& y) { return std::tie(y.away, y.layer, y.at) < std::tie(x.away, x.layer, x.at); });
    }

    /// The next piece of work, with what it needs of the ground. None: nothing to do now.
    std::shared_ptr<Job> next(const TerrainComponent& tc) {
        for (size_t i = 0; i < layers_.size(); ++i)
            if (Layer& a = layers_[i]; a.from && !a.known && !a.guess) return guess(tc, i);
        for (size_t n = todo_.size(); n-- > 0;) {
            const Todo t = todo_[n];
            Layer& a = layers_[t.layer];
            if (!a.known) continue;                  // (few layers, and not for long)
            todo_.erase(todo_.begin() + static_cast<std::ptrdiff_t>(n));
            auto job = begin(Job::What::Place, t.at, static_cast<int>(t.at) % a.across * a.cells, static_cast<int>(t.at) / a.across * a.cells, a.cells);
            job->of_.push_back({t.layer, a.from});
            job->kept_ = a.kept;
            job->grounds_.push_back(cut(tc, job->x0_, job->z0_, a.cells, a.on_paint()));
            a.there[t.at].job = job->id_;
            ++waiting_;
            return job;
        }
        return count(tc);
    }

    /// A job is done, or could not be (then its place stays bare, rather than being tried for ever).
    void put(FoliageComponent& fc, Job& job) {
        for (Job::Of& o : job.of_) {
            if (o.layer >= layers_.size()) continue;
            Layer& a = layers_[o.layer];
            switch (job.what_) {
                case Job::What::Place: {
                    const auto it = a.there.find(job.at_);
                    if (it == a.there.end() || it->second.job != job.id_) break;      // nobody wants it any more
                    it->second.plants = job.done_ ? std::move(job.plants_) : FoliageScatter{};
                    it->second.version = next_foliage_change();
                    it->second.right = true;
                    it->second.job = 0;
                    break;
                }
                case Job::What::Guess:
                    if (a.guess != job.id_ || a.known) break;
                    share(a, job.guess_ > static_cast<double>(kFoliageMost) ? static_cast<float>(static_cast<double>(kFoliageMost) / job.guess_) : 1.0f);
                    break;
                case Job::What::Count: {
                    if (job.at_ >= a.tiles.size() || a.tiles[job.at_].job != job.id_) break;
                    a.tiles[job.at_] = {static_cast<uint32_t>(o.n), 0, true};
                    if (--a.open == 0) counted(fc, o.layer);
                    break;
                }
            }
        }
        dirty_ = true;
    }

    /// The jobs that are out will never come back: their threads have been stopped.
    void drop_jobs() {
        for (Layer& a : layers_) {
            for (auto& [at, region] : a.there) region.job = 0;
            for (Tile& t : a.tiles) t.job = 0;
            if (!a.known) a.guess = 0;
        }
        next_tile_ = 0;
        dirty_ = true;
    }

    /// Calls `visit(plants, version)` for each region of a layer that is there, always in the same order.
    /// The version is another one whenever anything in it is.
    template <class Visit>
    void each(size_t layer, Visit&& visit) const {
        if (layer >= layers_.size()) return;
        for (const auto& [at, region] : layers_[layer].there)
            if (region.version && region.plants.count) visit(region.plants, region.version);
    }

    /// Something that is drawn from here is not there yet, or not as it should be. (After want().)
    bool missing_near() const { return near_ > 0; }
    /// The same for all there is to do, also the counting.
    bool missing() const {
        if (near_ > 0 || waiting_ > 0 || !todo_.empty()) return true;
        return std::any_of(layers_.begin(), layers_.end(), [](const Layer& a) { return a.from && (!a.known || (a.many && a.open > 0)); });
    }

    /// How many plants a layer has on the whole terrain. They are counted from the first time that is asked.
    struct Number { size_t plants = 0; float kept = 1.0f; bool counted = false; };
    Number number(size_t layer) {
        Number n;
        if (layer >= layers_.size()) return n;
        Layer& a = layers_[layer];
        if (!a.from) { n.counted = true; return n; }
        if (!a.asked) { a.asked = true; count_again(a); next_tile_ = 0; }
        size_t all = 0;
        for (const Tile& t : a.tiles) all += t.n;
        n.kept = a.kept;
        n.counted = a.open == 0;
        n.plants = static_cast<size_t>(static_cast<double>(all) * a.kept + 0.5);
        return n;
    }

    /// The share of a layer's plants that is left (FoliageScatter::kept), now: what is not counted yet is
    /// counted here, by `each`. After look().
    float share_now(FoliageComponent& fc, const TerrainComponent& tc, size_t layer, const FoliageEach& each = {}) {
        if (layer >= layers_.size() || !layers_[layer].from) return 1.0f;
        Layer& a = layers_[layer];
        if (!a.many || a.open == 0) return a.kept;
        const foliage_detail::Growth<TerrainComponent> g(tc, *a.from);
        std::vector<uint32_t> open;
        for (uint32_t t = 0; t < a.tiles.size(); ++t) if (!a.tiles[t].right) open.push_back(t);
        const int across = tiles_across(a.side);
        foliage_detail::run_each(each, open.size(), [&](std::size_t n) {
            const int x0 = static_cast<int>(open[n]) % across * kTile, z0 = static_cast<int>(open[n]) / across * kTile;
            size_t grown = 0;
            for (int z = z0; z < std::min(z0 + kTile, a.side); ++z)
                for (int x = x0; x < std::min(x0 + kTile, a.side); ++x) Job::count(g, x, z, grown);
            a.tiles[open[n]] = {static_cast<uint32_t>(grown), 0, true};
        });
        a.open = 0;
        counted(fc, layer);
        dirty_ = true;
        return a.kept;
    }

    /// How many regions there are, for the checks and the statistics.
    size_t size() const {
        size_t n = 0;
        for (const Layer& a : layers_) n += a.there.size();
        return n;
    }

private:
    static constexpr int kTile = 16;               // cells a side of what is counted in one go
    static constexpr int kGuess = 16;              // cells a side that a guess looks at
    static constexpr size_t kAtATime = 8;          // layers that one job counts
    static constexpr size_t kNow = 2048;           // cells of a layer placed anew in the frame of a change; more go to jobs
    static constexpr size_t kCuts = 16u << 20;     // bytes of ground that are kept for the next layer's job

    struct Region {
        FoliageScatter plants;       // its cells, from the lowest x and z on
        uint64_t version = 0;        // 0: there has never been anything
        uint64_t job = 0;            // that is making it; 0: none, or one whose result is of no use any more
        bool     right = false;      // as all is now
    };
    struct Tile { uint32_t n = 0; uint64_t job = 0; bool right = false; };
    struct Layer {
        std::shared_ptr<const FoliageLayer> from;      // none: nothing grows
        float draw = 0.0f, top = 0.0f;
        int   cells = 4, side = 1, across = 1;         // cells a side of a region; cells, and regions, along the terrain
        std::map<uint32_t, Region> there;              // (they stay where they are in memory: the card knows them by that)
        // The share that is left (FoliageScatter::kept).
        float    kept = 1.0f;
        bool     many = false;       // more could grow than there may be
        bool     known = false;      // `kept` is right or a good guess
        bool     fresh = false;      // ... a guess at best: all of them have never been counted since the layer changed
        bool     asked = false;      // somebody wants the number
        uint64_t guess = 0;          // the job
        std::vector<Tile> tiles;     // how many would grow without a limit
        size_t   open = 0;           // tiles that are not right
        bool on_paint() const { return from->on_texture_layer >= 0 && from->on_texture_layer < kTerrainLayers; }
    };
    struct Todo { float away; uint32_t layer, at; };

    /// A region is a quarter of the draw distance wide, or about that: some tens of them are in reach.
    static int region_cells(const FoliageLayer& l) {
        int n = 4;
        while (n < 16 && static_cast<float>(n) * kFoliageCell * 4.0f < l.draw_distance) n *= 2;
        return n;
    }
    static int tiles_across(int side) { return (side + kTile - 1) / kTile; }

    /// So many can grow at most, by the mask and the density alone.
    static double most(const TerrainComponent& tc, const FoliageLayer& l) {
        const foliage_detail::Growth<TerrainComponent> g(tc, l);
        const double all = static_cast<double>(g.steps) * g.steps;
        if (l.mask.empty() || all <= static_cast<double>(kFoliageMost)) return all;
        const double texel = std::ceil(static_cast<double>(tc.GetSize()) / l.mask_res() / g.spacing) + 2.0;      // squares that reach into one, along a side
        const auto   some = static_cast<double>(l.mask.size() - static_cast<size_t>(std::count(l.mask.begin(), l.mask.end(), uint8_t{0})));
        return std::min(all, some * texel * texel);
    }

    /// A layer has been added or taken away: each of the others keeps what it has, at its new place.
    void match(FoliageComponent& fc) {
        drop_jobs();                               // (they know their layer by its place)
        std::vector<Layer> now(fc.layers_.size());
        for (size_t i = 0; i < now.size(); ++i) {
            const FoliageLayer& l = fc.layers_[i];
            for (Layer& was : layers_)
                if (was.from && was.from->kind == l.kind && l.grows_like(*was.from) && l.mask == was.from->mask) {
                    now[i] = std::move(was);
                    was = Layer{};
                    break;
                }
            fc.kept_[i] = now[i].from && !now[i].fresh ? now[i].kept : -1.0f;
        }
        layers_.swap(now);
    }

    void count_again(Layer& a) {
        a.tiles.clear();
        if (a.many || a.asked) a.tiles.resize(static_cast<size_t>(tiles_across(a.side)) * tiles_across(a.side));
        a.open = a.tiles.size();
    }

    /// The plants of a layer are to be thinned out like this from now on.
    void share(Layer& a, float kept) {
        if (!a.known || kept != a.kept)
            for (auto& [at, region] : a.there) { region.right = false; region.job = 0; }
        a.kept = kept;
        a.known = true;
        dirty_ = true;
    }

    /// All tiles of a layer are right.
    void counted(FoliageComponent& fc, size_t layer) {
        Layer& a = layers_[layer];
        if (!a.many) return;
        double all = 0.0;
        for (const Tile& t : a.tiles) all += t.n;
        constexpr double kMost = static_cast<double>(kFoliageMost);
        // After a change the share stays until it is off by an eighth: else a brush would move all plants.
        const bool off = all * a.kept > kMost * 1.125 || (a.kept < 1.0f && all * a.kept < kMost * 0.875);
        if (a.fresh || off) share(a, all > kMost ? static_cast<float>(kMost / all) : 1.0f);
        a.fresh = false;
        fc.kept_[layer] = a.kept;
    }

    /// The ground, the paint or the mask is another one in this rectangle.
    void touch(Layer& a, const TerrainComponent& tc, const glm::vec4& where, const FoliageEach& each) {
        foliage_detail::Growth<TerrainComponent> g(tc, *a.from);
        g.kept = a.kept;
        const int x0 = g.cell_of(where.x), z0 = g.cell_of(where.y), x1 = g.cell_of(where.z), z1 = g.cell_of(where.w);
        struct Cell { Region* of; FoliageCell* cell; int x, z; };
        std::vector<Cell>    cells;
        std::vector<Region*> hit;
        for (auto& [at, region] : a.there) {
            const int rx = static_cast<int>(at) % a.across * a.cells, rz = static_cast<int>(at) / a.across * a.cells;
            if (rx > x1 || rx + a.cells <= x0 || rz > z1 || rz + a.cells <= z0) continue;
            region.job = 0;
            if (!region.right) continue;
            if (region.plants.cells.empty() || cells.size() > kNow) { region.right = false; continue; }
            hit.push_back(&region);
            for (int z = std::max(z0, rz); z <= std::min({z1, rz + a.cells - 1, a.side - 1}); ++z)
                for (int x = std::max(x0, rx); x <= std::min({x1, rx + a.cells - 1, a.side - 1}); ++x)
                    cells.push_back({&region, &region.plants.cells[static_cast<size_t>(z - rz) * a.cells + (x - rx)], x, z});
        }
        foliage_detail::run_each(each, cells.size(), [&](std::size_t i) { g.fill(*cells[i].cell, cells[i].x, cells[i].z); });
        for (Region* region : hit) {
            region->plants.count = 0;
            for (const FoliageCell& c : region->plants.cells) region->plants.count += c.items.size();
            region->plants.arrange(a.cells);
            region->version = next_foliage_change();
        }
        if (a.tiles.empty()) { count_again(a); return; }
        const int across = tiles_across(a.side);
        for (int z = z0 / kTile; z <= z1 / kTile; ++z)
            for (int x = x0 / kTile; x <= x1 / kTile; ++x) {
                Tile& t = a.tiles[static_cast<size_t>(z) * across + x];
                if (t.right) ++a.open;
                t.right = false;
                t.job = 0;
            }
    }

    std::shared_ptr<Job> begin(typename Job::What what, uint32_t at, int x0, int z0, int cells) {
        auto job = std::make_shared<Job>();
        job->what_ = what;
        job->id_ = next_foliage_change();      // (a number of its own: also among the jobs of others)
        job->at_ = at;
        job->x0_ = x0;
        job->z0_ = z0;
        job->cells_ = cells;
        return job;
    }

    std::shared_ptr<Job> guess(const TerrainComponent& tc, size_t i) {
        Layer& a = layers_[i];
        auto job = begin(Job::What::Guess, 0, 0, 0, 1);
        job->of_.push_back({i, a.from});
        const int n = std::min(kGuess, a.side);
        for (int z = 0; z < n; ++z)
            for (int x = 0; x < n; ++x) {      // one somewhere in each square of an even grid
                const auto pick = [&](int k, uint32_t salt) {
                    const int from = k * a.side / n, to = (k + 1) * a.side / n;
                    return from + static_cast<int>(foliage_detail::rnd(static_cast<uint32_t>(x), static_cast<uint32_t>(z), 77u, salt) * static_cast<float>(to - from));
                };
                job->places_.push_back({pick(x, 1), pick(z, 2)});
                job->grounds_.push_back(copy(tc, job->places_.back().first, job->places_.back().second, 1, a.on_paint()));
            }
        a.guess = job->id_;
        return job;
    }

    /// Counts a tile that is not right, for all layers it is not right for.
    std::shared_ptr<Job> count(const TerrainComponent& tc) {
        size_t tiles = 0;
        for (const Layer& a : layers_) tiles = std::max(tiles, a.open > 0 ? a.tiles.size() : 0);
        for (; next_tile_ < tiles; ++next_tile_) {
            std::shared_ptr<Job> job;
            bool paint = false;
            int  across = 1;
            for (size_t i = 0; i < layers_.size(); ++i) {
                Layer& a = layers_[i];
                if (next_tile_ >= a.tiles.size() || a.tiles[next_tile_].right || a.tiles[next_tile_].job) continue;
                if (!job) job = begin(Job::What::Count, static_cast<uint32_t>(next_tile_), 0, 0, kTile);
                job->of_.push_back({i, a.from});
                a.tiles[next_tile_].job = job->id_;
                paint = paint || a.on_paint();
                across = tiles_across(a.side);
                if (job->of_.size() == kAtATime) break;
            }
            if (!job) continue;
            job->x0_ = static_cast<int>(next_tile_) % across * kTile;
            job->z0_ = static_cast<int>(next_tile_) / across * kTile;
            job->grounds_.push_back(cut(tc, job->x0_, job->z0_, kTile, paint));
            return job;
        }
        return nullptr;
    }

    static std::shared_ptr<const FoliageGround> copy(const TerrainComponent& tc, int x, int z, int cells, bool paint) {
        const float half = tc.GetSize() * 0.5f;
        return std::make_shared<const FoliageGround>(tc, static_cast<float>(x) * kFoliageCell - half, static_cast<float>(z) * kFoliageCell - half,
                                                     static_cast<float>(x + cells) * kFoliageCell - half, static_cast<float>(z + cells) * kFoliageCell - half, paint);
    }
    /// The ground of these cells, as it is now. Many layers want the same.
    std::shared_ptr<const FoliageGround> cut(const TerrainComponent& tc, int x, int z, int cells, bool paint) {
        const Cut key{x, z, cells, tc.Version(), tc.SplatVersion(), paint, nullptr};
        for (const Cut& c : cuts_)
            if (c.x == x && c.z == z && c.cells == cells && c.ground == key.ground && c.painted == key.painted && c.paint >= paint) return c.copy;
        cuts_.push_back(key);
        cuts_.back().copy = copy(tc, x, z, cells, paint);
        size_t all = 0;
        for (const Cut& c : cuts_) all += c.copy->bytes();
        for (; all > kCuts && cuts_.size() > 1; cuts_.pop_front()) all -= cuts_.front().copy->bytes();
        return cuts_.back().copy;
    }
    struct Cut {
        int x, z, cells;
        uint64_t ground, painted;
        bool paint;
        std::shared_ptr<const FoliageGround> copy;
    };

    FoliageComponent::Made made_;
    std::vector<Layer>  layers_;
    std::vector<Todo>   todo_;            // the nearest last
    std::deque<Cut>     cuts_;
    glm::vec2 eye_{0.0f};
    float     scale_ = -1.0f;
    bool      dirty_ = true;              // want() has something to do
    size_t    near_ = 0, waiting_ = 0;    // regions in reach that are not right; begun
    size_t    next_tile_ = 0;
};

/// The regions of these plants. Made when somebody first asks. (A job that is out holds on to them
/// by weak_from_this(): they go with the component.)
inline FoliageRegions& foliage_regions(FoliageComponent& fc) {
    if (!fc.regions_) fc.regions_ = std::make_shared<FoliageRegions>();
    return *fc.regions_;
}

/// The plants of one layer in a rectangle of the ground (local; x0 <= x < x1, so that rectangles side by
/// side have each plant once), now, however far from the camera: those that are drawn there, and the
/// same ones each time. Nothing of it is kept. Of the main thread, with `each` for the parts.
///
/// It takes about a millisecond for 10,000 square metres of trees. Only when a layer could have more than
/// kFoliageMost plants and they are not counted yet, that is done first, for the whole map.
inline std::vector<FoliageInstance> plants_in(FoliageComponent& fc, const TerrainComponent& tc, size_t layer, float x0, float z0, float x1, float z1,
                                              const FoliageEach& each = {}) {
    std::vector<FoliageInstance> out;
    if (layer >= fc.Layers().size() || fc.Layers()[layer].density <= 0.0f || tc.GetSize() <= 0.0f || !(x0 < x1) || !(z0 < z1)) return out;
    FoliageRegions& regions = foliage_regions(fc);
    regions.look(fc, tc, each);
    foliage_detail::Growth<TerrainComponent> g(tc, fc.Layers()[layer]);
    g.kept = regions.share_now(fc, tc, layer, each);
    const float half = g.half;
    if (x1 <= -half || z1 <= -half || x0 > half || z0 > half) return out;
    const auto cell = [&](float at) { return g.cell_of(std::clamp(at, -half, half)); };
    const int  cx0 = cell(x0), cx1 = cell(x1), cz0 = cell(z0), cz1 = cell(z1);
    std::vector<std::vector<FoliageInstance>> rows(static_cast<size_t>(cz1 - cz0 + 1));
    foliage_detail::run_each(each, rows.size(), [&](std::size_t r) {
        FoliageCell c;
        for (int x = cx0; x <= cx1; ++x) {
            g.fill(c, x, cz0 + static_cast<int>(r));
            for (const FoliageInstance& in : c.items)
                if (in.pos.x >= x0 && in.pos.x < x1 && in.pos.z >= z0 && in.pos.z < z1) rows[r].push_back(in);
        }
    });
    size_t n = 0;
    for (const auto& r : rows) n += r.size();
    out.reserve(n);
    for (const auto& r : rows) out.insert(out.end(), r.begin(), r.end());
    return out;
}

}  // namespace schizo::scene
