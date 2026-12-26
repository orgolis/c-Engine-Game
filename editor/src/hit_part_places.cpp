#include "hit_part_places.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <vector>

namespace schizo::editor {

namespace {
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
/// 0 left, 1 right, -1 neither: `arm.L`, `LeftArm`, `l_arm`, `mixamorig:RightArm`.
int side_of(const std::string& n) {
    const auto ends = [&](const char* x) { return n.ends_with(x); };
    if (n.find("left") != std::string::npos || ends(".l") || ends("_l") || ends("-l") || n.starts_with("l_")) return 0;
    if (n.find("right") != std::string::npos || ends(".r") || ends("_r") || ends("-r") || n.starts_with("r_")) return 1;
    return -1;
}
/// The columns of a matrix without its sizes.
glm::mat3 axes(const glm::mat4& m) {
    glm::mat3 r(m);
    for (int i = 0; i < 3; ++i) if (const float len = glm::length(r[i]); len > 1e-6f) r[i] /= len;
    return r;
}
}  // namespace

std::vector<ecs::HitPart> suggest_hit_parts(const PosedBones& bones) {
    std::vector<ecs::HitPart> out;
    std::vector<std::string> names(static_cast<std::size_t>(bones.count));
    for (int b = 0; b < bones.count; ++b) names[static_cast<std::size_t>(b)] = lower(bones.name(b));
    // The first bone with one of these words and none of those.
    const auto first = [&](int side, std::initializer_list<const char*> words) {
        for (const char* w : words)
            for (int b = 0; b < bones.count; ++b) {
                const std::string& n = names[static_cast<std::size_t>(b)];
                if (n.find(w) == std::string::npos || side_of(n) != side) continue;
                if (n.find("ik") != std::string::npos || n.find("pole") != std::string::npos || n.find("target") != std::string::npos ||
                    n.find("twist") != std::string::npos || n.find("end") != std::string::npos || n.find("_top") != std::string::npos) continue;
                return b;
            }
        return -1;
    };
    const auto far = [&](int a, int b) { return glm::distance(bones.world(a), bones.world(b)); };
    const auto add = [&](int from, int to, glm::vec3 offset, float radius, float damage) {
        if (from < 0) return;
        out.push_back({bones.name(from), to >= 0 ? bones.name(to) : std::string(), offset, std::max(0.02f, radius), damage});
    };
    const int head = first(-1, {"head"}), hips = first(-1, {"hips", "pelvis", "hip"});
    if (head < 0 || hips < 0) return out;
    int neck = first(-1, {"neck"});
    if (neck < 0) neck = bones.parent(head);
    const float body = far(hips, neck >= 0 ? neck : head);       // half a metre on a grown person
    if (body < 1e-3f) return out;
    const float head_r = 0.24f * body;
    add(head, -1, {0.0f, 0.75f * head_r, 0.15f * head_r}, head_r, 2.0f);
    add(hips, neck >= 0 ? neck : head, {0.0f, 0.0f, 0.0f}, 0.33f * body, 1.0f);
    for (int side = 0; side < 2; ++side) {
        int hand = first(side, {"hand", "wrist"});
        int fore = hand >= 0 ? bones.parent(hand) : -1, upper = fore >= 0 ? bones.parent(fore) : -1;
        int foot = first(side, {"foot", "ankle"});
        int shin = foot >= 0 ? bones.parent(foot) : -1, thigh = shin >= 0 ? bones.parent(shin) : -1;
        if (upper >= 0) { add(upper, fore, {}, 0.12f * body, 0.75f); add(fore, hand, {}, 0.10f * body, 0.75f); }
        if (thigh >= 0) { add(thigh, shin, {}, 0.18f * body, 0.75f); add(shin, foot, {}, 0.14f * body, 0.75f); }
    }
    return out;
}

void place_hit_parts(ecs::HitParts& h, const PosedBones& bones, const glm::mat4& object) {
    if (h.bones.empty() && bones.count > 0) {
        for (int b = 0; b < bones.count; ++b) h.bones.push_back(bones.name(b));
        h.suggested = suggest_hit_parts(bones);
    }
    const glm::mat3 turn = axes(object);
    h.placed.assign(h.parts.size(), {});
    for (std::size_t i = 0; i < h.parts.size(); ++i) {
        const ecs::HitPart& p = h.parts[i];
        const int a = bones.find(p.bone), b = p.to.empty() ? a : bones.find(p.to);
        // (Nothing reaches a ball without a size down there.)
        if (a < 0) { h.placed[i] = {glm::vec3(object[3]), glm::vec3(object[3]), 0.0f}; continue; }
        const glm::vec3 off = turn * p.offset;
        h.placed[i] = {bones.world(a) + off, bones.world(b < 0 ? a : b) + off, p.radius};
    }
    h.bound();
}

}  // namespace schizo::editor
