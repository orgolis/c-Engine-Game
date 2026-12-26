#pragma once

// ============================================================================
// Costs that a person can read.
//
// A zone takes another time in every frame, so a number that changes with every
// frame flickers and a list that is sorted by it jumps. Here the frames of half a
// second are gathered; what is shown is their average, and it stands still until
// the next half second is over. The order changes only when one row costs clearly
// more than the one above it.
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gws::profile {

class CalmTimes {
public:
    struct Row {
        std::string name;
        int         depth = 0;      // how many rows it is inside of
        double      ms    = 0.0;    // a frame, with what is inside it
        double      own   = 0.0;    // ... and without
        double      calls = 0.0;
    };

    double every = 0.5;             // seconds
    bool   hold  = false;           // the numbers stay as they are

    /// One of this frame's costs. `under`: the row it is a part of (null: of none).
    void add(const std::string& name, const char* under, double ms, double own, double calls) {
        Sum& s = sums_[name];
        s.ms += ms;
        s.own += own;
        s.calls += calls;
        if (under) s.under = under;
    }
    /// The frame is over. True when the numbers are new.
    bool end_frame(double frame_ms, double now) {
        ++frames_;
        total_ += frame_ms;
        each_.push_back(static_cast<float>(frame_ms));
        worst_ = std::max(worst_, frame_ms);
        if (hold || (since_ >= 0.0 && now - since_ < every - 1e-6 && now >= since_)) {
            // Held for long, or many frames: only the last ones count.
            if (hold && now - since_ >= every) start(now);
            return false;
        }
        show();
        start(now);
        return true;
    }

    const std::vector<Row>& rows() const { return rows_; }
    double frame_ms() const { return shown_ms_; }
    double longest_ms() const { return shown_worst_; }
    /// What a bar's whole length stands for: the usual frame. One long frame does not make all
    /// bars short, and a little more or less does not move them.
    double usual_ms() const { return usual_; }

private:
    struct Sum { double ms = 0.0, own = 0.0, calls = 0.0; std::string under; };

    void start(double now) {
        sums_.clear();
        each_.clear();
        frames_ = 0;
        total_ = worst_ = 0.0;
        since_ = now;
    }
    void show() {
        const double n = static_cast<double>(std::max<std::size_t>(frames_, 1));
        shown_ms_    = total_ / n;
        shown_worst_ = worst_;
        if (!each_.empty()) {
            const auto middle = each_.begin() + static_cast<std::ptrdiff_t>(each_.size() / 2);
            std::nth_element(each_.begin(), middle, each_.end());
            if (usual_ <= 0.0 || *middle > usual_ * 1.25 || *middle < usual_ * 0.75) usual_ = *middle;
        }

        // As they stood, then the new ones, each up past those that cost clearly less.
        std::vector<Row> all;
        std::unordered_map<std::string, std::size_t> was;
        for (std::size_t i = 0; i < order_.size(); ++i) was.emplace(order_[i], i);
        for (const auto& [name, s] : sums_) {
            const bool there = was.count(name) != 0;
            if (s.ms / n < (there ? 0.005 : 0.01)) continue;      // it would only come and go
            all.push_back({name, 0, s.ms / n, s.own / n, s.calls / n});
        }
        const auto place = [&](const Row& r) { const auto it = was.find(r.name); return it == was.end() ? was.size() : it->second; };
        std::sort(all.begin(), all.end(), [&](const Row& a, const Row& b) {
            const std::size_t x = place(a), y = place(b);
            return x != y ? x < y : a.ms != b.ms ? a.ms > b.ms : a.name < b.name;
        });
        for (std::size_t i = 1; i < all.size(); ++i)
            for (std::size_t k = i; k > 0 && all[k].ms > all[k - 1].ms * 1.15 + 0.02; --k) std::swap(all[k], all[k - 1]);
        order_.clear();
        if (frames_ >= 5)        // (what one frame cost most is not yet the order to stay in)
            for (const Row& r : all) order_.push_back(r.name);

        // Each beneath what it is a part of.
        std::unordered_map<std::string, std::vector<std::size_t>> inside;
        std::unordered_map<std::string, std::size_t> here;
        for (std::size_t i = 0; i < all.size(); ++i) here.emplace(all[i].name, i);
        std::vector<std::size_t> top;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const std::string& under = sums_[all[i].name].under;
            if (!under.empty() && under != all[i].name && here.count(under)) inside[under].push_back(i);
            else top.push_back(i);
        }
        rows_.clear();
        std::vector<char> done(all.size(), 0);
        const auto put = [&](auto&& self, std::size_t i, int depth) -> void {
            if (std::exchange(done[i], char(1))) return;
            all[i].depth = depth;
            rows_.push_back(all[i]);
            if (const auto it = inside.find(all[i].name); it != inside.end())
                for (const std::size_t k : it->second) self(self, k, depth + 1);
        };
        for (const std::size_t i : top) put(put, i, 0);
        for (std::size_t i = 0; i < all.size(); ++i) put(put, i, 0);      // two that are inside each other
    }

    std::unordered_map<std::string, Sum> sums_;
    std::vector<std::string>             order_;
    std::vector<Row>                     rows_;
    std::vector<float>                   each_;      // frame's length, for the middle one
    std::size_t                          frames_ = 0;
    double                               total_ = 0.0, worst_ = 0.0, since_ = -1.0;
    double                               shown_ms_ = 0.0, shown_worst_ = 0.0, usual_ = 0.0;
};

/// Anything else that is read off the screen: asked for anew twice a second, not in every frame.
template <typename T>
class Calm {
public:
    template <typename Make>
    const T& get(double now, const Make& make, double every = 0.5) {
        if (at_ < 0.0 || now - at_ >= every || now < at_) {
            value_ = make();
            at_    = now;
        }
        return value_;
    }

private:
    T      value_{};
    double at_ = -1.0;
};

}  // namespace gws::profile
