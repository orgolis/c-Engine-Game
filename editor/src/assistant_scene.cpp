#include "assistant_scene.h"

#include "asset_path_util.h"
#include "assets/permanent_id.h"
#include "assistant_text.h"
#include "collider_component.h"
#include "component_inspector.h"
#include "ecs/authorable_components.h"
#include "ecs/register_all.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "enemy_types.h"
#include "entity.h"
#include "mesh_renderer_component.h"
#include "object_copies.h"
#include "object_edits.h"
#include "object_properties.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_serializer.h"
#include "undo_commands.h"
#include "viewport_pick.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <set>
#include <typeinfo>
#include <unordered_map>
#include <utility>

namespace schizo::editor::assistant {
namespace {
constexpr const char* kNoSuchSetting = " (`show` lists those an object has; its place is AT=x,y,z, and TURN, SIZE, SHAPE, MODEL are there for all)";

using Object  = std::shared_ptr<scene::Entity>;
using Objects = std::vector<Object>;

std::shared_ptr<scene::Scene> open_scene(EditorState& st) { return st.editor_scene ? st.editor_scene->GetScene() : nullptr; }

std::string number(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.6g", static_cast<double>(v == 0.0f ? 0.0f : v));
    return b;
}
std::string vec(const glm::vec3& v) { return number(v.x) + "," + number(v.y) + "," + number(v.z); }

bool has_letters_of(const std::string& text, const std::string& part) {
    const auto it = std::search(text.begin(), text.end(), part.begin(), part.end(), [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
    return it != text.end();
}
bool same_letters(const std::string& a, const std::string& b) { return a.size() == b.size() && has_letters_of(a, b); }

/// Where it is in the scene's file, also while World Streaming has moved the world.
glm::vec3 place_of(EditorState& st, const scene::Entity& o) { return o.GetTransform()->GetWorldPosition() - st.world_streaming.total_shift(); }

const std::string& model_of(const scene::Entity& o) { return o.GetMeshComponent()->mesh_path; }

/// Light, Collider, and of the gameplay Health.
std::vector<std::string> parts_of(EditorState& st, const scene::Entity& o) {
    std::vector<std::string> out;
    for (const auto& c : o.GetComponents()) if (c) out.push_back(component_name(*c));
    if (!st.ecs_bridge) return out;
    if (const auto at = st.ecs_bridge->components_of(o))
        for (const auto& type : ecs::authorable_components())
            if (type.has(*at.world, static_cast<ecs::Entity>(at.entity))) out.push_back(type.name);
    return out;
}

/// The settings of a text by their keys. Lines with the same key belong together.
using Settings = std::vector<std::pair<std::string, std::string>>;
Settings settings_of(const std::string& text) {
    Settings out;
    for (std::size_t from = 0; from < text.size();) {
        const auto end = std::min(text.find('\n', from), text.size());
        const auto equals = text.find('=', from);
        if (equals < end) {
            std::string key = text.substr(from, equals - from), value = text.substr(equals + 1, end - equals - 1);
            if (!out.empty() && out.back().first == key) out.back().second += "\n" + key + "=" + value;
            else out.emplace_back(std::move(key), std::move(value));
        }
        from = end + 1;
    }
    return out;
}
const std::string* find(const Settings& s, const std::string& key) {
    const auto it = std::find_if(s.begin(), s.end(), [&](const auto& l) { return l.first == key; });
    return it == s.end() ? nullptr : &it->second;
}

/// Keys that are no lines of a file: what is easier to say so.
bool is_word(const std::string& key) {
    static const std::set<std::string> kWords = {"AT", "TURN", "SIZE", "ON_GROUND", "PARENT", "ADD", "REMOVE"};
    return kWords.count(key) > 0;
}

/// Health.current: a setting of a gameplay component. The two that a scene file writes with a dot
/// are lines of the object itself.
bool is_gameplay(const std::string& key) {
    return key.find('.') != std::string::npos && !key.starts_with("NPCAGENT.") && !key.starts_with("EMITTER.");
}

struct Stop {                // what is wrong; caught where the request began
    std::string why;
};

/// MODEL=crate.glb and SHAPE=cube as the lines of a file.
std::vector<Line> as_file_lines(std::vector<Line> lines, bool has_picture) {
    std::vector<Line> out;
    const auto given = [&](const char* key) { return std::any_of(lines.begin(), lines.end(), [&](const Line& l) { return l.key == key; }); };
    const auto seen = [&](int shape) {           // without this component it is not drawn
        if (has_picture || given("MESH_RENDERER_TYPE")) return;
        out.push_back({"MESH_RENDERER_TYPE", std::to_string(shape)});
        if (!given("MESH_RENDERER_COLOR")) out.push_back({"MESH_RENDERER_COLOR", "1,1,1,1"});
    };
    for (Line& l : lines) {
        if (l.key == "MODEL") {
            const std::string path = l.value.empty() ? std::string() : import_asset_into_project(l.value, "models");
            if (path.empty()) throw Stop{"there is no model " + l.value};
            seen(0);
            out.push_back({"MESH_PATH", path});
            out.push_back({"MESH_USE_ASSET", "1"});
        } else if (l.key == "SHAPE") {
            static const char* const kShapes[] = {"cube", "sphere", "cylinder", "plane", "pyramid", "capsule"};   // MeshType
            const auto it = std::find(std::begin(kShapes), std::end(kShapes), l.value);
            if (it == std::end(kShapes)) throw Stop{"SHAPE is cube, sphere, cylinder, plane, pyramid or capsule, not " + l.value};
            const int shape = static_cast<int>(it - std::begin(kShapes));
            if (has_picture) out.push_back({"MESH_RENDERER_TYPE", std::to_string(shape)});
            else seen(shape);
        } else out.push_back(std::move(l));
    }
    return out;
}

/// Objects from these lines, as a prefab file would have them, in no scene.
Objects objects_from(const std::vector<Line>& lines) {
    ObjectText text;
    text.text = "PREFAB_VERSION=" + std::to_string(SceneSerializer::kSceneFormat) + "\n\n[ENTITY_0]\n";
    // Some components are there because a line of their own says so, not because of their settings.
    for (const char* name : {"MESH_RENDERER", "COLLIDER", "CAMERA", "AUDIO_SRC", "AUDIO_LISTENER"})
        if (std::any_of(lines.begin(), lines.end(), [&](const Line& l) { return l.key.starts_with(std::string(name) + "_"); }))
            text.text += std::string("HAS_") + name + "=1\n";
    for (const Line& l : lines) text.text += l.key + "=" + l.value + "\n";
    const auto made = SceneSerializer::ReadObjects(text, 1, nullptr, [](std::vector<SceneSerializer::Objects>&) {});
    if (made.empty() || made.front().empty()) throw Stop{"the lines cannot be read"};
    const Object o = made.front().front();
    if (const auto* kept = o->GetKeptText(); kept && !kept->lines.empty())
        throw Stop{"there is no setting " + kept->lines.front().substr(0, kept->lines.front().find('=')) + kNoSuchSetting};
    return made.front();
}

void set_file_lines(scene::Entity& o, const std::vector<Line>& lines) {
    if (lines.empty()) return;
    // A component that it does not have yet comes from an object made of these lines.
    const Settings before = settings_of(SceneSerializer::WriteSettings(o));
    if (std::any_of(lines.begin(), lines.end(), [&](const Line& l) { return !find(before, l.key); })) {
        const Object other = objects_from(lines).front();
        Components list = o.GetComponents();
        const std::size_t had = list.size();
        for (const auto& c : std::as_const(*other).GetComponents())
            if (std::none_of(list.begin(), list.end(), [&](const auto& mine) { return typeid(*mine) == typeid(*c); })) list.push_back(c);
        if (list.size() > had) o.SetComponents(std::move(list));
    }
    const std::string now = SceneSerializer::WriteSettings(o);
    const Settings    had = settings_of(now);
    FieldChanges changes;
    for (const Line& l : lines) {
        const std::string* was = find(had, l.key);
        static const std::string kNothing;      // an agent's file says only what it has: NPCAGENT_ABILITY
        if (!was && l.key.starts_with("NPCAGENT")) was = &kNothing;
        if (!was) throw Stop{called(o) + " has no setting " + l.key + ". `show` lists those it has"};
        const auto again = std::find_if(changes.begin(), changes.end(), [&](const FieldChange& c) { return c.key == l.key; });
        if (again != changes.end()) again->after += l.key + "=" + l.value + "\n";
        else changes.push_back({l.key, l.key + "=" + *was + "\n", l.key + "=" + l.value + "\n"});
    }
    SceneSerializer::ChangeSettings(o, changes, true);
    // What it says itself now is the answer: 3.0 has become 3, and a wrong value something else.
    const Settings is = settings_of(SceneSerializer::WriteSettings(o));
    for (const Line& l : lines) {
        const std::string* v = find(is, l.key);
        const std::string* was = find(had, l.key);
        if (v && was && *v == *was && !same_value(*v, l.value) && v->find('\n') == std::string::npos)
            throw Stop{called(o) + " did not take " + l.key + "=" + l.value + ". It has " + *v};
    }
}

void set_gameplay(EditorState& st, scene::Entity& o, const std::string& key, const std::string& value) {
    const PropertyKind kind = property_kind(key);
    if (kind == PropertyKind::None) throw Stop{"there is no setting " + key + kNoSuchSetting};
    const std::string component = key.substr(0, key.rfind('.'));
    ecs::World* world = nullptr;
    unsigned    entity = 0;
    if (const auto* type = ecs::find_authorable(component.c_str())) {
        const auto at = st.ecs_bridge ? st.ecs_bridge->components_of(o, /*make=*/true) : EcsSceneBridge::Place{};
        if (!at) throw Stop{called(o) + " cannot have " + component};
        world = at.world;
        entity = at.entity;
        if (!type->has(*world, static_cast<ecs::Entity>(entity))) type->add(*world, static_cast<ecs::Entity>(entity));
    }
    PropertyValue v;
    v.kind = kind;
    bool ok = true;
    switch (kind) {
        case PropertyKind::Number: ok = numbers(value, 1, v.v); break;
        case PropertyKind::YesNo:  ok = numbers(value, 1, v.v); break;
        case PropertyKind::Vector: ok = numbers(value, 3, v.v); break;
        case PropertyKind::Color:  ok = numbers(value, 4, v.v) || numbers(value, 3, v.v); break;
        default:                   v.text = value; break;
    }
    if (!ok) throw Stop{key + " takes " + (kind == PropertyKind::Vector ? "three numbers" : kind == PropertyKind::Color ? "three or four numbers" : "a number") + ", not " + value};
    if (!set_property(o, world, entity, key, v)) throw Stop{called(o) + " has no " + component};
}

void add_or_remove(EditorState& st, scene::Entity& o, const std::string& name, bool add) {
    if (const auto* type = ecs::find_authorable(name.c_str())) {
        const auto at = st.ecs_bridge ? st.ecs_bridge->components_of(o, add) : EcsSceneBridge::Place{};
        const auto e = static_cast<ecs::Entity>(at.entity);
        const bool has = at && type->has(*at.world, e);
        if (add && !at) throw Stop{called(o) + " cannot have " + name};
        if (add && !has) type->add(*at.world, e);
        if (!add && !has) throw Stop{called(o) + " has no " + name};
        if (!add) type->remove(*at.world, e);
        return;
    }
    if (add) throw Stop{"there is no gameplay component " + name + ". Others come with their settings: LIGHT_TYPE=1 makes a lamp of it"};
    Components list = o.GetComponents();
    const auto gone = std::remove_if(list.begin(), list.end(), [&](const auto& c) { return same_letters(component_name(*c), name); });
    if (gone == list.end()) throw Stop{called(o) + " has no " + name};
    list.erase(gone, list.end());
    o.SetComponents(std::move(list));
}

/// All lines but PARENT, on the object itself and with no undo step.
void apply(EditorState& st, scene::Entity& o, const std::vector<Line>& given) {
    const bool drawn = std::as_const(o).GetComponent<scene::MeshRendererComponent>() != nullptr;
    std::vector<Line> file;
    for (Line& l : as_file_lines(given, drawn)) {
        if (l.key == "ADD") add_or_remove(st, o, l.value, true);
        else if (l.key == "REMOVE") add_or_remove(st, o, l.value, false);
        else if (is_gameplay(l.key)) set_gameplay(st, o, l.key, l.value);
        else if (l.key == "NPCAGENT_TYPE") {
            // Not as a line: the others would all count as its own, and it would follow its type in nothing.
            if (!l.value.empty() && !ecs::find_enemy(l.value)) throw Stop{"the project has no enemy " + l.value};
            auto& agent = *o.GetNpcAgentComponent();
            set_enemy_type(agent, l.value);
            if (!l.value.empty()) agent.enabled = 1;
        } else if (!is_word(l.key)) file.push_back(std::move(l));
    }
    set_file_lines(o, file);

    scene::Transform& t = *o.GetTransform();
    for (const Line& l : given) {
        float v[3];
        if (l.key == "AT") {
            if (!numbers(l.value, 3, v)) throw Stop{"AT takes x,y,z, not " + l.value};
            t.SetWorldPosition(glm::vec3(v[0], v[1], v[2]) + st.world_streaming.total_shift());
        } else if (l.key == "TURN") {
            if (!numbers(l.value, 3, v)) throw Stop{"TURN takes degrees round x,y,z, not " + l.value};
            t.SetLocalRotation(glm::quat(glm::radians(glm::vec3(v[0], v[1], v[2]))));
        } else if (l.key == "SIZE") {
            if (!numbers(l.value, 3, v)) {
                if (!numbers(l.value, 1, v)) throw Stop{"SIZE takes one number or x,y,z, not " + l.value};
                v[1] = v[2] = v[0];
            }
            t.SetLocalScale(glm::vec3(v[0], v[1], v[2]));
        }
    }
    for (const Line& l : given) {                // last: where it stands is known by now
        if (l.key != "ON_GROUND") continue;
        float above = 0.0f;
        if (!numbers(l.value, 1, &above)) throw Stop{"ON_GROUND takes the metres between the ground and the object's middle, not " + l.value};
        const glm::vec3 p = place_of(st, o);
        t.SetWorldPosition(glm::vec3(p.x, ground_at(st, p.x, p.z) + above, p.z) + st.world_streaming.total_shift());
    }
}

/// `none` hangs it on nothing. The object stays where it is in the world.
void hang_under(EditorState& st, const Object& o, const std::string& parent, bool step) {
    std::string why;
    const Object to = parent == "none" || parent.empty() ? nullptr : object_called(st, parent, why);
    if (!to && !why.empty()) throw Stop{why};
    const Object from = o->GetParent();
    if (from == to) return;
    const auto keep = [&, at = o->GetTransform()->GetWorldPosition(), turn = o->GetTransform()->GetWorldRotation()] {
        o->GetTransform()->SetWorldPosition(at);
        o->GetTransform()->SetWorldRotation(turn);
    };
    if (!o->SetParent(to)) throw Stop{called(*o) + " cannot hang under " + called(*to) + ", which hangs under it"};
    if (!step) return keep();
    PushReparentCommand(st, open_scene(st), o->GetId(), from ? from->GetId() : 0, to ? to->GetId() : 0);
    EditObject(st, o, keep);
}

std::string what_changed(const ObjectChange& c) {
    std::string out;
    const auto value = [](const std::string& line) {
        const auto equals = line.find('=');
        std::string v = equals == std::string::npos ? line : line.substr(equals + 1);
        while (!v.empty() && v.back() == '\n') v.pop_back();
        if (v.size() > 120) v = v.substr(0, 117) + "...";
        return v.empty() ? std::string("nothing") : v;
    };
    for (const FieldChange& f : c.fields) out += "  " + f.key + ": " + value(f.before) + " -> " + value(f.after) + "\n";
    return out;
}

struct Filter {
    std::string name, has, model, tag, under;
    bool        selected = false, near_to = false;
    glm::vec3   at{0.0f};
    float       metres = 0.0f;
    std::size_t limit = 50;
};
Filter filter_of(const std::vector<std::string>& words) {
    Filter f;
    for (const std::string& w : words) {
        const auto equals = w.find('=');
        const std::string key = w.substr(0, equals), value = equals == std::string::npos ? "" : w.substr(equals + 1);
        float v[4];
        if (w == "selected") f.selected = true;
        else if (equals == std::string::npos && !w.empty()) f.name = w;      // a bare word is the name
        else if (key == "name" && !value.empty()) f.name = value;
        else if (key == "has" && !value.empty()) f.has = value;
        else if (key == "model" && !value.empty()) f.model = value;
        else if (key == "tag" && !value.empty()) f.tag = value;
        else if (key == "under" && !value.empty()) f.under = value;
        else if (key == "limit" && numbers(value, 1, v) && v[0] >= 1.0f && v[0] <= 100000.0f) f.limit = static_cast<std::size_t>(v[0]);
        else if (key == "near" && numbers(value, 4, v)) { f.near_to = true; f.at = {v[0], v[1], v[2]}; f.metres = v[3]; }
        else throw Stop{"\"" + w + "\" is none of name (or name=part) has=Light model=part tag=part under=#12 near=x,y,z,metres selected limit=50"};
    }
    return f;
}
Objects found(EditorState& st, const Filter& f) {
    const auto scene = open_scene(st);
    Objects out;
    if (!scene) return out;
    std::string why;
    const Object under = f.under.empty() ? nullptr : object_called(st, f.under, why);
    if (!why.empty()) throw Stop{why};
    for (const Object& o : scene->GetEntities()) {
        if (!o || (f.selected && o->GetId() != st.selected_entity_id)) continue;
        const scene::Entity& e = *o;
        if (!f.name.empty() && !has_letters_of(e.GetName(), f.name)) continue;
        if (!f.tag.empty() && !has_letters_of(e.GetTag(), f.tag)) continue;
        if (!f.model.empty() && !has_letters_of(model_of(e), f.model)) continue;
        if (f.near_to && glm::distance(place_of(st, e), f.at) > f.metres) continue;
        if (under) {
            Object p = e.GetParent();
            while (p && p != under) p = p->GetParent();
            if (!p) continue;
        }
        if (!f.has.empty()) {
            const auto parts = parts_of(st, e);
            if (std::none_of(parts.begin(), parts.end(), [&](const std::string& p) { return same_letters(p, f.has); })) continue;
        }
        out.push_back(o);
    }
    if (f.near_to)
        std::stable_sort(out.begin(), out.end(), [&](const Object& a, const Object& b) { return glm::distance(place_of(st, *a), f.at) < glm::distance(place_of(st, *b), f.at); });
    return out;
}

/// What a block is about: "#12 #13", "Old Lamp", "where has=Light near=0,0,0,20".
Objects meant(EditorState& st, const std::string& who) {
    const auto words = words_of(who);
    if (!words.empty() && words.front() == "where") {
        if (words.size() < 2) throw Stop{"where of what? where has=Light"};
        Objects all = found(st, filter_of({words.begin() + 1, words.end()}));
        if (all.empty()) throw Stop{"no object fits " + who};
        return all;
    }
    std::string why;
    if (words.size() > 1 && std::all_of(words.begin(), words.end(), [](const std::string& w) { return w[0] == '#'; })) {
        Objects all;
        for (const std::string& w : words) {
            const Object o = object_called(st, w, why);
            if (!o) throw Stop{why};
            if (std::find(all.begin(), all.end(), o) == all.end()) all.push_back(o);
        }
        return all;
    }
    const Object o = object_called(st, who, why);
    if (!o) throw Stop{why};
    return {o};
}

void set_block(EditorState& st, const Block& b, std::string& said) {
    if (b.lines.empty()) throw Stop{"what is to be set? KEY=value comes in the lines below"};
    for (const Object& o : meant(st, b.who)) {
        const std::string name = called(*o);
        const ObjectState before = ObjectState::of(*o);
        const auto components = st.ecs_bridge ? component_state(*st.ecs_bridge, *o) : std::vector<std::uint8_t>{};
        if (const std::string* parent = b.find("PARENT")) hang_under(st, o, *parent, true);
        std::string wrong;
        EditObject(st, o, [&] { try { apply(st, *o, b.lines); } catch (const Stop& s) { wrong = s.why; } });
        if (st.ecs_bridge) {
            CoalescedEdit edit;
            edit.entity_id = o->GetId();
            edit.before = components;
            edit.after  = component_state(*st.ecs_bridge, *o);
            if (edit.before != edit.after) {
                st.editor_scene->MarkModified();
                PushComponentEditCommand(st, std::move(edit));
            }
        }
        if (!wrong.empty()) throw Stop{wrong};
        std::string lines = what_changed(ObjectChange::between(before, ObjectState::of(*o)));
        for (const Line& l : b.lines)
            if (is_gameplay(l.key) || l.key == "PARENT" || l.key == "ADD" || l.key == "REMOVE") lines += "  " + l.key + "=" + l.value + "\n";
        said += name + (lines.empty() ? " is so already\n" : "\n" + lines);
    }
}

void make_block(EditorState& st, const Block& b, std::string& said) {
    const auto scene = open_scene(st);
    std::string wrong, what = "Add an object";
    Object copied;
    if (b.what == Block::What::Copy) {
        const Objects from = meant(st, b.who);
        if (from.size() != 1) throw Stop{"[COPY] makes a copy of one object; " + b.who + " are " + std::to_string(from.size())};
        copied = from.front();
        what = "Copy " + copied->GetName();
    } else if (b.what == Block::What::Prefab) {
        what = "Place " + b.who.substr(b.who.find_last_of("/\\") + 1);
    } else if (const std::string* name = b.find("NAME")) what = "Add " + *name;

    const auto make = [&] {
        try {
            Objects on_top;
            if (copied) {
                on_top = copy_beside(scene, {copied}, 1, st.ecs_bridge);
            } else if (b.what == Block::What::Prefab) {
                std::string why;
                const Object root = SceneSerializer::LoadPrefab(b.who, scene, st.ecs_bridge, nullptr, &why);
                if (!root) throw Stop{"the prefab " + b.who + " cannot be placed: " + why};
                root->GetTransform()->SetLocalPosition(root->GetTransform()->GetLocalPosition() + st.world_streaming.total_shift());
                on_top = {root};
            } else {
                on_top = {scene->CreateEntity("Object")};
                // Solid, as the shapes of + Add Entity are, unless the lines say what it is to be.
                if (const std::string* shape = b.find("SHAPE");
                    shape && std::none_of(b.lines.begin(), b.lines.end(), [](const Line& l) { return l.key.starts_with("COLLIDER_"); })) {
                    using scene::ColliderShape;
                    const auto solid = on_top.front()->AddComponent<scene::ColliderComponent>(
                        *shape == "sphere" ? ColliderShape::Sphere : *shape == "capsule" ? ColliderShape::Capsule : *shape == "cylinder" ? ColliderShape::Cylinder : ColliderShape::Box);
                    if (*shape == "plane") solid->SetHalfExtents(glm::vec3(0.5f, 0.05f, 0.5f));
                }
            }
            if (on_top.empty()) throw Stop{"nothing came of it"};
            if (const std::string* parent = b.find("PARENT")) hang_under(st, on_top.front(), *parent, false);
            apply(st, *on_top.front(), b.lines);
        } catch (const Stop& s) { wrong = s.why; }
    };
    const auto made = AddObjects(st, scene, what, make, /*select=*/false);
    if (!wrong.empty()) throw Stop{wrong};
    if (made.empty()) throw Stop{"nothing came of it"};
    said += "made " + called(*made.front()) + " at " + vec(place_of(st, *made.front())) +
            (made.size() > 1 ? ", with " + std::to_string(made.size() - 1) + " below it" : "") + "\n";
}

void scene_block(EditorState& st, const Block& b, std::string& said) {
    const auto scene = open_scene(st);
    const Settings had = settings_of(SceneSerializer::WriteEnvironment(*scene));
    FieldChanges changes;
    for (const Line& l : b.lines) {
        const std::string* was = find(had, l.key);
        if (!was) throw Stop{"the scene has no setting " + l.key + ". `show scene` lists those it has"};
        changes.push_back({l.key, l.key + "=" + *was + "\n", l.key + "=" + l.value + "\n"});
    }
    if (changes.empty()) throw Stop{"what is to be set? KEY=value comes in the lines below"};
    const std::string before = SceneSerializer::WriteEnvironment(*scene);
    EditScene(st, [&] { SceneSerializer::ChangeEnvironment(*scene, changes, true); });
    ObjectChange c;
    c.fields = changed_fields(before, SceneSerializer::WriteEnvironment(*scene));
    said += "the scene" + (c.fields.empty() ? std::string(" is so already\n") : "\n" + what_changed(c));
}

}  // namespace

std::string called(const scene::Entity& o) { return "#" + std::to_string(o.GetId()) + " \"" + o.GetName() + "\""; }

Object object_called(EditorState& st, const std::string& given, std::string& why) {
    const auto scene = open_scene(st);
    std::string name = trimmed(given);
    if (name.size() >= 2 && name.front() == '"' && name.back() == '"') name = name.substr(1, name.size() - 2);
    if (!scene || name.empty()) { why = "no object is named"; return nullptr; }
    const auto digits = [&] { return name.size() > 1 && name.size() < 21 && name.find_first_not_of("0123456789", 1) == std::string::npos; };
    if (name[0] == '#' && digits()) {
        const auto o = FindEntityById(scene, static_cast<std::uint32_t>(std::strtoul(name.c_str() + 1, nullptr, 10)));
        if (!o) why = "there is no object " + name + " (any more)";
        return o;
    }
    if (name[0] == 'x' && digits())
        if (const auto o = scene->GetEntityByPermanentId(gws::assets::read_permanent_id(name))) return o;
    Object one;
    std::string all;
    int n = 0;
    for (const Object& o : scene->GetEntities()) {
        if (!o || o->GetName() != name) continue;
        one = o;
        if (++n <= 8) all += " #" + std::to_string(o->GetId());
    }
    if (n == 1) return one;
    why = n == 0 ? "there is no object \"" + name + "\"" : std::to_string(n) + " objects are called \"" + name + "\":" + all + (n > 8 ? " ..." : "");
    return nullptr;
}

std::string find_objects(EditorState& st, const std::vector<std::string>& words, bool& ok) try {
    GWS_PROFILE_ZONE("assistant.find");
    const Filter f = filter_of(words);
    const Objects all = found(st, f);
    std::string out = std::to_string(all.size()) + (all.size() == 1 ? " object" : " objects") + (all.size() > f.limit ? ", the first " + std::to_string(f.limit) + ":" : "") + "\n";
    for (std::size_t i = 0; i < all.size() && i < f.limit; ++i) {
        const scene::Entity& o = *all[i];
        out += called(o) + " at " + vec(place_of(st, o));
        std::string parts;
        for (const auto& p : parts_of(st, o)) parts += (parts.empty() ? "" : ", ") + p;
        if (!parts.empty()) out += " [" + parts + "]";
        if (!model_of(o).empty()) out += " model " + model_of(o);
        if (const Object p = o.GetParent()) out += " under #" + std::to_string(p->GetId());
        if (!o.IsActive()) out += " (switched off)";
        out += "\n";
    }
    ok = true;
    return out;
} catch (const Stop& s) {
    ok = false;
    return s.why + "\n";
}

std::string show_object(EditorState& st, const scene::Entity& o, bool all) {
    static const std::set<std::pair<std::string, std::string>> plain = [] {
        scene::Scene none("none");
        const auto s = settings_of(SceneSerializer::WriteSettings(*none.CreateEntity("")));
        return std::set<std::pair<std::string, std::string>>(s.begin(), s.end());
    }();
    std::string out = "; " + called(o);
    if (o.GetPermanentId()) out += ", in the file " + gws::assets::permanent_id_text(o.GetPermanentId());
    const glm::vec3 turn = glm::degrees(glm::eulerAngles(o.GetTransform()->GetLocalRotation()));
    out += "\n; in the world AT=" + vec(place_of(st, o)) + "  TURN=" + vec(turn) + "  SIZE=" + vec(o.GetTransform()->GetWorldScale()) + "\n";
    if (const Object p = o.GetParent()) out += "; under " + called(*p) + "\n";
    if (const auto& below = o.GetChildren(); !below.empty()) {
        out += "; below it:";
        for (std::size_t i = 0; i < below.size() && i < 20; ++i) out += " " + called(*below[i]);
        out += below.size() > 20 ? " and " + std::to_string(below.size() - 20) + " more\n" : "\n";
    }
    for (const auto& [key, value] : settings_of(SceneSerializer::WriteSettings(o)))
        if (all || !plain.count({key, value})) out += key + "=" + value + "\n";
    const auto at = st.ecs_bridge ? st.ecs_bridge->components_of(o) : EcsSceneBridge::Place{};
    if (!at) return out;
    for (const auto& type : ecs::authorable_components()) {
        if (!type.has(*at.world, static_cast<ecs::Entity>(at.entity))) continue;
        const std::string begin = std::string(type.name) + ".";
        bool any = false;
        for (const auto& p : object_properties()) {
            PropertyValue v;
            if (p.name.compare(0, begin.size(), begin) != 0 || !get_property(o, at.world, at.entity, p.name, v)) continue;
            const int n = v.kind == PropertyKind::Vector ? 3 : v.kind == PropertyKind::Color ? 4 : 1;
            out += p.name + "=";
            if (v.kind == PropertyKind::Text) out += v.text;
            else for (int i = 0; i < n; ++i) out += (i ? "," : "") + number(v.v[i]);
            out += "\n";
            any = true;
        }
        if (!any) out += "; it has " + std::string(type.name) + ", whose contents are only in the Inspector\n";
    }
    return out;
}

std::string show_scene(EditorState& st) {
    const auto scene = open_scene(st);
    return scene ? SceneSerializer::WriteEnvironment(*scene) : std::string();
}

std::string change_scene(EditorState& st, const std::string& text, bool& ok) {
    GWS_PROFILE_ZONE("assistant.change");
    ok = false;
    if (!open_scene(st)) return "no scene is open\n";
    std::vector<Block> blocks;
    if (const std::string wrong = blocks_of(text, blocks); !wrong.empty()) return wrong + "\n";
    std::string said;
    int at = 0;
    st.undo_redo_manager.BeginGroup();
    try {
        for (const Block& b : blocks) {
            at = b.at;
            switch (b.what) {
                case Block::What::Set:    set_block(st, b, said); break;
                case Block::What::Scene:  scene_block(st, b, said); break;
                case Block::What::Delete: {
                    const Objects gone = meant(st, b.who);
                    for (const Object& o : gone) said += "deleted " + called(*o) + "\n";
                    DeleteObjects(st, open_scene(st), gone);
                    break;
                }
                default: make_block(st, b, said); break;
            }
        }
    } catch (const Stop& s) {
        st.undo_redo_manager.CancelGroup();
        return "nothing was changed. The block in line " + std::to_string(at) + ": " + s.why + "\n";
    }
    st.undo_redo_manager.EndGroup([](const std::vector<std::string>& steps) {
        return kStep + steps.front() + (steps.size() > 1 ? " and " + std::to_string(steps.size() - 1) + " more" : "");
    });
    ok = true;
    if (st.scene_playback_manager && st.scene_playback_manager->IsPlaying()) said += "The game is running: Stop takes back where things are, and what was made.\n";
    return said;
}

float ground_at(EditorState& st, float x, float z) {
    const auto scene = open_scene(st);
    const glm::vec3 shift = st.world_streaming.total_shift();
    constexpr float kHigh = 20000.0f;
    const float down = GroundHit(scene, glm::vec3(x, kHigh, z) + shift, {0.0f, -1.0f, 0.0f}, 2.0f * kHigh);
    return down < 0.0f ? 0.0f : kHigh - down;
}

}  // namespace schizo::editor::assistant
