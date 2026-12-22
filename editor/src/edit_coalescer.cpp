#include "edit_coalescer.h"

#include <cstdint>

namespace schizo::editor {

std::optional<CoalescedEdit> EditCoalescer::update(uint32_t entity_id,
                                                   const std::string& component,
                                                   const std::vector<uint8_t>& value,
                                                   bool changed,
                                                   bool interacting) {
    seen_ = true;

    // Switching target mid-gesture: commit what the old one accumulated rather
    // than dropping it. The user really did change that value, and losing it
    // silently is the failure this class exists to avoid. It is committed with
    // ITS last value: `value` belongs to the new target.
    std::optional<CoalescedEdit> done;
    if (active_ && (entity_id_ != entity_id || component_ != component)) done = flush();

    if (!active_) {
        if (!changed) return done;      // nothing (more) happening
        // A change arrived. `value` is the state AFTER this frame's edit, so the
        // pre-edit state has to have been captured earlier — see observe().
        active_    = true;
        entity_id_ = entity_id;
        component_ = component;
        before_    = pre_;
    }
    last_ = value;

    // Commit when the interaction ends. A click that changes something without
    // being held (a checkbox, a combo) reports changed and non-interacting in
    // the same frame, so it is committed at once rather than waiting for a
    // gesture that already ended -- unless the old target's edit is going out
    // with this call; then this one goes with the next.
    if (!interacting && !done) return flush();
    return done;
}

std::optional<CoalescedEdit> EditCoalescer::flush() {
    if (!active_) return std::nullopt;
    active_ = false;
    CoalescedEdit done{entity_id_, component_, std::move(before_), std::move(last_)};
    // Dragging back to where it started is not an edit. Recording it would
    // put a no-op on the undo stack, which reads as a broken Ctrl+Z.
    if (done.before == done.after) return std::nullopt;
    return done;
}

std::optional<CoalescedEdit> EditCoalescer::end_frame() {
    const bool seen = seen_;
    seen_ = false;
    return seen ? std::nullopt : flush();
}

}  // namespace schizo::editor
