#include "field_edits.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace schizo::editor {

namespace {

// The lines of a text, those with the same key together, in the order of the text.
struct Group { std::string_view key; std::string lines; };

std::vector<Group> groups_of(std::string_view text) {
    std::vector<Group> out;
    while (!text.empty()) {
        const size_t end = std::min(text.find('\n'), text.size() - 1) + 1;
        const std::string_view line = text.substr(0, end), key = line.substr(0, line.find('='));
        text.remove_prefix(end);
        // Lines with the same key follow each other, so the last one is the one to ask.
        if (out.empty() || out.back().key != key) out.push_back({key, {}});
        out.back().lines += line;
    }
    return out;
}

const Group* find(const std::vector<Group>& groups, std::string_view key) {
    const auto at = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.key == key; });
    return at == groups.end() ? nullptr : &*at;
}

}  // namespace

FieldChanges changed_fields(const std::string& before, const std::string& after) {
    FieldChanges out;
    if (before == after) return out;
    const auto was = groups_of(before), now = groups_of(after);
    for (const Group& g : was) {
        const Group* other = find(now, g.key);
        if (!other || other->lines != g.lines) out.push_back({std::string(g.key), g.lines, other ? other->lines : std::string()});
    }
    for (const Group& g : now)
        if (!find(was, g.key)) out.push_back({std::string(g.key), {}, g.lines});
    return out;
}

std::string with_fields(const std::string& text, const FieldChanges& changes, bool after) {
    std::string out;
    std::vector<char> done(changes.size(), 0);
    for (const Group& g : groups_of(text)) {
        const auto at = std::find_if(changes.begin(), changes.end(), [&](const FieldChange& c) { return c.key == g.key; });
        if (at == changes.end()) { out += g.lines; continue; }
        done[static_cast<size_t>(at - changes.begin())] = 1;
        out += after ? at->after : at->before;
    }
    for (size_t i = 0; i < changes.size(); ++i)
        if (!done[i]) out += after ? changes[i].after : changes[i].before;
    return out;
}

std::string name_of(const FieldChanges& changes, const std::string& object) {
    static constexpr std::pair<std::string_view, std::string_view> kOwn[] = {
        {"NAME", "Rename"}, {"TRANSFORM_POS", "Move"}, {"TRANSFORM_ROT", "Rotate"}, {"TRANSFORM_SCALE", "Scale"}, {"TAG", "Tag"},
    };
    // The first that a line begins with, so MESH stands behind MESH_RENDERER.
    static constexpr std::pair<std::string_view, std::string_view> kParts[] = {
        {"MESH_RENDERER", "surface"}, {"MESH", "model"},           {"SKINNED", "character"},     {"EMITTER", "particles"},
        {"NPCAGENT", "NPC agent"},    {"LIGHT", "light"},          {"CAMERA", "camera"},         {"COLLIDER", "collider"},
        {"AUDIO_SRC", "sound"},       {"AUDIO_LISTENER", "ears"},  {"TERRAIN", "terrain"},       {"BIOME", "biomes"},
        {"SCRIPT", "script"},         {"WATER", "water"},          {"FOG_VOLUME", "fog volume"}, {"DRY_VOLUME", "dry volume"},
        {"SKY", "sky"},               {"FOG", "fog"},              {"WIND", "wind"},          {"LOOK", "look"},
        {"PUT_AWAY", "large world"},  {"STAYS_WHEN_FAR", "large world"},
    };
    if (changes.empty()) return "Edit " + object;
    const FieldChange& c = changes.front();
    if (c.key == "ACTIVE") return (c.after == "ACTIVE=1\n" ? "Switch on " : "Switch off ") + object;
    for (const auto& [key, verb] : kOwn)
        if (c.key == key) return std::string(verb) + " " + object;
    const std::string of = object.empty() ? std::string() : " (" + object + ")";
    for (const auto& [prefix, word] : kParts)
        if (c.key.starts_with(prefix)) return "Edit " + std::string(word) + of;
    return "Edit" + of;
}

bool stop_gives_back(std::string_view key, bool look) {
    if (key.starts_with("TRANSFORM_") || key == "ACTIVE") return true;
    return look && (key.starts_with("SKINNED_") || key == "MESH_RENDERER_COLOR" || key == "MESH_RENDERER_EMISSIVE" ||
                    key == "MESH_RENDERER_EMISSIVE_INTENSITY");
}

std::optional<FieldGesture::Step> FieldGesture::update(uint32_t object, uint32_t widget, const std::string& before,
                                                       const std::string& after, bool held) {
    seen_ = true;
    std::optional<Step> done;
    if (open_ && (step_.object != object || widget_ != widget)) done = finish();

    for (FieldChange& c : changed_fields(before, after)) {
        if (!open_) {
            open_ = true;
            widget_ = widget;
            step_ = {object, {}};
        }
        // The first time it changes says what it was, the last time what it is.
        const auto at = std::find_if(step_.changes.begin(), step_.changes.end(), [&](const FieldChange& o) { return o.key == c.key; });
        if (at == step_.changes.end()) step_.changes.push_back(std::move(c));
        else at->after = std::move(c.after);
    }

    // A checkbox or a list is not held: its step is complete at once, unless another one
    // goes out with this call. Then it goes with the next.
    return held || done ? done : finish();
}

std::optional<FieldGesture::Step> FieldGesture::finish() {
    if (!std::exchange(open_, false)) return std::nullopt;
    std::erase_if(step_.changes, [](const FieldChange& c) { return c.before == c.after; });
    if (step_.changes.empty()) return std::nullopt;
    return std::exchange(step_, {});
}

std::optional<FieldGesture::Step> FieldGesture::end_frame() {
    return std::exchange(seen_, false) ? std::nullopt : finish();
}

}  // namespace schizo::editor
