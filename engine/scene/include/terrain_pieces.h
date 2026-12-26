#pragma once

// ============================================================================
// The pieces of one terrain (terrain_tree.h) that have been made, and which of them are drawn.
//
// The tree says which ones there should be from here. Making them takes a moment, so this keeps
// what has been made, says what is missing, and goes over to the new pieces where all of them are
// there. Until then what was drawn before stays, so the ground never has a gap.
//
// `Thing` is what a piece is made into; the editor's are meshes on the graphics card. Nothing is
// destroyed here: what is not needed any more is handed back, since a picture that is still being
// drawn may need it.
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "terrain_component.h"
#include "terrain_tree.h"

namespace schizo::scene {

/// How a terrain that has just come gets there. All its pieces would be seconds of work, and until
/// they are made there would be no ground. So it begins with some few large ones, fine only around
/// the eye, and doubles its reach whenever all that is wanted is there.
class TerrainArrival {
public:
    /// The share of `reach` that is for now. `nothing_drawn`: there is no piece of this terrain yet; then
    /// it begins, with `first` pieces at most.
    float share(const TerrainTree& tree, const glm::vec3& eye, float reach, std::size_t first, bool nothing_drawn) {
        if (nothing_drawn)
            for (share_ = 1.0f; share_ > 1e-4f && tree.count(eye, reach * share_, first) > first;) share_ *= 0.5f;
        return share_;
    }
    /// All pieces that were wanted are drawn.
    void go_on() { share_ = std::min(1.0f, share_ * 2.0f); }
    void at_once() { share_ = 1.0f; }
    bool done() const { return share_ >= 1.0f; }

private:
    float share_ = 1.0f;
};

template <class Thing>
class TerrainPieces {
public:
    /// The ground is a new one or has changed: all of it, or at these cells (the last ones included).
    /// What is drawn there is wrong from now on.
    void look(const TerrainComponent& ground, const TerrainTree::Each& each = {}) {
        const int before = tree_.resolution();
        tree_.look(ground, each);
        if (tree_.resolution() != before) clear();
        else                              spoil([](const TerrainPiece&) { return true; });
    }
    void look(const TerrainComponent& ground, int x0, int z0, int x1, int z1, const TerrainTree::Each& each = {}) {
        if (tree_.resolution() != ground.GetResolution()) { look(ground, each); return; }
        tree_.look(ground, x0, z0, x1, z1, each);
        spoil([&](const TerrainPiece& p) {
            const int around = std::max(1, p.step() / 2);        // the light at its edge looks that far
            return p.first_x() - around <= x1 && p.first_x() + p.cells() + around >= x0 &&
                   p.first_z() - around <= z1 && p.first_z() + p.cells() + around >= z0;
        });
    }

    /// What there should be for an eye at this place (TerrainTree::cut).
    void want(const glm::vec3& eye, float reach) {
        eye_ = eye;
        tree_.cut(eye, reach, next_);
        if (next_ == wanted_) return;
        wanted_.swap(next_);
        changed_ = true;
    }

    struct Missing {
        TerrainPiece piece;
        float        distance;       // from the eye
        bool         now;            // the picture is wrong without it: nothing is drawn there yet, or the ground has changed
    };
    void missing(std::vector<Missing>& out) const {
        out.clear();
        if (!changed_) return;
        const auto add = [&](auto first, auto last, bool now) {
            for (; first != last; ++first) if (!ready(*first)) out.push_back({*first, tree_.distance(*first, eye_), now});
        };
        if (shown_.empty()) { add(wanted_.begin(), wanted_.end(), true); return; }
        TerrainTree::pair_up(shown_, wanted_, [&](auto b, auto b_end, auto w, auto w_end) {
            add(w, w_end, !std::all_of(b, b_end, [&](const TerrainPiece& p) { return ready(p); }));
        });
    }

    /// One of them has been made.
    void put(const TerrainPiece& p, Thing thing) {
        Made& m = made_[p.key()];
        if (m.piece.level >= 0) gone_.push_back(std::move(m.thing));       // there was one
        m.piece = p;
        m.thing = std::move(thing);
        m.right = true;
        changed_ = true;
    }

    /// Draw the new pieces wherever all of them are there. True when that is another picture.
    bool take_over() {
        if (!changed_) return false;
        const auto all = [&](auto first, auto last) { return std::all_of(first, last, [&](const TerrainPiece& p) { return ready(p); }); };
        next_.clear();
        if (shown_.empty()) {
            if (all(wanted_.begin(), wanted_.end())) next_ = wanted_;
        } else {
            TerrainTree::pair_up(shown_, wanted_, [&](auto b, auto b_end, auto w, auto w_end) {
                if (all(w, w_end)) next_.insert(next_.end(), w, w_end);
                else               next_.insert(next_.end(), b, b_end);
            });
        }
        shown_.swap(next_);
        for (auto& [key, m] : made_) m.needed = false;
        for (const auto* list : {&shown_, &wanted_})
            for (const TerrainPiece& p : *list)
                if (const auto it = made_.find(p.key()); it != made_.end()) it->second.needed = true;
        for (auto it = made_.begin(); it != made_.end();) {
            if (it->second.needed) { ++it; continue; }
            gone_.push_back(std::move(it->second.thing));
            it = made_.erase(it);
        }
        changed_ = shown_ != wanted_ || !all(shown_.begin(), shown_.end());
        return true;
    }

    /// Nothing is drawn any more, and everything is missing.
    void clear() {
        for (auto& [key, m] : made_) gone_.push_back(std::move(m.thing));
        made_.clear();
        shown_.clear();
        wanted_.clear();
        changed_ = true;
    }

    const TerrainTree& tree() const { return tree_; }
    const std::vector<TerrainPiece>& shown() const { return shown_; }
    const std::vector<TerrainPiece>& wanted() const { return wanted_; }
    /// Of a piece that is drawn.
    const Thing& at(const TerrainPiece& p) const { return made_.at(p.key()).thing; }
    std::size_t size() const { return made_.size(); }
    /// What is not needed any more. The caller takes it out.
    std::vector<Thing>& gone() { return gone_; }

private:
    struct Made {
        TerrainPiece piece{-1, 0, 0};
        Thing        thing{};
        bool         right  = false;      // as the ground is now
        bool         needed = false;
    };
    bool ready(const TerrainPiece& p) const {
        const auto it = made_.find(p.key());
        return it != made_.end() && it->second.right;
    }
    template <class Touched> void spoil(const Touched& touched) {
        for (auto& [key, m] : made_) if (touched(m.piece)) m.right = false;
        changed_ = true;
    }

    TerrainTree tree_;
    glm::vec3   eye_{0.0f};
    std::vector<TerrainPiece> shown_, wanted_, next_;       // each in the order of TerrainTree::cut
    std::unordered_map<std::uint32_t, Made> made_;          // by TerrainPiece::key
    std::vector<Thing> gone_;
    bool changed_ = true;                                   // what is drawn may not be what there should be
};

}  // namespace schizo::scene
