#include "play_map.h"

#include "all_cores.h"
#include "ecs/gameplay_combat.h"
#include "ecs/gameplay_damage.h"
#include "ecs_bridge.h"
#include "game_texts.h"
#include "mesh_renderer_component.h"
#include "physics/jolt_physics.h"
#include "play_ui.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "terrain_component.h"
#include "ui/map_view.h"
#include "ui_text.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <utility>

namespace schizo::editor {

namespace {
constexpr float  kNumberFor = 0.9f;     // seconds a number is seen
constexpr double kTogether  = 0.12;     // what hits the same one within this counts as one hit (pellets)
constexpr double kNewsFor   = 4.0;

ImU32 shade(glm::vec3 c, float alpha = 1.0f) {
    const auto b = [](float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return hud32(b(c.r), b(c.g), b(c.b), b(alpha));
}
}  // namespace

void PlayMap::reset() {
    auto keep = std::move(make_picture);
    *this = PlayMap{};
    make_picture = std::move(keep);
    asked_notices().clear();
}

// ---- the picture --------------------------------------------------------------

void PlayMap::lay_out_area(const PlayedGame& g, const ecs::WorldMap& map, glm::vec3 middle) {
    object_ = middle;
    middle_ = glm::vec2(0.0f);
    const float wide = map.width > 0.0f ? map.width : map.depth, deep = map.depth > 0.0f ? map.depth : map.width;
    if (wide > 0.0f) {
        half_ = glm::vec2(wide, deep) * 0.5f;
    } else {
        // The whole scene: its ground, and without one everything that is seen.
        glm::vec2 low(1e9f), high(-1e9f);
        for (const bool ground : {true, false}) {
            for (const auto& o : g.scene->GetEntities()) {
                if (!o) continue;
                const glm::vec3 at = o->GetTransform()->GetWorldPosition();
                glm::vec2 half(0.0f);
                if (const auto t = o->GetComponent<scene::TerrainComponent>()) half = glm::vec2(std::as_const(*t).GetSize() * 0.5f);
                else if (!ground && o->GetComponent<scene::MeshRendererComponent>()) {
                    const glm::vec3 s = glm::abs(o->GetTransform()->GetWorldScale());
                    half = glm::vec2(glm::length(glm::vec2(s.x, s.z)) * 0.5f);
                    if (half.x > 5000.0f) continue;                       // a sky
                } else continue;
                low = glm::min(low, glm::vec2(at.x, at.z) - half);
                high = glm::max(high, glm::vec2(at.x, at.z) + half);
            }
            if (high.x > low.x) break;
        }
        if (high.x <= low.x) { low = glm::vec2(middle.x, middle.z) - 50.0f; high = low + 100.0f; }
        middle_ = (low + high) * 0.5f - glm::vec2(middle.x, middle.z);
        half_ = glm::max((high - low) * 0.5f + 2.0f, glm::vec2(5.0f));
    }
    from_ = map.from_height > 0.0f ? map.from_height : 5000.0f;
    const float longer = std::max(half_.x, half_.y);
    const int dots = longer > 500.0f ? 1024 : 512;
    w_ = std::max(16, static_cast<int>(static_cast<float>(dots) * half_.x / longer));
    h_ = std::max(16, static_cast<int>(static_cast<float>(dots) * half_.y / longer));
    dots_.assign(static_cast<size_t>(w_) * static_cast<size_t>(h_) * 4, 0);
    height_.assign(static_cast<size_t>(w_) * static_cast<size_t>(h_), -1e9f);
    row_ = 0; rows_ = 4; changed_ = 0; whole_ = false; laid_out_ = true;
}

/// What a body looks like from above: its object's colour. Its textures are not read; what has one is light stone.
glm::vec3 PlayMap::color_of(const PlayedGame& g, uint32_t body, float steep) {
    const auto [it, fresh] = colors_.try_emplace(body, 0.56f, 0.55f, 0.53f, 0.0f);
    if (fresh) {
        const uint32_t id = g.play.EntityForBody(body);
        if (const auto o = id ? g.scene->GetEntityById(id) : nullptr) {
            if (o->GetComponent<scene::TerrainComponent>()) it->second = {0.36f, 0.45f, 0.27f, 1.0f};
            else if (const auto m = o->GetComponent<scene::MeshRendererComponent>()) {
                const auto& mesh = std::as_const(*m);
                glm::vec3 c = glm::clamp(glm::vec3(mesh.GetColor()), 0.0f, 1.0f);
                if (mesh.HasMaterial() || (c.r > 0.97f && c.g > 0.97f && c.b > 0.97f)) c = {0.66f, 0.64f, 0.60f};
                it->second = glm::vec4(0.12f + 0.74f * c, 0.0f);
            }
        }
    }
    const glm::vec3 c(it->second);
    return it->second.w > 0.5f ? glm::mix(c, glm::vec3(0.46f, 0.43f, 0.38f), glm::smoothstep(0.25f, 0.6f, steep)) : c;
}

void PlayMap::draw_rows(const PlayedGame& g) {
    GWS_PROFILE_ZONE("play.map_picture");
    auto* physics = g.play.GetPhysicsWorld();
    if (!physics || !make_picture || w_ <= 0) return;
    const auto begin = std::chrono::steady_clock::now();
    const int rows = std::min(whole_ ? 1 : rows_, h_ - row_);
    const glm::vec2 corner = glm::vec2(object_.x, object_.z) + middle_ - half_;
    const glm::vec2 step = half_ * 2.0f / glm::vec2(static_cast<float>(w_), static_cast<float>(h_));
    const float top = object_.y + from_;
    std::vector<physics::RayHit> hits(static_cast<size_t>(rows) * static_cast<size_t>(w_));
    // In pieces of a row: a single row of a later pass is work for several cores too.
    constexpr int kPiece = 128;
    const int pieces = (w_ + kPiece - 1) / kPiece;
    on_all_cores(static_cast<size_t>(rows) * static_cast<size_t>(pieces), [&](std::size_t i) {
        const int r = static_cast<int>(i) / pieces, x0 = (static_cast<int>(i) % pieces) * kPiece;
        for (int x = x0; x < std::min(w_, x0 + kPiece); ++x)
            hits[static_cast<size_t>(r) * static_cast<size_t>(w_) + static_cast<size_t>(x)] = physics->raycast_static(
                glm::vec3(corner.x + (static_cast<float>(x) + 0.5f) * step.x, top, corner.y + (static_cast<float>(row_ + r) + 0.5f) * step.y),
                glm::vec3(0.0f, -1.0f, 0.0f), from_ + 5000.0f);
    });
    const glm::vec3 sun = glm::normalize(glm::vec3(-0.5f, 0.9f, -0.5f));
    const float wall = std::max(1.2f, 1.6f * std::max(step.x, step.y));       // a step as high as this is an edge
    for (int r = 0; r < rows; ++r)
        for (int x = 0; x < w_; ++x) {
            const int y = row_ + r;
            const size_t at = static_cast<size_t>(y) * static_cast<size_t>(w_) + static_cast<size_t>(x);
            const auto& hit = hits[static_cast<size_t>(r) * static_cast<size_t>(w_) + static_cast<size_t>(x)];
            glm::vec3 c(0.0f);
            bool seen = hit.hit;
            height_[at] = hit.hit ? hit.position.y : -1e9f;
            if (hit.hit) {
                c = color_of(g, hit.body, 1.0f - hit.normal.y) * (0.62f + 0.45f * std::max(0.0f, glm::dot(hit.normal, sun)));
                const float left = x > 0 ? height_[at - 1] : height_[at], up = y > 0 ? height_[at - static_cast<size_t>(w_)] : height_[at];
                if (std::abs(height_[at] - left) > wall || std::abs(height_[at] - up) > wall) c *= 0.5f;
            }
            const glm::vec3 spot = hit.hit ? hit.position + glm::vec3(0.0f, 0.05f, 0.0f)
                                           : glm::vec3(corner.x + (static_cast<float>(x) + 0.5f) * step.x, object_.y - 100.0f, corner.y + (static_cast<float>(y) + 0.5f) * step.y);
            if (const float level = g.play.WaterLevelAt(spot); level > spot.y) {
                c = glm::mix(seen ? c : glm::vec3(0.1f, 0.2f, 0.3f), glm::vec3(0.16f, 0.36f, 0.52f), std::clamp(0.45f + (level - spot.y) * 0.25f, 0.0f, 0.92f));
                seen = true;
            }
            // (Nothing at the very edge: what is beyond the map shows the outermost dots.)
            if (x == 0 || y == 0 || x == w_ - 1 || y == h_ - 1) seen = false;
            const uint8_t dot[4] = {static_cast<uint8_t>(std::clamp(c.r, 0.0f, 1.0f) * 255.0f), static_cast<uint8_t>(std::clamp(c.g, 0.0f, 1.0f) * 255.0f),
                                    static_cast<uint8_t>(std::clamp(c.b, 0.0f, 1.0f) * 255.0f), static_cast<uint8_t>(seen ? 255 : 0)};
            uint8_t* had = &dots_[at * 4];
            bool other = false;
            for (int k = 0; k < 4; ++k) other = other || std::abs(int(had[k]) - int(dot[k])) > 12;
            if (!other) continue;                                            // (waves are no news)
            std::copy(dot, dot + 4, had);
            ++changed_;
        }
    row_ += rows;
    if (!whole_) {
        const float took = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - begin).count();
        rows_ = std::clamp(static_cast<int>(static_cast<float>(rows) * std::clamp(4.0f / std::max(took, 0.01f), 0.5f, 2.0f)), 1, 48);      // 4 ms a frame until it is there
    }
    if (row_ < h_) return;
    row_ = 0;
    if (!whole_ || changed_ > 8) { if (void* p = make_picture(dots_, w_, h_)) picture_ = p; }
    whole_ = true;
    changed_ = 0;
    colors_.clear();                                                         // bodies come and go
}

// ---- a frame ------------------------------------------------------------------

void PlayMap::frame(const PlayedGame& g, PlayUi& ui, const std::string& project, const Input& in) {
    GWS_PROFILE_ZONE("play.map");
    now_ = in.now;
    auto& w = g.bridge.world();
    const auto* pl = g.play.GetPlayerEntity();
    const uint32_t pid = pl ? g.bridge.ecs_entity_id(pl->GetTransform()) : kNoEcsEntity;
    const auto player = static_cast<ecs::Entity>(pid);
    const bool there = pid != kNoEcsEntity && w.valid(player);
    const glm::vec3 me = pl ? pl->GetTransform()->GetWorldPosition() : glm::vec3(0.0f);
    player_ = {me.x, me.z};
    heading_ = ecs::map_heading(in.look);

    // The map.
    const ecs::WorldMap* map = nullptr;
    w.each<ecs::WorldMap>([&](ecs::Entity e, ecs::WorldMap& m) {
        if (map) return;
        const auto o = g.bridge.object_of(static_cast<uint32_t>(e));
        if (!o || !o->IsActiveInHierarchy()) return;
        map = &m;
        const glm::vec3 at = o->GetTransform()->GetWorldPosition();
        if (!laid_out_) lay_out_area(g, m, at);
        object_ = at;                                                        // (the world may be moved as a whole)
    });
    have_ = map != nullptr;
    const auto file = [&](const char* name) { return (std::filesystem::path(project) / "ui" / name).generic_string(); };
    const std::string big = file("map.ui"), small = file("minimap.ui");
    const bool mini = map && map->minimap && !ui.has_map(small, big);
    if (mini != ui.shown(small)) { if (mini) ui.show(small); else ui.hide(small); }
    if (in.key) { if (ui.shown(big)) ui.hide(big); else if (map && !ui.modal()) ui.show(big); }
    marks_.clear();
    if (map) {
        own_picture_ = map->picture;
        range_ = map->range;
        if (own_picture_.empty()) draw_rows(g);
        w.each<ecs::MapMarker>([&](ecs::Entity e, ecs::MapMarker& m) {
            if (e == player) return;
            const auto o = g.bridge.object_of(static_cast<uint32_t>(e));
            if (!o || !o->IsActiveInHierarchy()) return;
            const glm::vec3 p = o->GetTransform()->GetWorldPosition();
            if (m.within > 0.0f && glm::distance(p, me) > m.within) return;
            marks_.push_back({{p.x, p.z}, game_texts().shown(m.name), m.icon, {m.r, m.g, m.b}, m.at_edge});
        });
        for (const glm::vec2 click : ui.take_map_clicks()) {
            const glm::vec2 at = ecs::from_map(whole_view_, click) - glm::vec2(object_.x, object_.z);
            marked_ = !marked_ || glm::distance(at, own_mark_) > whole_view_.range * 0.04f;      // on the mark: it goes
            own_mark_ = at;
        }
        if (marked_ && glm::distance(own_mark_ + glm::vec2(object_.x, object_.z), player_) < 4.0f) marked_ = false;
    }

    // What the player is told.
    const auto* hud = there ? w.try_get<ecs::GameHud>(player) : nullptr;
    watch_health(g, player, hud ? hud->damage_numbers : ecs::GameHud::None, in.now);
    if (hud && hud->notices) watch_bag(w, player, in.now); else { knows_bag_ = false; }
    for (auto& asked : std::exchange(asked_notices(), {})) news_.push_back({{}, game_texts().shown(asked.text), asked.icon, 0, in.now});
    std::erase_if(news_, [&](const News& n) { return in.now > n.since + kNewsFor || in.now < n.since; });
    if (news_.size() > 7) news_.erase(news_.begin(), news_.end() - 7);
    std::erase_if(hits_, [&](const Hit& h) { return in.now > h.since + kNumberFor || in.now < h.since; });
}

void PlayMap::watch_health(const PlayedGame& g, ecs::Entity player, int whose, double now) {
    if (whose == ecs::GameHud::None) { health_.clear(); return; }
    auto& w = g.bridge.world();
    std::unordered_map<uint32_t, float> is;
    w.each<ecs::CombatActor>([&](ecs::Entity e, ecs::CombatActor&) {
        const auto* a = w.try_get<ecs::AttributeSet>(e);
        if (!a || !a->find("Health")) return;
        const auto id = static_cast<uint32_t>(e);
        const float h = a->get("Health");
        is.emplace(id, h);
        const auto had = health_.find(id);
        if (had == health_.end() || e == player || had->second - h < 0.5f) return;
        // Who did it only the one who runs the game knows; a guest sees every number.
        if (const auto* log = w.try_get<ecs::DamageLog>(e); whose == ecs::GameHud::Own && log && log->last_by != ecs::null_entity && log->last_by != player) return;
        const auto o = g.bridge.object_of(id);
        if (!o) return;
        const float lost = had->second - h;
        for (auto& hit : hits_) if (hit.who == id && now - hit.since < kTogether) { hit.amount += lost; return; }
        const float up = w.try_get<ecs::CombatActor>(e)->hurt_height;
        // (Numbers of one target go up side by side.)
        const float side = static_cast<float>(static_cast<int>(hits_.size() % 3) - 1) * 0.35f;
        hits_.push_back({o->GetTransform()->GetWorldPosition() + glm::vec3(side, std::max(0.6f, up) + 0.5f, 0.0f), lost, now, id});
    });
    health_ = std::move(is);
}

void PlayMap::watch_bag(ecs::World& w, ecs::Entity player, double now) {
    auto all = ecs::everything_of(w, player);
    const auto* p = w.try_get<ecs::Progression>(player);
    const int level = p ? p->level : 0;
    if (knows_bag_) {
        for (const auto& [id, n] : ecs::gained(had_, all)) {
            const auto seen = std::find_if(news_.begin(), news_.end(), [&, id = id](const News& x) { return x.id == id; });
            if (seen != news_.end()) { seen->count += n; seen->since = now; continue; }
            const auto* item = ecs::find_item(id);
            const auto* gun = ecs::find_weapon(id);
            news_.push_back({id, game_texts().shown(ecs::carried_name(id)), item && !item->icon.empty() ? item->icon : gun ? gun->icon : std::string(), n, now});
        }
        if (level > level_ && level_ > 0) news_.push_back({{}, game_texts().shown(ui::engine_says("engine.level", {std::to_string(level)})), {}, 0, now});
    }
    knows_bag_ = true;
    level_ = level;
    had_ = std::move(all);
}

// ---- drawing ------------------------------------------------------------------

ecs::MapView PlayMap::view_of(const ui::UiDrawCmd& c, glm::vec2 size) const {
    const float less = std::min(size.x, size.y);
    if (c.map.range != 0.0f) return {player_, c.map.range > 0.0f ? c.map.range : range_, c.map.turn ? heading_ : 0.0f};
    const float metres = std::max(half_.x * 2.0f / size.x, half_.y * 2.0f / size.y);        // a dot of the screen
    const float whole = metres * less * 0.5f;
    return {glm::vec2(object_.x, object_.z) + middle_ + c.map.shift * whole, whole / std::max(c.map.zoom, 1.0f), 0.0f};
}

void PlayMap::draw_map(ImDrawList* out, ImVec2 mn, ImVec2 mx, const ui::UiDrawCmd& c, float scale) {
    const glm::vec2 size(mx.x - mn.x, mx.y - mn.y), mid(mn.x + size.x * 0.5f, mn.y + size.y * 0.5f);
    const float unit = std::min(size.x, size.y) * 0.5f;
    if (unit < 4.0f) return;
    const ecs::MapView view = view_of(c, size);
    if (c.map.range == 0.0f) whole_view_ = view;
    const glm::vec2 reach = size * 0.5f / unit;
    const float rounding = std::max(0.0f, c.rounding) * scale;
    const auto on_screen = [&](glm::vec2 m) { return ImVec2(mid.x + m.x * unit, mid.y + m.y * unit); };
    const ImU32 back = shade({c.color.r, c.color.g, c.color.b}, c.color.a);
    if (c.map.round) out->AddCircleFilled(on_screen({0, 0}), unit, back, 64); else out->AddRectFilled(mn, mx, back, rounding);

    void* picture = own_picture_.empty() ? picture_ : ui_image_source() ? ui_image_source()(own_picture_) : nullptr;
    if (have_ && picture) {
        const glm::vec2 corner = glm::vec2(object_.x, object_.z) + middle_ - half_;
        const auto uv = [&](glm::vec2 m) { const glm::vec2 t = (ecs::from_map(view, m) - corner) / (half_ * 2.0f); return ImVec2(t.x, t.y); };
        const ImTextureID tex = (ImTextureID)(intptr_t)picture;
        // A file's picture goes on at its edges: only as much of it as there is.
        out->PushClipRect(mn, mx, true);
        if (c.map.round) {
            constexpr int kWedges = 32;
            const auto rim = [&](int i) { const float a = static_cast<float>(i) / (2.0f * kWedges) * 6.2831853f; return glm::vec2(std::cos(a), std::sin(a)) * 0.995f; };
            for (int i = 0; i < kWedges; ++i) {
                const glm::vec2 a = rim(2 * i), b = rim(2 * i + 1), d = rim(2 * i + 2);
                out->AddImageQuad(tex, on_screen({0, 0}), on_screen(a), on_screen(b), on_screen(d), uv({0, 0}), uv(a), uv(b), uv(d));
            }
        } else if (view.heading == 0.0f) {
            const glm::vec2 a = glm::max(ecs::to_map(view, corner), -reach), b = glm::min(ecs::to_map(view, corner + half_ * 2.0f), reach);
            if (b.x > a.x && b.y > a.y) out->AddImage(tex, on_screen(a), on_screen(b), uv(a), uv(b));
        } else {
            const std::array<glm::vec2, 4> q{{{-reach.x, -reach.y}, {reach.x, -reach.y}, {reach.x, reach.y}, {-reach.x, reach.y}}};
            out->AddImageQuad(tex, on_screen(q[0]), on_screen(q[1]), on_screen(q[2]), on_screen(q[3]), uv(q[0]), uv(q[1]), uv(q[2]), uv(q[3]));
        }
        out->PopClipRect();
    }
    if (c.border_width > 0.0f && c.border.a > 0.0f) {
        const ImU32 line = shade({c.border.r, c.border.g, c.border.b}, c.border.a);
        const float wide = std::max(1.0f, c.border_width * scale);
        if (c.map.round) out->AddCircle(on_screen({0, 0}), unit, line, 64, wide); else out->AddRect(mn, mx, line, rounding, 0, wide);
    }

    // What is on it. `half`: so far in that a mark is seen whole.
    const float mark = std::max(6.0f, c.font_size * scale);
    const glm::vec2 inner = glm::max(reach - glm::vec2(mark * 0.6f / unit), glm::vec2(0.1f));
    const ImU32 dark = hud32(8, 10, 14, 220);
    const auto put = [&](glm::vec2 world, bool at_edge, auto&& draw) {
        glm::vec2 m = ecs::to_map(view, world);
        const bool off = ecs::pull_onto_map(m, inner, c.map.round);
        if (off && !(at_edge && c.map.range != 0.0f)) return;
        draw(on_screen(m), off ? 0.75f : 1.0f);
    };
    for (const Mark& k : marks_)
        put(k.at, k.at_edge, [&](ImVec2 p, float less) {
            void* image = k.icon.empty() || !ui_image_source() ? nullptr : ui_image_source()(k.icon);
            const float r = mark * 0.5f * less;
            if (image) out->AddImage((ImTextureID)(intptr_t)image, ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y + r));
            else { out->AddCircleFilled(p, r * 0.62f, dark, 20); out->AddCircleFilled(p, r * 0.45f, shade(k.color), 20); }
            if (!c.map.names || k.name.empty()) return;
            const UiText t(k.name, std::max(10.0f, mark * 0.8f));
            const ImVec2 at(p.x - t.extent.x * 0.5f, p.y + r + 1.0f);
            t.draw(out, ImVec2(at.x + 1.0f, at.y + 1.0f), hud32(0, 0, 0, 200), ui::UiAlign::Center, nullptr, true);
            t.draw(out, at, hud32(245, 245, 235, 255), ui::UiAlign::Center);
        });
    if (marked_)
        put(own_mark_ + glm::vec2(object_.x, object_.z), true, [&](ImVec2 p, float less) {
            for (const float r : {mark * 0.5f * less, mark * 0.34f * less})
                out->AddQuadFilled(ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y), ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y), r > mark * 0.4f * less ? dark : hud32(255, 205, 70, 255));
        });
    if (c.map.turn) {                                                        // where north is
        glm::vec2 north = ecs::to_map(view, view.at + glm::vec2(0.0f, -view.range * 10.0f));
        ecs::pull_onto_map(north, inner, c.map.round);
        const UiText n("N", mark * 0.75f, true);
        const ImVec2 p = on_screen(north);
        out->AddCircleFilled(p, mark * 0.46f, dark, 20);
        n.draw(out, ImVec2(p.x - n.extent.x * 0.5f, p.y - n.extent.y * 0.5f), hud32(235, 235, 225, 255));
    }
    put(player_, false, [&](ImVec2 p, float) {
        const float a = heading_ - view.heading;
        const auto corner = [&](float turn, float r) { return ImVec2(p.x + std::sin(a + turn) * r, p.y - std::cos(a + turn) * r); };
        for (const bool outer : {true, false}) {
            const float r = mark * (outer ? 0.62f : 0.46f);
            const ImU32 col = outer ? dark : hud32(120, 205, 255, 255);
            out->AddTriangleFilled(corner(0.0f, r), corner(2.5f, r), p, col);          // an arrow with a notch
            out->AddTriangleFilled(corner(0.0f, r), p, corner(-2.5f, r), col);
        }
    });
}

void PlayMap::draw_over(ImDrawList* out, ImVec2 mn, ImVec2 mx, const glm::mat4& view_proj) const {
    const float vw = mx.x - mn.x, vh = mx.y - mn.y, k = std::clamp(vh / 1080.0f, 0.5f, 2.5f);
    for (const Hit& h : hits_) {
        const float t = static_cast<float>(now_ - h.since) / kNumberFor;
        const glm::vec4 c = view_proj * glm::vec4(h.at + glm::vec3(0.0f, 0.7f * (1.0f - (1.0f - t) * (1.0f - t)), 0.0f), 1.0f);
        if (c.w <= 0.05f) continue;
        const ImVec2 p(mn.x + (c.x / c.w * 0.5f + 0.5f) * vw, mn.y + (c.y / c.w * 0.5f + 0.5f) * vh);
        if (p.x < mn.x || p.x > mx.x || p.y < mn.y || p.y > mx.y) continue;
        char text[24];
        std::snprintf(text, sizeof text, "%.0f", std::max(1.0f, h.amount));
        const UiText line(text, 30.0f * k * (1.0f + 0.5f * std::max(0.0f, 1.0f - t * 8.0f)), true);      // it jumps in
        const int alpha = static_cast<int>(255.0f * std::clamp((1.0f - t) * 2.5f, 0.0f, 1.0f));
        const ImVec2 at(p.x - line.extent.x * 0.5f, p.y - line.extent.y * 0.5f);
        line.draw(out, ImVec2(at.x + 2.0f * k, at.y + 2.0f * k), IM_COL32(0, 0, 0, alpha * 3 / 4));
        line.draw(out, at, hud32(255, 224, 130, alpha));
    }
    // The notices: below the middle on the right, the newest at the bottom.
    float y = mn.y + vh * 0.60f;
    for (auto n = news_.rbegin(); n != news_.rend(); ++n) {
        const float age = static_cast<float>(now_ - n->since), left = static_cast<float>(kNewsFor) - age;
        const int alpha = static_cast<int>(255.0f * std::clamp(std::min(age * 6.0f, left * 2.0f), 0.0f, 1.0f));
        const float size = 23.0f * k, pad = 9.0f * k;
        const UiText line((n->count > 0 ? "<c=0.55,0.9,0.55>+" + std::to_string(n->count) + "</>  " : std::string()) + n->text, size);
        void* image = n->icon.empty() || !ui_image_source() ? nullptr : ui_image_source()(n->icon);
        const float pic = image ? size * 1.25f + pad : 0.0f, wide = line.extent.x + pic + 2.0f * pad, high = std::max(line.extent.y, pic - pad) + pad;
        const ImVec2 a(mx.x - 24.0f * k - wide, y - high);
        out->AddRectFilled(a, ImVec2(a.x + wide, a.y + high), hud32(10, 14, 20, alpha * 3 / 4), 5.0f * k);
        if (image) out->AddImage((ImTextureID)(intptr_t)image, ImVec2(a.x + pad, a.y + pad * 0.5f), ImVec2(a.x + pad + size * 1.25f, a.y + pad * 0.5f + size * 1.25f), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, alpha));
        line.draw(out, ImVec2(a.x + pad + pic, a.y + (high - line.extent.y) * 0.5f), hud32(240, 240, 230, alpha));
        y -= high + 6.0f * k;
    }
}

}  // namespace schizo::editor
