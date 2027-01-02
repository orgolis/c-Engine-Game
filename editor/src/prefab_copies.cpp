#include "prefab_copies.h"

#include "component_inspector.h"
#include "ecs_bridge.h"
#include "edit_together.h"
#include "entity.h"
#include "field_edits.h"
#include "object_edits.h"
#include "prefab_part.h"
#include "save_files.h"           // disk_path
#include "scene.h"
#include "scene_serializer.h"
#include "transform.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <string_view>
#include <system_error>
#include <unordered_set>

namespace schizo::editor {

using scene::Entity;
using scene::PrefabPart;
using scene::Scene;

namespace {

bool has(const std::vector<std::string>& list, std::string_view what) { return std::find(list.begin(), list.end(), what) != list.end(); }

/// What the one on top always has for itself.
bool placement(std::string_view key) { return key == "NAME" || key == "TRANSFORM_POS" || key == "TRANSFORM_ROT"; }

std::pair<std::uintmax_t, std::filesystem::file_time_type> file_now(const std::string& path) {
    const std::filesystem::path p = scene::disk_path(path);
    std::error_code no;
    return {std::filesystem::file_size(p, no), std::filesystem::last_write_time(p, no)};
}

std::string from_project(const std::string& file) {
    std::error_code no;
    const auto p = scene::disk_path(file);
    const auto s = (p.is_absolute() ? std::filesystem::proximate(p, no) : p).generic_u8string();
    return std::string(s.begin(), s.end());
}

void each_below(const std::shared_ptr<Entity>& o, const std::function<void(const std::shared_ptr<Entity>&)>& one) {
    one(o);
    for (const auto& c : o->GetChildren()) each_below(c, one);
}

/// What of the file's settings is different on the object.
std::vector<std::string> own_settings(const std::string& file, const std::string& its, bool top) {
    std::vector<std::string> own;
    for (const FieldChange& c : changed_fields(file, its)) {
        if (top && placement(c.key)) continue;
        if ((c.after.empty() && !says_component(its, c.key)) || (c.before.empty() && !says_component(file, c.key))) continue;
        const auto parts = changed_parts(c);
        if (parts.empty()) own.push_back(c.key);
        for (const std::size_t i : parts) own.push_back(c.key + "#" + std::to_string(i));
    }
    return own;
}

/// The change that makes them the file's, except what is its own.
FieldChanges settings_to_take(const std::string& file, const std::string& its, const std::vector<std::string>& own, bool top) {
    FieldChanges take;
    for (FieldChange& c : changed_fields(its, file)) {
        if ((top && placement(c.key)) || has(own, c.key)) continue;
        if ((c.before.empty() && !says_component(its, c.key)) || (c.after.empty() && !says_component(file, c.key))) continue;
        c.after = with_parts(c, [&](std::size_t i) { return !has(own, c.key + "#" + std::to_string(i)); });
        if (c.after != c.before) take.push_back(std::move(c));
    }
    return take;
}

std::vector<std::string> names_of(const Entity& o) {
    std::vector<std::string> names;
    for (const auto& c : o.GetComponents()) if (c) names.push_back(component_name(*c));
    return names;
}

std::vector<std::string> own_of(const PrefabVersion::Object& file, const Entity& object, bool top, ObjectGameplay* gameplay) {
    auto own = own_settings(file.settings, SceneSerializer::WriteSettings(object), top);
    const auto there = names_of(*file.object), here = names_of(object);
    for (const auto& n : here)  if (!has(there, n)) own.push_back("+" + n);
    for (const auto& n : there) if (!has(here, n))  own.push_back("-" + n);
    if (gameplay) for (auto& s : own_components(file.gameplay, component_state(gameplay->components(object)))) own.push_back(std::move(s));
    return own;
}

/// Makes `to` what `from` says, except what is in `own`. True when something was different.
bool take(const PrefabVersion::Object& from, Entity& to, const std::vector<std::string>& own, bool top, EcsSceneBridge* gameplay) {
    ObjectChange change;
    Components   list = to.GetComponents();
    const auto   there = names_of(*from.object), here = names_of(to);
    std::erase_if(list, [&](const auto& c) { return c && !has(there, component_name(*c)) && !has(own, "+" + component_name(*c)); });
    for (const auto& c : from.object->GetComponents())
        if (c && !has(here, component_name(*c)) && !has(own, "-" + component_name(*c)))
            if (auto one = copy_of_component(from.object, *c)) list.push_back(std::move(one));
    bool changed = false;
    if (list != to.GetComponents()) {
        ObjectChange{{}, to.GetComponents(), std::move(list)}.apply(to, true);
        changed = true;
    }
    change.fields = settings_to_take(from.settings, SceneSerializer::WriteSettings(to), own, top);
    if (!change.fields.empty()) {
        if (!change.apply(to, true)) spdlog::warn("Not every setting of '{}' could be taken from its prefab", to.GetName());
        changed = true;
    }
    if (gameplay)
        if (const auto state = components_to_follow(from.gameplay, component_state(*gameplay, to), own); !state.empty()) {
            apply_component_state(*gameplay, to, state);
            changed = true;
        }
    return changed;
}

std::shared_ptr<const PrefabVersion> read(const std::string& file) {
    auto v = std::make_shared<PrefabVersion>();
    v->scene = std::make_shared<Scene>("prefab");
    const auto top = SceneSerializer::OpenPrefab(file, v->scene, nullptr);
    if (!top) return nullptr;
    each_below(top, [&](const std::shared_ptr<Entity>& o) {
        const uint64_t id = o->EnsurePermanentId();
        const auto     p  = o == top ? nullptr : o->GetParent();
        const auto*    kept = o->GetKeptText();
        v->order.push_back(id);
        v->objects[id] = {o, SceneSerializer::WriteSettings(*o), kept ? component_state(kept->components) : std::vector<uint8_t>{}, p ? p->EnsurePermanentId() : 0};
    });
    v->top = top->GetPermanentId();
    return v->order.size() == v->scene->GetEntities().size() ? v : nullptr;      // several on top: placed as a group, and no copy
}

}  // namespace

std::string words_for_own(const std::string& own) {
    std::string s = own, part;
    const bool  added = !s.empty() && s[0] == '+', removed = !s.empty() && s[0] == '-';
    if (added || removed) s.erase(0, 1);
    if (!s.empty() && s[0] == '*') s.erase(0, 1);
    if (const auto at = s.find('#'); at != std::string::npos) {
        part = s.substr(at + 1);
        s.resize(at);
    }
    if (own.find('*') != std::string::npos || added || removed) return (added ? "has " : removed ? "has no " : "") + s + (part.empty() ? "" : ", " + part);
    for (char& c : s) c = c == '_' || c == '.' ? ' ' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const auto& [key, word] : {std::pair<std::string_view, std::string_view>{"transform pos", "position"}, {"transform rot", "turn"},
                                    {"transform scale", "size"}, {"mesh renderer ", "surface "}, {"npcagent ", "NPC agent "}})
        if (s.compare(0, key.size(), key) == 0) s = std::string(word) + s.substr(key.size());
    if (!part.empty()) s += own.compare(0, 10, "TRANSFORM_") == 0 && part.size() == 1 && part[0] <= '2' ? std::string(" ") + "xyz"[part[0] - '0'] : " " + part;
    return s;
}

std::shared_ptr<const PrefabVersion> PrefabCopies::version(const std::string& file) {
    const auto [at, fresh] = files_.try_emplace(file);
    if (fresh) {
        at->second.when = file_now(file);
        at->second.is   = read(file);
    }
    return at->second.is;
}

bool PrefabCopies::look() {
    bool any = false;
    for (auto& [file, f] : files_) {
        const When now = file_now(file);
        if (now == f.when) continue;
        f.when = now;
        // One that is gone, or cannot be read right now, changes nothing: its copies stay as they are.
        if (auto v = read(file)) { f.is = std::move(v); any = true; }
    }
    return any;
}

std::shared_ptr<const PrefabVersion> PrefabCopies::followed(const Entity& object) {
    const PrefabPart* part = object.GetPrefabPart();
    if (!part) return nullptr;
    return part->version ? std::static_pointer_cast<const PrefabVersion>(part->version) : version(part->file);
}

void PrefabCopies::link(const Objects& made, const std::string& path) {
    const std::string file = from_project(path);
    if (const auto at = files_.find(file); at != files_.end() && at->second.when != file_now(file)) files_.erase(at);
    const auto v = version(file);
    if (!v || v->order.size() != made.size()) return;
    // The file has its objects in this order, and so has what was made of it.
    const auto& in_file = v->scene->GetEntities();
    for (std::size_t i = 0; i < made.size(); ++i) {
        PrefabPart& part = made[i]->MakePrefabPart();
        part = {};
        part.file    = file;
        part.object  = in_file[i]->GetPermanentId();
        part.version = v;
    }
}

void PrefabCopies::unlink(const Object& top) {
    if (!top) return;
    const std::string file = top->GetPrefabPart() ? top->GetPrefabPart()->file : std::string();
    each_below(top, [&](const Object& o) { if (o->GetPrefabPart() && o->GetPrefabPart()->file == file) o->DropPrefabPart(); });
}

PrefabCopies::Object PrefabCopies::top_of(const Object& object) {
    const PrefabPart* part = object ? object->GetPrefabPart() : nullptr;
    if (!part) return nullptr;
    Object top = object;
    for (auto p = object->GetParent(); p; p = p->GetParent())
        if (const PrefabPart* its = p->GetPrefabPart(); its && its->file == part->file) top = p;
    return top;
}

std::vector<std::string> PrefabCopies::own(const Object& object, ObjectGameplay* gameplay) {
    const PrefabPart* part = object ? object->GetPrefabPart() : nullptr;
    const auto        v    = part ? followed(*object) : nullptr;
    if (!v) return part ? part->own : std::vector<std::string>{};
    const auto at = v->objects.find(part->object);
    return at == v->objects.end() ? std::vector<std::string>{} : own_of(at->second, *object, part->object == v->top, gameplay);
}

std::vector<uint64_t> PrefabCopies::gone(const Object& top) {
    const PrefabPart* part = top ? top->GetPrefabPart() : nullptr;
    const auto        v    = part ? followed(*top) : nullptr;
    if (!v) return part ? part->gone : std::vector<uint64_t>{};
    std::unordered_set<uint64_t> here;
    each_below(top, [&](const Object& o) { if (const auto* p = o->GetPrefabPart(); p && p->file == part->file) here.insert(p->object); });
    std::vector<uint64_t> out;
    for (const uint64_t id : v->order) if (!here.count(id)) out.push_back(id);
    return out;
}

PrefabCopies::Objects PrefabCopies::added(const Object& top) {
    Objects out;
    if (!top || !top->GetPrefabPart()) return out;
    const std::string& file = top->GetPrefabPart()->file;
    each_below(top, [&](const Object& o) { if (!o->GetPrefabPart() || o->GetPrefabPart()->file != file) out.push_back(o); });
    return out;
}

// These objects of the file, for a copy that does not have them.
PrefabCopies::Objects PrefabCopies::make(const std::shared_ptr<Scene>& to, const PrefabVersion& from, const std::vector<uint64_t>& which, const Object& top, EcsSceneBridge* gameplay) {
    const std::string                    file = top->GetPrefabPart()->file;
    std::unordered_map<uint64_t, Object> here;
    each_below(top, [&](const Object& o) { if (const auto* p = o->GetPrefabPart(); p && p->file == file) here[p->object] = o; });
    Objects    made;
    if (!to) return made;
    for (const uint64_t id : which) {                       // parents first, so a parent is there
        const auto at = from.objects.find(id);
        if (at == from.objects.end() || here.count(id)) continue;
        const auto parent = here.find(at->second.parent);
        if (parent == here.end()) continue;                 // what it hung on was deleted from the copy
        // Alone: what hangs below it is in the list itself, or was deleted from the copy.
        ObjectText text;
        {
            const Objects below = at->second.object->GetChildren();
            for (const auto& c : below) c->SetParent(nullptr);
            text = SceneSerializer::WriteObjects({at->second.object}, nullptr);
            for (const auto& c : below) c->SetParent(at->second.object);
        }
        Object one;
        SceneSerializer::ReadObjects(text, 1, gameplay, [&](std::vector<SceneSerializer::Objects>& copies) {
            if (copies.empty() || copies.front().empty()) return;
            one = copies.front().front();
            to->AddEntity(one);
            one->SetParent(parent->second);
        });
        if (!one) continue;
        PrefabPart& part = one->MakePrefabPart();
        part         = {};
        part.file    = file;
        part.object  = id;
        part.version = top->GetPrefabPart()->version;
        here[id]     = one;
        made.push_back(one);
    }
    return made;
}

std::size_t PrefabCopies::follow(const std::shared_ptr<Scene>& scene, EcsSceneBridge* gameplay) {
    if (!scene) return 0;
    // By the one on top: what belongs together, in the scene's order.
    Objects                                           tops;
    std::unordered_map<const Entity*, Objects>        copies;
    for (const auto& o : scene->GetEntities()) {
        const PrefabPart* part = o ? o->GetPrefabPart() : nullptr;
        if (!part) continue;
        const auto now = version(part->file);
        if (!now || part->version == now) continue;
        const Object top = top_of(o);
        auto& all = copies[top.get()];
        if (all.empty()) tops.push_back(top);
        all.push_back(o);
    }
    if (tops.empty()) return 0;
    if (gameplay) gameplay->sync_and_run(scene);      // so that it knows all of them
    std::size_t changed = 0;
    for (const Object& top : tops) {
        const std::string file = top->GetPrefabPart()->file;
        const auto        now  = version(file);
        const auto        was  = std::static_pointer_cast<const PrefabVersion>(top->GetPrefabPart()->version);      // null: the scene has just been opened
        const bool        whole = top->GetPrefabPart()->object == now->top;
        const auto        not_here = was ? gone(top) : top->GetPrefabPart()->gone;

        Objects                              old;
        std::unordered_map<uint64_t, Object> here;
        each_below(top, [&](const Object& o) { if (const auto* p = o->GetPrefabPart(); p && p->file == file) here[p->object] = o; });
        for (const Object& o : copies[top.get()]) {
            PrefabPart& part = *o->GetPrefabPart();
            const auto at = now->objects.find(part.object);
            if (at == now->objects.end()) { old.push_back(o); continue; }
            const auto own_now = part.version ? own(o, gameplay) : part.own;
            if (take(at->second, *o, own_now, part.object == now->top, gameplay)) ++changed;
            part.version = now;
        }
        if (!whole) {
            for (const Object& o : old) o->DropPrefabPart();      // torn off, and what it was a copy of is gone
            continue;
        }
        // It hangs on another one in the file now. Where it was hung on another one here, it stays.
        if (was)
            for (const auto& [id, o] : here) {
                const auto a = was->objects.find(id), b = now->objects.find(id);
                if (a == was->objects.end() || b == now->objects.end() || a->second.parent == b->second.parent) continue;
                const auto from = here.find(a->second.parent), to = here.find(b->second.parent);
                if (from != here.end() && to != here.end() && o->GetParent() == from->second && o->SetParent(to->second)) ++changed;
            }
        if (!old.empty()) {
            // What was hung below it here stays.
            for (const Object& o : old)
                for (const auto& c : Objects(o->GetChildren()))
                    if (std::find(old.begin(), old.end(), c) == old.end()) c->SetParent(top);
            changed += old.size();
            scene->RemoveEntities(old);
        }
        std::vector<uint64_t> fresh;
        for (const uint64_t id : now->order)
            if (!here.count(id) && std::find(not_here.begin(), not_here.end(), id) == not_here.end()) fresh.push_back(id);
        if (!fresh.empty()) changed += make(scene, *now, fresh, top, gameplay).size();
    }
    if (changed) spdlog::info("{} objects of {} placed prefabs follow their files", changed, tops.size());
    return changed;
}

void PrefabCopies::reset(const Object& object, const std::vector<std::string>& keep, EcsSceneBridge* gameplay) {
    const PrefabPart* part = object ? object->GetPrefabPart() : nullptr;
    const auto        v    = part ? followed(*object) : nullptr;
    if (!v) return;
    if (const auto at = v->objects.find(part->object); at != v->objects.end()) take(at->second, *object, keep, part->object == v->top, gameplay);
}

PrefabCopies::Objects PrefabCopies::bring_back(const std::shared_ptr<Scene>& scene, const Object& top, EcsSceneBridge* gameplay) {
    const auto v = top && top->GetPrefabPart() ? followed(*top) : nullptr;
    return v && scene ? make(scene, *v, gone(top), top, gameplay) : Objects{};
}

bool PrefabCopies::apply(const Object& object, const std::vector<std::string>& keep, EcsSceneBridge* gameplay, std::string* why) {
    const PrefabPart* part = object ? object->GetPrefabPart() : nullptr;
    if (!part) return false;
    const auto     stage = std::make_shared<Scene>("prefab");
    EcsSceneBridge bridge;
    bridge.sync_and_run(stage);
    const auto top = SceneSerializer::OpenPrefab(part->file, stage, &bridge, why);
    const auto to  = top ? stage->GetEntityByPermanentId(part->object) : nullptr;
    if (!to) {
        if (why && top) *why = "the object is not in the file any more";
        return false;
    }
    const PrefabVersion::Object from{object, SceneSerializer::WriteSettings(*object), gameplay ? component_state(*gameplay, *object) : std::vector<uint8_t>{}, 0};
    take(from, *to, keep, to == top, &bridge);
    return SceneSerializer::SavePrefab(part->file, top, &bridge, why);
}

bool PrefabCopies::apply_all(const Object& top, EcsSceneBridge* gameplay, std::string* why) {
    const PrefabPart* part = top ? top->GetPrefabPart() : nullptr;
    const auto        v    = part ? version(part->file) : nullptr;
    if (!v || part->object != v->top) return false;
    Objects mine;
    each_below(top, [&](const Object& o) { mine.push_back(o); });
    const auto     stage = std::make_shared<Scene>("prefab");
    EcsSceneBridge bridge;
    bridge.sync_and_run(stage);
    Objects made;
    SceneSerializer::ReadObjects(SceneSerializer::WriteObjects({top}, gameplay), 1, &bridge, [&](std::vector<SceneSerializer::Objects>& copies) {
        if (copies.empty()) return;
        made = copies.front();
        for (const auto& o : made) stage->AddEntity(o);
    });
    if (made.size() != mine.size() || made.empty()) return false;
    std::vector<uint64_t> ids;
    for (std::size_t i = 0; i < made.size(); ++i) {
        const PrefabPart* its = mine[i]->GetPrefabPart();
        made[i]->SetPermanentId(its && its->file == part->file ? its->object : 0);
        ids.push_back(made[i]->EnsurePermanentId());
    }
    const Entity& in_file = *v->objects.at(v->top).object;
    const auto&   at      = *in_file.GetTransform();
    made.front()->SetName(in_file.GetName());
    made.front()->GetTransform()->SetLocalPosition(at.GetLocalPosition());
    made.front()->GetTransform()->SetLocalRotation(at.GetLocalRotation());
    const std::string file = part->file;
    if (!SceneSerializer::SavePrefab(file, made.front(), &bridge, why)) return false;
    files_.erase(file);
    const auto now = version(file);
    for (std::size_t i = 0; i < mine.size() && now; ++i) {
        PrefabPart& p = mine[i]->MakePrefabPart();
        p.file    = file;
        p.object  = ids[i];
        p.version = now;
    }
    return now != nullptr;
}

void PrefabCopies::note(const Object& o, ObjectGameplay* gameplay) {
    PrefabPart* part = o ? o->GetPrefabPart() : nullptr;
    if (!part) return;
    auto now = own(o, gameplay);
    // Who cannot say what gameplay components it has says what it said before.
    if (!gameplay) for (const auto& s : part->own) if (s.find('*') != std::string::npos) now.push_back(s);
    part->own  = std::move(now);
    part->gone = top_of(o) == o ? gone(o) : std::vector<uint64_t>{};
}

PrefabCopies& prefab_copies() {
    static PrefabCopies all;
    return all;
}

}  // namespace schizo::editor
