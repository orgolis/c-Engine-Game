#include "world_sum.h"

#include "ecs/prefab.h"
#include "ecs/world.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "profiler/profiler.h"
#include "scene.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace schizo::editor {

using playtest::Sum;

playtest::TapeSum sum_of_world(const scene::Scene& scene, EcsSceneBridge& bridge, std::uint64_t chance, std::vector<ObjectSum>* each) {
    GWS_PROFILE_ZONE("play.sum_of_world");
    ecs::World& w = bridge.world();
    Sum places, rules;
    if (each) each->clear();
    // GWS_TEST_SUM_PARTS=<file>: each sum in parts, to see what it is that differs.
    static std::FILE* const parts = [] { const char* to = std::getenv("GWS_TEST_SUM_PARTS"); return to && *to ? std::fopen(to, "w") : nullptr; }();
    static unsigned times = 0;
    if (parts) std::fprintf(parts, "== sum %u, chance %llx\n", ++times, static_cast<unsigned long long>(chance));
    const auto add_rules = [&](Sum& to, ecs::Entity e) {
        for (const auto& [name, bytes] : ecs::Prefab::capture(w, e).components) {
            to.add(name);
            to.add(bytes.data(), bytes.size());
            if (!parts) continue;
            std::fprintf(parts, "  %s", name.c_str());
            for (const auto b : bytes) std::fprintf(parts, " %02x", static_cast<unsigned>(b));
            std::fputc('\n', parts);
        }
    };
    for (const auto& object : scene.GetEntities()) {
        if (!object) continue;
        const scene::Entity& o = *object;
        const auto*  t = o.GetTransform();
        const auto   at = t->GetLocalPosition(), size = t->GetLocalScale();
        const auto   turned = t->GetLocalRotation();
        const float  numbers[10] = {at.x, at.y, at.z, turned.x, turned.y, turned.z, turned.w, size.x, size.y, size.z};
        Sum place;
        place.add(o.IsActive() ? 1u : 0u);
        place.add(numbers, sizeof numbers);
        if (parts) std::fprintf(parts, "%s %u #%u at %.9g %.9g %.9g turned %.9g %.9g %.9g %.9g\n", o.GetName().c_str(), o.GetId(), bridge.ecs_entity_id(t), at.x, at.y, at.z, turned.x, turned.y, turned.z, turned.w);
        Sum own;
        if (const std::uint32_t id = bridge.ecs_entity_id(t); id != kNoEcsEntity && w.valid(static_cast<ecs::Entity>(id))) add_rules(own, static_cast<ecs::Entity>(id));
        places.add(place.value());
        rules.add(own.value());
        if (each) each->push_back({o.GetName(), place.value(), own.value()});
    }
    // The flags of the game hang on no object.
    if (const auto flags = static_cast<ecs::Entity>(bridge.world_flags_holder()); w.valid(flags)) {
        Sum own;
        add_rules(own, flags);
        rules.add(own.value());
        if (each) each->push_back({"(flags of the game)", 0, own.value()});
    }
    if (parts) std::fflush(parts);
    return {places.value(), rules.value(), chance};
}

std::vector<std::string> what_differs(const std::vector<ObjectSum>& was, const std::vector<ObjectSum>& is, std::size_t most) {
    std::vector<std::string> out;
    std::size_t more = 0;
    const auto say = [&](std::string line) { if (out.size() < most) out.push_back(std::move(line)); else ++more; };
    const std::size_t both = std::min(was.size(), is.size());
    for (std::size_t i = 0; i < both; ++i) {
        const ObjectSum &a = was[i], &b = is[i];
        if (a == b) continue;
        if (a.name != b.name) {     // from here on one of them has another object in between
            say("'" + b.name + "' where there was '" + a.name + "'");
            break;
        }
        say("'" + b.name + "': " + (a.place != b.place ? a.rules != b.rules ? "its place and its rules" : "its place" : "its rules"));
    }
    if (was.size() != is.size()) say(std::to_string(is.size()) + " objects instead of " + std::to_string(was.size()));
    if (more) out.push_back("and " + std::to_string(more) + " more");
    return out;
}

}  // namespace schizo::editor
