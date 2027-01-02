#include "edit_together.h"

#include "entity.h"
#include "scene.h"
#include "scene_serializer.h"

#include <algorithm>
#include <cstddef>
#include <string_view>
#include <typeinfo>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {

std::vector<std::string_view> parts_of(std::string_view s) {
    std::vector<std::string_view> out;
    for (;;) {
        const std::size_t c = s.find(',');
        out.push_back(s.substr(0, c));
        if (c == std::string_view::npos) return out;
        s.remove_prefix(c + 1);
    }
}

/// The value of a text that is the one line KEY=value; false for none and for several.
bool one_value(std::string_view lines, std::string_view key, std::string_view& value) {
    if (lines.size() < key.size() + 2 || lines.find('\n') != lines.size() - 1) return false;
    value = lines.substr(key.size() + 1, lines.size() - key.size() - 2);
    return true;
}

/// The lines of `text` that begin with KEY=.
std::string lines_with(std::string_view text, std::string_view key) {
    std::string out;
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size() - 1) + 1;
        const std::string_view line = text.substr(0, end);
        if (line.substr(0, line.find('=')) == key) out += line;
        text.remove_prefix(end);
    }
    return out;
}

}  // namespace

// Its lines are those whose key begins with the same word.
bool says_component(std::string_view text, std::string_view key) {
    const std::string_view word = key.substr(0, key.find('_'));
    while (!text.empty()) {
        const std::size_t end = std::min(text.find('\n'), text.size() - 1) + 1;
        const std::string_view line = text.substr(0, end), its = line.substr(0, line.find('='));
        if (its.substr(0, its.find('_')) == word) return true;
        text.remove_prefix(end);
    }
    return false;
}

std::vector<std::size_t> changed_parts(const FieldChange& c) {
    std::vector<std::size_t> out;
    std::string_view a, b;
    // A turn is four numbers that say one thing together, and so is a colour: nobody gives an object "red of its own".
    const auto ends = [&](std::string_view with) { return std::string_view(c.key).ends_with(with); };
    if (c.key == "TRANSFORM_ROT" || ends("COLOR") || ends("COLOUR") || ends("EMISSIVE") || !one_value(c.before, c.key, a) || !one_value(c.after, c.key, b)) return out;
    const auto was = parts_of(a), now = parts_of(b);
    if (was.size() != now.size() || was.size() < 2) return out;
    for (std::size_t i = 0; i < was.size(); ++i) if (was[i] != now[i]) out.push_back(i);
    return out;
}

std::string with_parts(const FieldChange& c, const std::function<bool(std::size_t)>& wanted) {
    if (changed_parts(c).empty()) return c.after;
    std::string_view a, b;
    one_value(c.before, c.key, a);
    one_value(c.after, c.key, b);
    const auto was = parts_of(a), now = parts_of(b);
    std::string out = c.key + "=";
    for (std::size_t i = 0; i < was.size(); ++i) {
        if (i) out += ',';
        out += wanted(i) ? now[i] : was[i];
    }
    return out + "\n";
}

std::shared_ptr<scene::Component> copy_of_component(const std::shared_ptr<scene::Entity>& object,
                                                    const scene::Component& component) {
    std::shared_ptr<scene::Component> found;
    // A copy of the whole object, and of that the component of this kind.
    SceneSerializer::ReadObjects(SceneSerializer::WriteObjects({object}, nullptr), 1, nullptr, [&](std::vector<SceneSerializer::Objects>& copies) {
        if (copies.empty() || copies.front().empty()) return;
        for (const auto& c : copies.front().front()->GetComponents())
            if (c && !found) { const scene::Component& its = *c; if (typeid(its) == typeid(component)) found = c; }
    });
    return found;
}

FieldChanges for_another(const FieldChanges& made, const std::string& settings) {
    FieldChanges out;
    for (const FieldChange& c : made) {
        if (c.key == "NAME" || c.key == "PARENT_ID" || c.key == "ID") continue;
        std::string is = lines_with(settings, c.key), will = c.after;
        if (is.empty() && !says_component(settings, c.key)) continue;
        // A turn is four numbers that say one thing together.
        if (std::string_view was_v, now_v, is_v; c.key != "TRANSFORM_ROT" && one_value(c.before, c.key, was_v) && one_value(c.after, c.key, now_v) &&
                                                 one_value(is, c.key, is_v)) {
            const auto was = parts_of(was_v), now = parts_of(now_v), its = parts_of(is_v);
            if (was.size() == now.size() && now.size() == its.size()) {
                will = c.key + "=";
                for (std::size_t i = 0; i < its.size(); ++i) {
                    if (i) will += ',';
                    will += was[i] == now[i] ? its[i] : now[i];
                }
                will += '\n';
            }
        }
        if (will != is) out.push_back({c.key, std::move(is), std::move(will)});
    }
    return out;
}

}  // namespace schizo::editor
