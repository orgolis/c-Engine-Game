#include "scene_draws.h"

#include "ecs_bridge.h"
#include "scene.h"
#include "scene_render_bridge.h"
#include "terrain_component.h"
#include "terrain_materials.h"
#include "terrain_meshes.h"

#include "jobs/job_system.h"
#include "profiler/live_switches.h"
#include "profiler/profiler.h"

#include <spdlog/spdlog.h>

#include <glm/gtc/matrix_inverse.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace schizo::editor {

using gws::renderer::gpu::DrawItem;
namespace sc = schizo::scene;

struct SceneDraws::Known {
    enum Kind : uint8_t { Nothing, Terrain, Model, Shape };

    // (What every frame reads comes first.)
    Kind          kind      = Nothing;
    sc::AlphaMode alpha     = sc::AlphaMode::Opaque;
    bool          looked    = false;      // false: nothing below is known yet
    bool          is_new    = false;      // its model and material have to be found
    bool          has_place = false;      // from the ECS; else the object is asked, in every frame
    bool          replaces  = false;      // the material is for a model as well
    bool          clear     = false;      // light goes through the material
    uint32_t      solid = 0, through = 0; // where its draws begin in the lists. A terrain's: between which ones
    uint32_t      draws = 0, see = 0;     // how many it has, and how many of them are seen through
    uint32_t      all = 0, all_see = 0;   // the same when it is near enough to be seen
    float         limit = 0.0f;           // seen up to there; 0: from everywhere
    bool          away  = false;          // farther off than that

    const sc::MeshRendererComponent* renderer = nullptr;     // the object owns it
    gws::renderer::gpu::Mesh*        shape    = nullptr;     // a cube, a sphere ...
    const AssetMeshCache::Model*     model    = nullptr;
    MaterialGpuCache::Held           material;               // for all of it. A model may have its own instead
    const MaterialAssetCache::File*  file     = nullptr;     // the .mat it is from
    uint64_t                         version  = 0;           // of that file
    uint64_t                         hash     = 0;           // of a material of the object's own; 0: from a file
    glm::mat4                        place{1.0f};
    glm::mat4                        before{1.0f};           // where it was in the list before, if it stands elsewhere now
    bool                             placed = false;         // `place` was in the list before
    bool                             went   = false;         // from `before` to `place`
    uint32_t                         moved  = 0;             // DrawItem::moved

    void go(const glm::mat4& to) {
        if (placed && !went && to != place) { before = place; went = true; }
        place  = to;
        placed = true;
    }
    struct Instead {                                         // a model's material, and what is drawn in its place
        const gws::renderer::gpu::Material* its = nullptr;
        MaterialGpuCache::Held              material;
        bool                                see = false;     // is seen through
    };
    std::vector<Instead>             instead;                // the object's MeshRendererComponent::SlotMaterials
    const Instead* in_place_of(const gws::renderer::gpu::Material* m) const {
        for (const Instead& i : instead) if (i.its == m) return &i;
        return nullptr;
    }
    std::vector<DrawItem>            pieces;                 // a terrain's draws. `draws` does not count them

    /// True when it is not what it was: the lists have to be laid out anew.
    bool count(uint32_t n_draws, uint32_t n_see) {
        all     = n_draws;
        all_see = n_see;
        return show(!away);
    }
    bool show(bool near_enough) {
        away = !near_enough;
        const uint32_t n = away ? 0 : all, s = away ? 0 : all_see;
        const bool other = draws != n || see != s;
        draws = n;
        see   = s;
        return other;
    }
};

namespace {
constexpr size_t kPart = 512;             // objects for one thread at a time
/// Fewer than this and one thread is done before the others have begun.
constexpr size_t kSpreadFrom = 1024;

template <typename F>
void spread(size_t n, size_t grain, const F& range) {
    auto& js = gws::jobs::JobSystem::instance();
    if (js.initialized() && n * grain >= kSpreadFrom)
        js.parallel_for(0, n, [&range](size_t from, size_t to) { for (size_t i = from; i < to; ++i) range(i); }, 1);
    else
        for (size_t i = 0; i < n; ++i) range(i);
}

size_t parts_of(size_t n) { return (n + kPart - 1) / kPart; }

void copy(const DrawItem* from, size_t n, DrawItem* to) {
    spread(parts_of(n), kPart, [=](size_t p) {
        const size_t first = p * kPart, last = std::min(n, first + kPart);
        std::copy(from + first, from + last, to + first);
    });
}
}  // namespace

SceneDraws::SceneDraws(bool guest) : guest_(guest) {}
SceneDraws::~SceneDraws() = default;

void SceneDraws::forget() {
    known_.clear();
    at_.clear();
    of_.clear();
    free_.clear();
    changed_.clear();
    strays_.clear();
    terrains_.clear();
    limits_.clear();
    moving_.clear();
    solid_.clear();
    through_.clear();
    scene_  = nullptr;
    ecs_    = nullptr;
    looked_ = 0;
    again_  = false;
}

void SceneDraws::clear() {
    forget();
    twin_.reset();
}

/// at_ and of_ for the scene as it is now: what is still there keeps what is known of it, whatever
/// came and went before it. True when they are not what they were.
bool SceneDraws::line_up(const Entities& ents) {
    const size_t n = ents.size(), was = of_.size();
    size_t i = 0;
    while (i < n && i < was && of_[i] == ents[i].get()) ++i;
    if (i == n && n == was) return false;

    next_at_.assign(at_.begin(), at_.begin() + static_cast<std::ptrdiff_t>(i));
    next_of_.assign(of_.begin(), of_.begin() + static_cast<std::ptrdiff_t>(i));
    size_t j = i;                                  // the first of the old ones that is not dealt with
    const auto gone = [&](size_t until) {
        for (; j < until; ++j) { known_[at_[j]] = Known{}; free_.push_back(at_[j]); }
    };
    constexpr size_t kAhead = 256;                 // that many may have gone in one place
    for (; i < n; ++i) {
        const sc::Entity* e = ents[i].get();
        size_t k = j;
        const size_t end = std::min(was, j + kAhead);
        while (k < end && of_[k] != e) ++k;
        if (k < end) {
            gone(k);
            next_at_.push_back(at_[j++]);
        } else {
            if (free_.empty()) { free_.push_back(static_cast<uint32_t>(known_.size())); known_.emplace_back(); }
            next_at_.push_back(free_.back());
            free_.pop_back();
        }
        next_of_.push_back(e);
    }
    gone(was);
    at_.swap(next_at_);
    of_.swap(next_of_);
    return true;
}

/// What the object says itself, or only where it is. Only reads, and only the object: from any thread.
void SceneDraws::look(const sc::Entity* e, const From& from, bool only_place, Known& k) const {
    if (!only_place) {
        k.looked    = true;
        k.is_new    = true;
        k.kind      = Known::Nothing;
        k.limit     = 0.0f;
        k.has_place = true;
        if (!e || !e->IsActiveInHierarchy()) { k.placed = false; return; }

        const auto mr = e->GetComponent<sc::MeshRendererComponent>();
        k.renderer = mr.get();
        k.alpha    = mr ? mr->GetAlphaMode() : sc::AlphaMode::Opaque;
        k.replaces = mr && mr->GetOverrideAssetMaterial();
        k.shape    = mr ? from.shapes.get(mr->GetMeshType()) : nullptr;
        // A material from a file is found later: that may have to read it.
        k.hash     = mr && !mr->HasMaterial() ? resolve_entity_material(mr.get(), nullptr).content_hash() : 0;
        if (e->GetComponent<sc::TerrainComponent>())        k.kind = Known::Terrain;
        else if (!e->GetMeshComponent()->mesh_path.empty()) k.kind = Known::Model;
        else if (k.shape)                                   k.kind = Known::Shape;
        k.limit    = mr && (k.kind == Known::Model || k.kind == Known::Shape) ? mr->GetMaxViewDistance() : 0.0f;
    }
    if (k.kind == Known::Nothing) { k.placed = false; return; }      // nobody asks where nothing is

    // Its place from the ECS, which has worked it out for this frame already. Not from the
    // object: asking that fills in what is kept of its parents, and two threads must not.
    const glm::mat4* at = from.ecs ? from.ecs->world_matrix(e->GetTransform()) : nullptr;
    k.has_place = at != nullptr;
    if (at) k.go(*at);
}

/// moves_, from the objects that went elsewhere in this frame.
void SceneDraws::list_moves() {
    moves_.resize(1);
    moving_.clear();
    for (const uint32_t i : changed_) {
        Known& k = known_[at_[i]];
        if (!std::exchange(k.went, false) || k.draws == 0) continue;
        // One that is flat has no way back from its place.
        const glm::mat4 way = k.before * glm::affineInverse(k.place);
        if (!std::isfinite(glm::dot(way[0] + way[1] + way[2] + way[3], glm::vec4(1.0f)))) continue;
        k.moved = static_cast<uint32_t>(moves_.size());
        moves_.push_back(way);
        moving_.push_back(i);
    }
}

/// look() at every object that changed since the last time, into changed_. And strays_ and terrains_.
void SceneDraws::look_at_changed(const Entities& ents, const From& from) {
    const size_t n = ents.size();
    const uint64_t since = looked_;
    parts_.resize(parts_of(n));
    spread(parts_.size(), kPart, [&](size_t p) {
        Part& part = parts_[p];
        part.changed.clear();
        part.strays.clear();
        part.terrains.clear();
        for (size_t i = p * kPart, last = std::min(n, i + kPart); i < last; ++i) {
            Known& k = known_[at_[i]];
            const sc::Entity* e = ents[i].get();
            const auto moved = [&] {
                const auto* tf = e->GetTransform();
                return !k.has_place || tf->ChangeStamp() >= since || tf->WorldStamp() >= since;
            };
            const bool other = !k.looked || (e && e->ContentStamp() >= since);
            if (other || (e && moved())) {
                look(e, from, /*only_place=*/!other, k);
                part.changed.push_back(static_cast<uint32_t>(i));
            }
            if (!k.has_place)              part.strays.push_back(static_cast<uint32_t>(i));
            if (k.kind == Known::Terrain) part.terrains.push_back(static_cast<uint32_t>(i));
        }
    });
    strays_.clear();
    terrains_.clear();
    for (const Part& part : parts_) {
        changed_.insert(changed_.end(), part.changed.begin(), part.changed.end());
        strays_.insert(strays_.end(), part.strays.begin(), part.strays.end());
        terrains_.insert(terrains_.end(), part.terrains.begin(), part.terrains.end());
    }
}

/// Its model and its material, as far as they are needed and there. True when it has another
/// number of draws than before.
bool SceneDraws::find(const sc::Entity& e, const From& from, Known& k) {
    if (std::exchange(k.is_new, false)) {
        k.model    = nullptr;
        k.material = {};
        k.file     = nullptr;
        k.instead.clear();
        k.pieces.clear();
    }
    if (k.kind == Known::Nothing || k.kind == Known::Terrain) return k.count(0, 0);
    if (k.kind == Known::Model && (!k.model || k.model->wanted()))
        k.model = &from.models.model(e.GetMeshComponent()->mesh_path, from.device, from.pool, from.textures);

    // An imported model has materials of its own, and they are usually why it looks right. The
    // object's own takes their place only when it says so. When its file cannot be read, its shape is
    // seen, and nothing while it is on its way.
    const bool here = k.model && k.model->scene;
    const bool none = k.model && k.model->coming();
    const bool own  = k.renderer && (here ? k.replaces : !none && k.shape);
    if (!own) {
        k.material = {};
        k.file     = nullptr;
    } else if (!k.material || (k.file && k.file->version != k.version)) {
        k.file     = nullptr;
        k.material = k.hash ? from.materials.hold(k.hash) : MaterialGpuCache::Held{};
        if (!k.material) {
            if (k.renderer->HasMaterial()) {
                k.file    = &from.files.file(k.renderer->GetMaterialPath());
                k.version = k.file->version;
            }
            k.material = from.materials.hold(resolve_entity_material(k.renderer, &from.files), from.pool, from.textures);
        }
        again_ |= !k.material;
        // A transmissive material refracts what is behind it: it is drawn with what is seen through.
        k.clear = k.material && k.material->params().transmission.x > 0.0f;
    }

    const bool blend = k.alpha == sc::AlphaMode::Blend;
    k.instead.clear();
    if (here) {
        const auto draws = static_cast<uint32_t>(k.model->through.size());
        const bool one   = own && k.material;
        if (!own && k.renderer && !k.renderer->GetSlotMaterials().empty()) {
            const auto& model = *k.model->scene;
            for (size_t m = 0; m < model.materials.size() && m < model.material_names.size(); ++m) {
                const std::string& path = k.renderer->GetSlotMaterial(model.material_names[m]);
                const auto* desc = path.empty() ? nullptr : from.files.get(path);
                if (!desc) continue;      // (one that cannot be read: the model's own)
                Known::Instead i{model.materials[m].get(), from.materials.hold(*desc, from.pool, from.textures), false};
                if (!i.material) { again_ = true; continue; }
                i.see = desc->alpha_mode == gws::assets::MaterialAlphaMode::Blend || i.material->params().transmission.x > 0.0f;
                k.instead.push_back(std::move(i));
            }
            if (!k.instead.empty()) {
                uint32_t see = 0;
                const auto& items = model.draw_items;
                for (size_t j = 0; j < items.size(); ++j) {
                    const auto* i = k.in_place_of(items[j].material);
                    see += blend || (i ? i->see : k.model->through[j] != 0) ? 1 : 0;
                }
                return k.count(draws, see);
            }
        }
        return k.count(draws, blend || (one && k.clear) ? draws : one ? k.model->n_blend : k.model->n_through);
    }
    return k.shape && k.material && !none ? k.count(1, blend || k.clear ? 1 : 0) : k.count(0, 0);
}

bool SceneDraws::Limit::away(const glm::vec3& eye) const {
    const glm::vec3 to = glm::max(glm::max(min - eye, eye - max), glm::vec3(0.0f));      // to the nearest point of the box
    return glm::dot(to, to) > distance * distance;
}

/// Who is too far off to be seen. `anew`: the objects have other places in the scene, or other
/// draws, than the last time. True when somebody has come or gone.
bool SceneDraws::measure(const Entities& ents, const From& from, bool anew) {
    bool other = false;
    const auto of = [&](uint32_t i) {
        const Known& k = known_[at_[i]];
        const auto box = (k.model && k.model->scene ? k.model->box : k.shape ? k.shape->bounding_box() : gws::renderer::gpu::AABB{}).transform(k.place);
        return Limit{box.min, box.max, k.limit, i};
    };
    bool all = anew && !limits_.empty();
    for (const uint32_t i : changed_) {
        Known& k = known_[at_[i]];
        if (k.limit <= 0.0f && k.away) other |= k.show(true);
        const auto at = std::lower_bound(limits_.begin(), limits_.end(), i, [](const Limit& l, uint32_t n) { return l.which < n; });
        const bool there = at != limits_.end() && at->which == i;
        if (there != (k.limit > 0.0f)) all = true;
        else if (there) *at = of(i);
    }
    if (all) {
        limits_.clear();
        for (uint32_t i = 0; i < ents.size(); ++i)
            if (known_[at_[i]].limit > 0.0f) limits_.push_back(of(i));
    }
    for (const Limit& l : limits_) {
        Known& k = known_[at_[l.which]];
        if (const bool away = l.away(from.eye); away != k.away) other |= k.show(!away);
    }
    return other;
}

/// Who shows which model, and where: the models come near first (AssetMeshCache::users).
void SceneDraws::tell_users(const Entities& ents, const From& from) {
    std::vector<AssetMeshCache::User> all(ents.size());
    spread(parts_of(ents.size()), kPart, [&](size_t p) {
        for (size_t i = p * kPart, last = std::min(ents.size(), i + kPart); i < last; ++i) {
            const Known& k = known_[at_[i]];
            if (k.kind == Known::Model && k.model) {
                all[i] = {k.model, k.model->box.transform(k.place), false};
            } else if (k.kind == Known::Nothing && ents[i]) {
                const sc::Entity&  e    = *ents[i];      // (only looked at: it does not count as changed)
                const std::string& path = e.GetMeshComponent()->mesh_path;      // switched off
                if (!path.empty()) all[i] = {from.models.known(path), {}, true};
            }
        }
    });
    if (beside_)
        for (const Known& k : beside_->known_)
            if (k.kind == Known::Model && k.model) all.push_back({k.model, k.model->box.transform(beside_at_ * k.place), false});
    from.models.users(all, scene_);
}

/// A terrain's pieces (terrain_meshes.h), as they are now.
void SceneDraws::ground(const sc::Entity& e, const From& from, Known& k) {
    k.pieces.clear();
    const auto& pieces = from.terrains.of(e.GetId());
    if (pieces.empty()) return;

    // Without a terrain material (terrain_materials.h) the ground is drawn plain green, by the
    // ordinary scene pipeline: it is there, throws a shadow and can be walked on, which is
    // better than no ground.
    const TerrainMaterials::Look look = from.terrain_materials.of(e.GetId());
    const gws::renderer::gpu::Material* plain = look.plain;
    if (!plain) {
        if (!k.material) {
            gws::assets::MaterialDesc green;
            green.name       = "Terrain (fallback)";
            green.base_color = glm::vec4(0.42f, 0.48f, 0.34f, 1.0f);
            green.roughness  = 0.95f;
            k.material = from.materials.hold(green, from.pool, from.textures);
        }
        plain = k.material.get();
    }
    if (!plain) return;
    for (const gws::renderer::gpu::Mesh* piece : pieces) {
        DrawItem d;
        d.mesh             = piece;
        d.material         = plain;
        d.terrain_material = look.ground;
        d.model            = k.place;
        d.is_terrain       = look.ground != nullptr;
        k.pieces.push_back(d);
    }
}

/// Its draws, where its place in the lists is. Other threads may do the same for other objects.
void SceneDraws::put(const Known& k) {
    if (k.draws == 0) return;
    DrawItem* s = solid_.data() + k.solid;
    DrawItem* t = through_.data() + k.through;
    const bool blend = k.alpha == sc::AlphaMode::Blend;
    if (k.model && k.model->scene) {
        const bool one = k.replaces && k.material;
        const auto& items = k.model->scene->draw_items;
        for (size_t j = 0; j < items.size(); ++j) {
            const Known::Instead* instead = k.instead.empty() ? nullptr : k.in_place_of(items[j].material);
            const bool see = blend || (one ? k.clear || items[j].is_blend : instead ? instead->see : k.model->through[j] != 0);
            DrawItem& d = see ? *t++ : *s++;
            d          = items[j];
            d.model    = k.place * items[j].model;
            d.is_blend = see;
            d.moved    = k.moved;
            if (one) d.material = k.material.get();
            else if (instead) d.material = instead->material.get();
        }
        return;
    }
    const bool see = blend || k.clear;
    DrawItem& d = see ? *t : *s;
    d          = DrawItem{};
    d.mesh     = k.shape;
    d.material = k.material.get();
    d.model    = k.place;
    d.is_blend = see;
    d.moved    = k.moved;
}

/// Every object's draws, one after the other.
void SceneDraws::put_all() {
    const size_t n = at_.size();
    parts_.resize(parts_of(n));
    spread(parts_.size(), kPart, [&](size_t p) {
        Part& part = parts_[p];
        part.solid = part.through = 0;
        for (size_t i = p * kPart, last = std::min(n, i + kPart); i < last; ++i) {
            const Known& k = known_[at_[i]];
            part.solid   += k.draws - k.see;
            part.through += k.see;
        }
    });
    uint32_t solid = 0, through = 0;
    for (Part& part : parts_) {      // from how many there are to where they begin
        solid   += std::exchange(part.solid, solid);
        through += std::exchange(part.through, through);
    }
    solid_.resize(solid);
    through_.resize(through);
    spread(parts_.size(), kPart, [&](size_t p) {
        uint32_t s = parts_[p].solid, t = parts_[p].through;
        for (size_t i = p * kPart, last = std::min(n, i + kPart); i < last; ++i) {
            Known& k = known_[at_[i]];
            k.solid   = s;
            k.through = t;
            s += k.draws - k.see;
            t += k.see;
            put(k);
        }
    });
}

void SceneDraws::make(const sc::Scene& scene, const From& from, bool full) {
    const auto& ents = scene.GetEntities();
    if (full || scene_ != &scene || ecs_ != from.ecs || models_epoch_ != from.models.epoch() || files_epoch_ != from.files.epoch()) {
        forget();
        scene_        = &scene;
        ecs_          = from.ecs;
        models_epoch_ = from.models.epoch();
        files_epoch_  = from.files.epoch();
    }

    bool lay_out = false;      // the draws have other places in the lists than before
    changed_.clear();
    // Who moved in the frame before stands still now, as far as is known.
    for (const uint32_t i : moving_) known_[at_[i]].moved = 0;
    const std::vector<uint32_t> stopped = std::exchange(moving_, {});
    {
        GWS_PROFILE_ZONE("draw.classify");
        lay_out = line_up(ents);
        // Before looking: what changes while it looks is looked at the next time.
        const uint64_t now = sc::Transform::ChangeStampCounter();
        if (lay_out || now != looked_ || !strays_.empty()) look_at_changed(ents, from);      // else nothing has changed at all
        looked_ = now;
    }
    {
        GWS_PROFILE_ZONE("draw.find");
        const uint64_t models = from.models.changes(), files = from.files.changes();
        if (files != files_ || again_) {      // a .mat changed: everybody asks again
            changed_.resize(ents.size());
            for (size_t i = 0; i < changed_.size(); ++i) changed_[i] = static_cast<uint32_t>(i);
        } else if (models != models_) {       // models came or went: those that show one of them
            again_too_.clear();
            for (uint32_t i = 0; i < ents.size(); ++i)
                if (const Known& k = known_[at_[i]]; k.kind == Known::Model && k.model && k.model->changed() > models_) again_too_.push_back(i);
            if (!again_too_.empty()) {
                changed_.insert(changed_.end(), again_too_.begin(), again_too_.end());
                std::sort(changed_.begin(), changed_.end());
                changed_.erase(std::unique(changed_.begin(), changed_.end()), changed_.end());
            }
        }
        models_ = models;
        files_  = files;
        again_  = false;
        for (const uint32_t i : changed_)
            if (ents[i]) lay_out |= find(*ents[i], from, known_[at_[i]]);
        for (const uint32_t i : strays_)   known_[at_[i]].go(ents[i]->GetTransform()->GetWorldMatrix());
        lay_out |= measure(ents, from, lay_out);
        list_moves();
        for (const uint32_t i : terrains_) ground(*ents[i], from, known_[at_[i]]);
    }
    {
        GWS_PROFILE_ZONE("draw.emit");
        if (lay_out) {
            put_all();
            return;
        }
        for (const uint32_t i : stopped)
            if (known_[at_[i]].moved == 0) put(known_[at_[i]]);
        spread(parts_of(changed_.size()), kPart, [&](size_t p) {      // (strays are always among them)
            for (size_t c = p * kPart, last = std::min(changed_.size(), c + kPart); c < last; ++c) put(known_[at_[changed_[c]]]);
        });
    }
}

/// The kept lists, with the terrains in between where they are in the scene.
void SceneDraws::hand_over(std::vector<DrawItem>& solid, std::vector<DrawItem>& through) const {
    size_t pieces = 0;
    for (const uint32_t i : terrains_) pieces += known_[at_[i]].pieces.size();
    solid.resize(solid_.size() + pieces);
    size_t done = 0;
    DrawItem* to = solid.data();
    for (const uint32_t i : terrains_) {
        const Known& k = known_[at_[i]];
        copy(solid_.data() + done, k.solid - done, to);
        to   = std::copy(k.pieces.begin(), k.pieces.end(), to + (k.solid - done));
        done = k.solid;
    }
    copy(solid_.data() + done, solid_.size() - done, to);
    through.resize(through_.size());
    copy(through_.data(), through_.size(), through.data());
}

void SceneDraws::build(const std::shared_ptr<sc::Scene>& scene, const From& from, std::vector<DrawItem>& solid, std::vector<DrawItem>& through) {
    if (!scene) {
        clear();
        solid.clear();
        through.clear();
        return;
    }
    make(*scene, from, ::gws::live::on(::gws::live::DrawFull));
    if (!guest_ && from.models.ask_for_users(scene_)) tell_users(scene->GetEntities(), from);
    {
        GWS_PROFILE_ZONE("draw.copy");      // (the renderer sorts and adds to what it gets)
        hand_over(solid, through);
    }
    if (!::gws::live::on(::gws::live::DrawVerify)) { twin_.reset(); return; }

    if (!twin_) twin_ = std::make_unique<SceneDraws>();
    std::vector<DrawItem> want_solid, want_through;
    twin_->make(*scene, from, /*full=*/true);
    twin_->hand_over(want_solid, want_through);
    const auto same = [](const DrawItem& a, const DrawItem& b) {
        return a.mesh == b.mesh && a.material == b.material && a.model == b.model && a.submesh_index == b.submesh_index && a.is_blend == b.is_blend &&
               a.use_graph_material == b.use_graph_material && a.is_terrain == b.is_terrain && a.terrain_material == b.terrain_material &&
               a.casts_shadow == b.casts_shadow && a.no_near_clip == b.no_near_clip;
    };
    const auto check = [&](const char* list, const std::vector<DrawItem>& is, const std::vector<DrawItem>& want) {
        size_t differ = is.size() > want.size() ? is.size() - want.size() : want.size() - is.size();
        for (size_t i = 0; i < std::min(is.size(), want.size()); ++i) differ += same(is[i], want[i]) ? 0 : 1;
        if (differ) spdlog::warn("[draw] verify: {} of {} draws ({}) are not what a new look at the scene gives", differ, want.size(), list);
    };
    check("solid", solid, want_solid);
    check("seen through", through, want_through);
}

}  // namespace schizo::editor
