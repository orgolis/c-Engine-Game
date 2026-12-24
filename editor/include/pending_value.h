#pragma once

// ============================================================================
// What a widget shows while its object does not have it yet: a slider that is applied when
// it is let go, a path that is taken over when its field is left. It is the object's own
// value again as soon as that is another one: another object is shown, or an undo has
// changed it. Call follow() in each frame, before the widget.
// ============================================================================

#include <cstdint>
#include <cstdio>
#include <string>

template <class T>
struct Pending {
    T             value{};
    T             seen{};
    std::uint32_t of = 0;
    void follow(std::uint32_t object, const T& now) {
        if (object == of && now == seen) return;
        value = seen = now;
        of = object;
    }
};

struct PendingPath {
    char          text[260] = {};
    std::string   seen;
    std::uint32_t of = 0;
    void follow(std::uint32_t object, const std::string& now) {
        if (object == of && now == seen) return;
        std::snprintf(text, sizeof text, "%s", now.c_str());
        seen = now;
        of = object;
    }
};
