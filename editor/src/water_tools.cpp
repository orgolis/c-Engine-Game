#include "water_tools.h"

#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "scene.h"
#include "transform_component.h"
#include "number_field.h"
#include "undo_commands.h"       // AddObjects, FindEntityById
#include "undo_redo_manager.h"
#include "water_component.h"

#include <algorithm>
#include <cmath>
#include <spdlog/spdlog.h>
#include <thread>
#include <memory>
#include <chrono>
#include <atomic>
#include <cstdint>
#include <utility>

// How a lake looks that a run has made.
static void LakeWaterLook(schizo::scene::WaterComponent& wc) {
    wc.SetWaveHeight(0.04f);
    wc.SetWaveScale(8.0f);
    wc.SetClarity(3.0f);
    wc.SetDeepColor(glm::vec3(0.02f, 0.08f, 0.10f));
    wc.SetShallowColor(glm::vec3(0.10f, 0.24f, 0.22f));
}

bool ApplyLakeShape(schizo::scene::Entity& w, const schizo::scene::TerrainComponent& tc, const glm::vec3& base,
                    const schizo::scene::WaterRun::Lake& lk) {
    const schizo::scene::LakeShape shape =
        schizo::scene::lake_shape(lk, tc.VertsPerSide(), tc.CellSize(), tc.GetSize() * 0.5f);
    auto wc = w.GetComponent<schizo::scene::WaterComponent>();
    if (shape.nx <= 0 || !wc) return false;
    w.GetTransform()->SetWorldPosition(base + glm::vec3(shape.x, lk.level, shape.z));
    wc->SetSize(glm::vec2(shape.size_x, shape.size_z));
    wc->SetMask(shape.nx, shape.nz, shape.mask);
    return true;
}

SnapWater CollectSnapWater(const std::shared_ptr<schizo::scene::Scene>& scene, uint32_t skip) {
    SnapWater out;
    if (!scene) return out;
    auto label = [](const schizo::scene::Entity& e) {
        const auto p = e.GetParent();
        if (p && !p->GetName().empty() && e.GetName().rfind(p->GetName(), 0) == 0) return p->GetName();
        return e.GetName();
    };
    std::vector<std::pair<glm::vec3, std::shared_ptr<schizo::scene::TerrainComponent>>> grounds;
    for (const auto& te : scene->EntitiesWithAny<schizo::scene::TerrainComponent>()) {
        if (!te || !te->IsActiveInHierarchy()) continue;
        auto tc = te->GetComponent<schizo::scene::TerrainComponent>();
        const glm::vec3 b = te->GetTransform()->GetWorldPosition();
        grounds.push_back({b, tc});
        if (tc->IsWaterEnabled()) {
            out.set.still.push_back({b + glm::vec3(0.0f, tc->GetWaterLevel(), 0.0f), glm::vec2(tc->GetSize()), 0, 0, {}, 0, true});
            out.still_names.push_back("the sea");
            out.still_ids.push_back(0);
            out.still_terrain.push_back(te->GetId());
        }
    }
    out.set.ground = [grounds](float x, float z, float& h) {
        for (const auto& [b, tc] : grounds) {
            const float half = tc->GetSize() * 0.5f, lx = x - b.x, lz = z - b.z;
            if (lx < -half || lz < -half || lx > half || lz > half) continue;
            h = b.y + tc->SampleHeightLocal(lx, lz);
            return true;
        }
        return false;
    };
    for (const auto& we : scene->EntitiesWithAny<schizo::scene::WaterComponent>()) {
        auto wc = we ? we->GetComponent<schizo::scene::WaterComponent>() : nullptr;
        if (!wc || !we->IsActiveInHierarchy() || we->GetId() == skip) continue;
        const glm::vec3 wp = we->GetTransform()->GetWorldPosition();
        if (wc->IsRiver()) {
            out.rivers.push_back({{}, wc->GetWaveSpeed()});
            for (const glm::vec4& q : wc->GetPath()) out.rivers.back().path.push_back(glm::vec4(wp.x + q.x, wp.y + q.z, wp.z + q.y, q.w));
            out.river_names.push_back(label(*we));
            out.river_ids.push_back(we->GetId());
        } else {
            if (wc->HasMask())
                out.set.still.push_back({wp, wc->GetSize(), wc->GetMaskNx(), wc->GetMaskNz(), wc->GetMask(), wc->GetPriority(), wc->IsPhysical()});
            else
                out.set.still.push_back({wp, wc->GetSize(), 0, 0, {}, wc->GetPriority(), wc->IsPhysical()});
            out.still_names.push_back(label(*we));
            out.still_ids.push_back(we->GetId());
            out.still_terrain.push_back(0);
        }
    }
    return out;
}

schizo::scene::water::InWater InSnapWater(const SnapWater& sw, int still, int river, const glm::vec2& offset) {
    namespace swn = schizo::scene::water;
    if (still >= 0 && static_cast<size_t>(still) < sw.set.still.size()) {
        auto set = std::make_shared<swn::WaterSet>(sw.set);
        return [set, still, offset](const glm::vec2& p) { return set->has_water(set->still[static_cast<size_t>(still)], p + offset, 0.0f); };
    }
    if (river >= 0 && static_cast<size_t>(river) < sw.rivers.size()) {
        auto path = std::make_shared<std::vector<glm::vec4>>(sw.rivers[static_cast<size_t>(river)].path);
        return [path, offset](const glm::vec2& p) {
            const auto h = swn::nearest_on_path(*path, p + offset);
            return h.dist <= h.half;
        };
    }
    return {};
}

SettleSetup SetupSettle(const std::shared_ptr<schizo::scene::Scene>& scene,
                        const schizo::scene::water::WaterField& f) {
    namespace swn = schizo::scene::water;
    SettleSetup out;
    const SnapWater w = CollectSnapWater(scene);
    // Which still water each of the field's bodies is: one with its level there.
    int maxb = 0;
    for (const int16_t b : f.body) maxb = std::max(maxb, static_cast<int>(b));
    std::vector<int> still_of(static_cast<size_t>(maxb) + 1, -1);
    std::vector<uint8_t> tried(static_cast<size_t>(maxb) + 1, 0);
    const glm::vec2 tx = f.texel();
    constexpr int N = swn::WaterField::kSize;
    for (int z = 0; z < N; ++z)
        for (int x = 0; x < N; ++x) {
            const size_t i = static_cast<size_t>(z) * N + x;
            const int b = f.body[i];
            if (b <= 0 || still_of[static_cast<size_t>(b)] >= 0 || tried[static_cast<size_t>(b)] > 16) continue;
            ++tried[static_cast<size_t>(b)];
            const glm::vec2 p = f.origin + (glm::vec2(x, z) + 0.5f) * tx;
            for (size_t k = 0; k < w.set.still.size(); ++k)
                if (std::abs(w.set.still[k].center.y - f.level[i]) < 1e-3f && w.set.has_water(w.set.still[k], p, 0.0f)) {
                    still_of[static_cast<size_t>(b)] = static_cast<int>(k);
                    break;
                }
        }
    std::vector<uint8_t> inflow(w.set.still.size(), 0);
    const float pad = 1.5f * std::max(tx.x, tx.y);
    for (size_t r = 0; r < w.rivers.size(); ++r) {
        const auto& path = w.rivers[r].path;   // world (x, level, z, half width)
        if (path.size() < 2) continue;
        ++out.rivers;
        std::vector<swn::RiverIn> others;
        for (size_t j = 0; j < w.rivers.size(); ++j)
            if (j != r) others.push_back(w.rivers[j]);
        for (const bool front : {true, false}) {
            const glm::vec4 q = front ? path.front() : path.back();
            const glm::vec2 p(q.x, q.z);
            const auto hit = swn::snap_to_water(w.set, others, p, 1.0f + q.w * 0.5f, 0.0f);
            if (hit.hit) {
                if (!front && hit.still >= 0) inflow[static_cast<size_t>(hit.still)] = 1;
                continue;
            }
            out.heads.push_back({p, q.w + pad, q.y});
            ++(front ? out.springs : out.sinks);
        }
    }
    out.fixed_body.assign(static_cast<size_t>(maxb), 0);
    for (int b = 1; b <= maxb; ++b) {
        const int k = still_of[static_cast<size_t>(b)];
        if (k < 0) continue;
        if (w.still_terrain[static_cast<size_t>(k)] != 0 || !inflow[static_cast<size_t>(k)]) {
            out.fixed_body[static_cast<size_t>(b - 1)] = 1;
            ++out.held;
        }
    }
    return out;
}

// The water runs for a while over the ground as it is, in the background; water_surfaces.cpp
// keeps the current it settles on when it is done.
void StartSettling(EditorState& st, bool by_itself) {
    const auto scene = st.editor_scene->GetScene();
    const auto field = st.water_field;
    if (!field || field->empty()) {
        st.set_status("No water to settle yet");
        return;
    }
    const SettleSetup setup = SetupSettle(scene, *field);
    spdlog::info("[water] settle: {} rivers, {} springs, {} ends held, {} still waters held", setup.rivers, setup.springs, setup.sinks, setup.held);
    st.settle_job = std::make_shared<EditorState::SettleJob>();
    st.settle_job->scene = scene.get();
    st.settle_job->by_itself = by_itself;
    std::thread([job = st.settle_job, field, setup] {
        const auto began = std::chrono::steady_clock::now();
        job->result = schizo::scene::water::settle_water(*field, setup.heads, setup.fixed_body, {}, [job](float t) {
            job->progress = t;
            return !job->stop.load();
        });
        job->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        job->done = true;
    }).detach();
}

int BakeSettled(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                const schizo::scene::water::SettledFlow& st, const char* what) {
    struct Change {
        std::shared_ptr<schizo::scene::TerrainComponent> tc;
        int res0 = 0, res1 = 0;
        std::vector<glm::vec2> before, after;
    };
    auto changes = std::make_shared<std::vector<Change>>();
    int baked = 0;
    constexpr int R = 512;
    for (const auto& te : scene->EntitiesWithAny<schizo::scene::TerrainComponent>()) {
        auto tc = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
        if (!tc || !te->IsActiveInHierarchy()) continue;
        Change c;
        c.tc = tc;
        c.res0 = tc->SettledFlowRes();
        c.before = tc->SettledFlow();
        if (!st.empty()) {
            const glm::vec3 o = te->GetTransform()->GetWorldPosition();
            const float size = tc->GetSize();
            std::vector<glm::vec2> F(static_cast<size_t>(R) * R, glm::vec2(std::numeric_limits<float>::quiet_NaN()));
            bool any = false;
            for (int z = 0; z < R; ++z)
                for (int x = 0; x < R; ++x) {
                    const glm::vec2 p(o.x + ((x + 0.5f) / R - 0.5f) * size, o.z + ((z + 0.5f) / R - 0.5f) * size);
                    glm::vec2 v;
                    if (st.at(p, v)) { F[static_cast<size_t>(z) * R + x] = v; any = true; }
                }
            if (any) { c.res1 = R; c.after = std::move(F); ++baked; }
        }
        if (c.res0 == 0 && c.res1 == 0) continue;
        changes->push_back(std::move(c));
    }
    if (changes->empty()) return 0;
    auto put = [changes](bool after) {
        for (const Change& c : *changes) c.tc->SetSettledFlow(after ? c.res1 : c.res0, after ? c.after : c.before);
    };
    put(true);
    // (Run by itself it belongs to the change before it: undoing that one runs it once more.)
    if (what) editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
        [put] { put(true); }, [put] { put(false); }, what));
    if (editor_state.editor_scene) editor_state.editor_scene->MarkModified();
    return baked;
}

uint32_t MakeWaterFromRun(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                          uint32_t terrain_id, schizo::scene::WaterRun run, const std::string& name, bool carve,
                          float width, float depth, const char* what,
                          float start_level,
                          float end_level) {
    auto te = FindEntityById(scene, terrain_id);
    auto tc = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
    if (!tc) return 0;
    const glm::vec3 base = te->GetTransform()->GetWorldPosition();
    const std::vector<float> before = tc->Heights();
    if (carve && run.river.size() >= 2) {
        // Ground already under water -- a lake, the terrain's sea -- is not cut
        // (0.9.27): a river drawn out of a lake starts at its shore.
        const int n = tc->VertsPerSide();
        const float half = tc->GetSize() * 0.5f, cell = tc->CellSize();
        std::vector<uint8_t> keep(static_cast<size_t>(n) * n, 0);
        auto ground = [&](int x, int z) { return base.y + tc->SampleHeightLocal(-half + x * cell, -half + z * cell); };
        if (tc->IsWaterEnabled())
            for (int z = 0; z < n; ++z)
                for (int x = 0; x < n; ++x)
                    if (ground(x, z) < base.y + tc->GetWaterLevel()) keep[static_cast<size_t>(z) * n + x] = 1;
        for (const auto& we : scene->EntitiesWithAny<schizo::scene::WaterComponent>()) {
            auto wc = we ? we->GetComponent<schizo::scene::WaterComponent>() : nullptr;
            if (!wc || !we->IsActiveInHierarchy()) continue;
            const glm::vec3 wp = we->GetTransform()->GetWorldPosition();
            if (wc->IsRiver()) {
                // A river's own channel (0.9.30): a tributary joined to it must
                // not dig a pit in the main river's bed.
                std::vector<glm::vec4> path;   // world (x, level, z, half width)
                glm::vec2 lo(1e30f), hi(-1e30f);
                for (const glm::vec4& q : wc->GetPath()) {
                    path.push_back(glm::vec4(wp.x + q.x, wp.y + q.z, wp.z + q.y, q.w));
                    lo = glm::min(lo, glm::vec2(wp.x + q.x, wp.z + q.y) - glm::vec2(q.w));
                    hi = glm::max(hi, glm::vec2(wp.x + q.x, wp.z + q.y) + glm::vec2(q.w));
                }
                if (path.size() < 2) continue;
                const int x0 = std::max(0, static_cast<int>(std::floor((lo.x - base.x + half) / cell)));
                const int x1 = std::min(n - 1, static_cast<int>(std::ceil((hi.x - base.x + half) / cell)));
                const int z0 = std::max(0, static_cast<int>(std::floor((lo.y - base.z + half) / cell)));
                const int z1 = std::min(n - 1, static_cast<int>(std::ceil((hi.y - base.z + half) / cell)));
                for (int z = z0; z <= z1; ++z)
                    for (int x = x0; x <= x1; ++x) {
                        const glm::vec2 q(base.x - half + x * cell, base.z - half + z * cell);
                        const auto h = schizo::scene::water::nearest_on_path(path, q);
                        if (h.dist <= h.half && ground(x, z) < h.level) keep[static_cast<size_t>(z) * n + x] = 1;
                    }
                continue;
            }
            const glm::vec2 hs = wc->GetSize() * 0.5f;
            const int x0 = std::max(0, static_cast<int>(std::floor((wp.x - hs.x - base.x + half) / cell)));
            const int x1 = std::min(n - 1, static_cast<int>(std::ceil((wp.x + hs.x - base.x + half) / cell)));
            const int z0 = std::max(0, static_cast<int>(std::floor((wp.z - hs.y - base.z + half) / cell)));
            const int z1 = std::min(n - 1, static_cast<int>(std::ceil((wp.z + hs.y - base.z + half) / cell)));
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x) {
                    const float wx = base.x - half + x * cell, wz = base.z - half + z * cell;
                    if (wc->IsWaterAt(wx - wp.x, wz - wp.z) && ground(x, z) < wp.y) keep[static_cast<size_t>(z) * n + x] = 1;
                }
        }
        schizo::scene::carve_river(*tc, run, width, depth, &keep, schizo::scene::river_bed_from_int(editor_state.terrain_river_bed));
    }
    const float fill = carve ? depth * 0.7f : 0.15f;
    auto paths = schizo::scene::river_paths(run, width, fill);
    if (!paths.empty()) {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        schizo::scene::water::match_river_ends(paths.front().points, start_level, paths.size() == 1 ? end_level : nan);
        if (paths.size() > 1) schizo::scene::water::match_river_ends(paths.back().points, nan, end_level);
    }
    std::vector<schizo::scene::WaterRun::Lake> lakes;
    for (const auto& lk : run.lakes) if (lk.cells >= 8) lakes.push_back(lk);
    if (paths.empty() && lakes.empty()) return 0;
    std::weak_ptr<schizo::scene::Scene> wsc = scene;
    const auto dug = std::make_shared<const schizo::editor::GridChange<float>>(
        schizo::editor::GridChange<float>::between(before, std::as_const(*tc).Heights(), tc->VertsPerSide()));
    std::unique_ptr<schizo::editor::EditorCommand> bed;
    if (!dug->empty()) {
        const auto put = [wsc, terrain_id, dug, &editor_state](bool after) {
            auto e = FindEntityById(wsc.lock(), terrain_id);
            auto t2 = e ? e->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
            if (!t2) return;
            PutHeights(*t2, *dug, after);
            editor_state.editor_scene->MarkModified();
        };
        bed = std::make_unique<schizo::editor::FunctionCommand>([put] { put(true); }, [put] { put(false); }, what, false, dug->bytes());
    }
    const auto made = AddObjects(editor_state, scene, what, [&] {
        auto parent = scene->CreateEntity(name);
        parent->GetTransform()->SetWorldPosition(base);
        int k = 0;
        for (const auto& lk : lakes) {
            auto w = scene->CreateEntity(name + " lake " + std::to_string(++k));
            parent->AddChild(w);
            auto wc = w->AddComponent<schizo::scene::WaterComponent>();
            LakeWaterLook(*wc);
            wc->SetSeed(glm::vec2(base.x + lk.deepest_x, base.z + lk.deepest_z));   // its level can change later (W4.3)
            ApplyLakeShape(*w, *tc, base, lk);
        }
        for (const auto& wp : paths) {
            auto w = scene->CreateEntity(name + " water " + std::to_string(++k));
            parent->AddChild(w);
            w->GetTransform()->SetWorldPosition(base);
            auto wc = w->AddComponent<schizo::scene::WaterComponent>();
            wc->SetPath(wp.points);
            wc->SetRiverBed(editor_state.terrain_river_bed);
            wc->SetWaveHeight(0.02f);
            wc->SetWaveSpeed(1.0f);
            wc->SetWaveScale(3.0f);
            wc->SetClarity(1.2f);
            wc->SetDeepColor(glm::vec3(0.02f, 0.08f, 0.09f));
            wc->SetShallowColor(glm::vec3(0.12f, 0.24f, 0.20f));
        }
    }, /*select=*/false, std::move(bed));                    // the terrain stays selected: the tool works on it
    return made.empty() ? 0 : made.front()->GetId();
}

void DepthAtHandle(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& river, size_t at) {
    const auto wc    = river ? river->GetComponent<schizo::scene::WaterComponent>() : nullptr;
    const auto scene = st.editor_scene ? st.editor_scene->GetScene() : nullptr;
    if (!wc || !scene || at >= std::as_const(*wc).GetPath().size()) return;
    const std::vector<glm::vec4>& path = std::as_const(*wc).GetPath();
    const glm::vec3 base = river->GetTransform()->GetWorldPosition();
    std::shared_ptr<schizo::scene::Entity> ground;
    glm::vec3 to(0.0f);      // from the river's place to the terrain's
    for (const auto& e : scene->EntitiesWithAny<schizo::scene::TerrainComponent>()) {
        if (!e || !e->IsActiveInHierarchy()) continue;
        to = base - e->GetTransform()->GetWorldPosition();
        const float half = std::as_const(*e).GetComponent<schizo::scene::TerrainComponent>()->GetSize() * 0.5f;
        if (std::abs(path[at].x + to.x) > half || std::abs(path[at].y + to.z) > half) continue;
        ground = e;
        break;
    }
    if (!ground) return;
    const auto tc = ground->GetComponent<schizo::scene::TerrainComponent>();
    std::vector<glm::vec4> points = path;
    for (glm::vec4& p : points) p += glm::vec4(to.x, to.z, to.y, 0.0f);

    static bool  held = false;      // what is typed or dragged counts once it is let go
    static float typed = 0.0f;
    float shown = held ? typed : schizo::scene::path_depths(std::as_const(*tc), {points[at]}).front();
    schizo::editor::field::Number("Depth at handle (m)##water", &shown, 0.0f, 40.0f, "%.1f");
    const bool done = ImGui::IsItemDeactivatedAfterEdit();
    held  = ImGui::IsItemActive();
    typed = shown;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("How deep the water is there: another number digs the bed\nor fills it, less and less along the river");
    if (!done) return;
    const std::vector<float> before = std::as_const(*tc).Heights();
    if (!schizo::scene::set_path_depth(*tc, points, at, shown, std::max(18.0f, points[at].w * 8.0f),
                                       schizo::scene::river_bed_from_int(wc->GetRiverBed()))) return;
    PushGroundStep(st, ground, "Depth of a river (" + river->GetName() + ")",
                   schizo::editor::GridChange<float>::between(before, std::as_const(*tc).Heights(), tc->VertsPerSide()), {});
    st.editor_scene->MarkModified();
}
