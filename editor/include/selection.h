#pragma once
/**
 * @file selection.h
 * @brief The objects that are selected: a main one, which the Inspector and the gizmo show, and
 *        any number of others, which are moved, changed, copied and deleted with it.
 *
 * It reads as the main one's number (0: nothing is selected), and a number assigned to it
 * selects that object alone. So whoever knows only one object needs to know no more.
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

namespace schizo::editor {

class Selection {
public:
    operator uint32_t() const { return main_; }
    Selection& operator=(uint32_t only) {
        main_ = only;
        others_.clear();
        return *this;
    }

    bool has(uint32_t id) const { return id != 0 && (id == main_ || std::find(others_.begin(), others_.end(), id) != others_.end()); }
    /// One more; it is the main one from now on.
    void add(uint32_t id) {
        if (id == 0 || id == main_) return;
        std::erase(others_, id);
        if (main_ != 0) others_.push_back(main_);
        main_ = id;
    }
    void remove(uint32_t id) {
        if (id != main_) { std::erase(others_, id); return; }
        main_ = others_.empty() ? 0 : others_.back();
        if (!others_.empty()) others_.pop_back();
    }
    void toggle(uint32_t id) { has(id) ? remove(id) : add(id); }
    /// These, and the last of them is the main one.
    void set(const std::vector<uint32_t>& ids) {
        *this = 0u;
        std::unordered_set<uint32_t> seen{0u};
        for (auto id = ids.rbegin(); id != ids.rend(); ++id)
            if (seen.insert(*id).second) others_.push_back(*id);
        std::reverse(others_.begin(), others_.end());
        if (others_.empty()) return;
        main_ = others_.back();
        others_.pop_back();
    }

    const std::vector<uint32_t>& others() const { return others_; }
    std::size_t                  size() const { return main_ == 0 ? 0 : others_.size() + 1; }
    /// The main one last.
    std::vector<uint32_t> all() const {
        std::vector<uint32_t> ids = others_;
        if (main_ != 0) ids.push_back(main_);
        return ids;
    }

private:
    uint32_t              main_ = 0;
    std::vector<uint32_t> others_;      // in the order they were selected
};

/// The ones that are there, without those below another of them: what is done to an object is
/// done to its children with it.
template <class SceneT>
auto top_objects(const SceneT& scene, const Selection& selected) {
    using Object = decltype(scene.GetEntityById(0u));
    std::vector<Object> found;
    const std::vector<uint32_t>        ids = selected.all();
    const std::unordered_set<uint32_t> in(ids.begin(), ids.end());
    for (const uint32_t id : ids) {
        Object o = scene.GetEntityById(id);
        if (!o) continue;
        bool below = false;
        for (auto p = o->GetParent(); p && !below; p = p->GetParent()) below = in.count(p->GetId()) != 0;
        if (!below) found.push_back(std::move(o));
    }
    return found;
}

}  // namespace schizo::editor
