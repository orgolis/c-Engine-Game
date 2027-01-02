// ============================================================================
// objecttext_check — a copy of an object has all that the object has.
//
// Duplicate used to make an empty object with a name, and the level tools copied
// what somebody had once thought of: a box collider came out in its default size,
// a guard without a weapon (#209). Each of them looked like a copy until the next
// Play. Now everything that copies writes the objects as a scene file has them and
// reads them again. So what is missing there is missing in every copy, and after
// every load.
//
//   1. Every setting of every component, one at a time: it is in the text, and the
//      copy says the same. The headers are read for what can be changed, so a new
//      setter without a line here fails, and a new field of a plain struct does not
//      compile.
//   2. The gameplay components, those of a newer version too, and the number by which
//      a saved game finds an object.
//   3. Where copies go, what they are called, undo and redo.
//   4. Copy and Paste: as it was when it was copied, into another scene, below another
//      object, and with the world moved by World Streaming.
//   5. The copy of a terrain has a ground of its own.
//   6. Through the computer's clipboard into another editor: the same objects. And any
//      other text there does no harm.
// ============================================================================
#include "audio_components.h"
#include "biome.h"
#include "camera_component.h"
#include "collider_component.h"
#include "dry_volume_component.h"
#include "ecs/authorable_components.h"
#include "ecs/components.h"
#include "ecs/gameplay_savegame.h"
#include "ecs/world.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "entity.h"
#include "fog_volume_component.h"
#include "foliage.h"
#include "light_component.h"
#include "mesh_renderer_component.h"
#include "object_clipboard.h"
#include "object_copies.h"
#include "objects_step.h"
#include "scene.h"
#include "scene_serializer.h"
#include "script_component.h"
#include "terrain_component.h"
#include "transform_component.h"
#include "undo_redo_manager.h"
#include "water_component.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace schizo;
namespace fs = std::filesystem;
using editor::copy_beside;
using editor::copy_objects;
using editor::paste_objects;
using Object  = std::shared_ptr<scene::Entity>;
using Objects = std::vector<Object>;
using Scene   = std::shared_ptr<scene::Scene>;
using Change  = std::function<void(scene::Entity&)>;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

// One result for many things: what is wrong with them, one per line.
void check(const std::vector<std::string>& wrong, const std::string& what) {
    for (const auto& w : wrong) std::printf("       %s\n", w.c_str());
    check(wrong.empty(), what);
}

Scene new_scene(const char* name = "scene") { return std::make_shared<scene::Scene>(name); }

// What these objects are, as text. A copy has other IDs, so each is its place here.
std::string said(const Objects& objects, editor::ObjectGameplay* gameplay = nullptr) {
    const editor::ObjectText t = editor::SceneSerializer::WriteObjects(objects, gameplay);
    std::map<std::string, std::size_t> ids;
    std::istringstream in(t.text);
    std::string out, line;
    while (std::getline(in, line)) {
        for (const char* key : {"[ENTITY_", "ID=", "PARENT_ID="}) {
            const std::size_t n = std::strlen(key);
            if (line.compare(0, n, key) != 0) continue;
            std::string id = line.substr(n);
            if (id.back() == ']') id.pop_back();
            line = key + std::to_string(ids.try_emplace(id, ids.size()).first->second);
        }
        out += line + '\n';
    }
    for (const auto& [name, bytes] : t.data) out += name + '=' + bytes + '\n';
    return out;
}

// ---------------------------------------------------------------------------
// 1. Every setting
// ---------------------------------------------------------------------------

// Sets one thing to what it is not by default.
struct Setting {
    std::string name;
    Change      set;
};

#define SET(Component, call) Setting{#call, [](scene::Entity& e) { e.GetComponent<Component>()->call; }}

// What was called, by component: compared with the headers at the end.
std::map<std::string, std::set<std::string>> g_called;

// An object that `make` made, then changed by `set`: is the change in its text, and does
// a copy say the same? The answer is what is wrong.
std::string wrong_with(const Change& make, const Change& set) {
    const Scene here = new_scene("here"), there = new_scene("there");
    const Object o = here->CreateEntity("Thing");
    make(*o);
    const std::string before = said({o});
    set(*o);
    const std::string after = said({o});
    if (before == after) return "is not in the text";
    const Objects copy = paste_objects(there, copy_objects(*here, {o}, nullptr), nullptr);
    if (copy.size() != 1 || said(copy) != after) return "is not the same in the copy";
    return {};
}

void component(const std::string& name, const std::string& which, const Change& make, const std::vector<Setting>& settings) {
    std::vector<std::string> wrong;
    for (const auto& s : settings) {
        g_called[name].insert(s.name.substr(0, s.name.find('(')));
        if (const std::string w = wrong_with(make, s.set); !w.empty()) wrong.push_back(s.name + " " + w);
    }
    const std::string all = wrong_with(make, [&](scene::Entity& e) { for (const auto& s : settings) s.set(e); });
    if (!all.empty()) wrong.push_back("all of them at once: it " + all);
    check(wrong, name + (which.empty() ? "" : " (" + which + ")") + ": " + std::to_string(settings.size()) +
                     (settings.size() == 1 ? " setting" : " settings"));
}

// Each value of an enum: no two are the same text, and a copy says what its original does.
void each_of(int count, const std::string& what, const std::function<void(scene::Entity&, int)>& make) {
    std::set<std::string> texts;
    bool same = true;
    for (int i = 0; i < count; ++i) {
        const Scene here = new_scene(), there = new_scene();
        const Object o = here->CreateEntity("Thing");
        make(*o, i);
        const std::string text = *texts.insert(said({o})).first;
        same = same && said(paste_objects(there, copy_objects(*here, {o}, nullptr), nullptr)) == text;
    }
    check(same && texts.size() == static_cast<std::size_t>(count), "each of the " + std::to_string(count) + " " + what);
}

// Another value than the one it has.
void other(bool& v) { v = !v; }
void other(int& v) { v += 1; }
void other(uint32_t& v) { v += 5; }
void other(float& v) { v = v * 0.7f + 0.1f; }
void other(std::string& v) { v += " 2"; }
void other(glm::vec3& v) { v += glm::vec3(0.1f, 0.2f, 0.3f); }
void other(glm::vec4& v) { v += glm::vec4(0.1f, 0.2f, 0.3f, 0.4f); }
void other(scene::FoliageKind& v) { v = scene::FoliageKind::Rock; }
void other(std::vector<float>& v) { v.push_back(0.7f); }
void other(std::vector<glm::vec4>& v) { v.push_back({0.1f, 0.2f, 0.3f, 0.4f}); }
static_assert(scene::kBiomeRes == scene::kFoliageMaskRes);
void other(std::vector<uint8_t>& v) { v.resize(static_cast<std::size_t>(scene::kBiomeRes) * scene::kBiomeRes, 9); v[77] ^= 255; }

// The fields of the plain structs. With one more in a struct this does not compile: it
// needs a line in the serializer, and a name here.
#define F(field) f(#field, field)
template <typename Fn> void fields(scene::MeshComponent& c, Fn&& f) {
    auto& [mesh_path, use_asset_mesh] = c;
    F(mesh_path); F(use_asset_mesh);
}
template <typename Fn> void fields(scene::SkinnedMeshComponent& c, Fn&& f) {
    auto& [gltf_path, clip_index, playing, speed, drive_from_motion, idle_clip, move_clip, move_threshold, drive_from_gameplay, clips,
           run_speed, upper_body, graph, attach_bone, attach_pos, attach_rot] = c;
    F(gltf_path); F(clip_index); F(playing); F(speed); F(drive_from_motion); F(idle_clip); F(move_clip); F(move_threshold);
    F(drive_from_gameplay); F(clips); F(run_speed); F(upper_body); F(graph); F(attach_bone); F(attach_pos); F(attach_rot);
}
template <typename Fn> void fields(scene::ParticleEmitterComponent& c, Fn&& f) {
    auto& [enabled, emitting, vfx_path, rate_scale, spawn_rate, max_particles, color_start, color_end] = c;
    F(enabled); F(emitting); F(vfx_path); F(rate_scale); F(spawn_rate); F(max_particles); F(color_start); F(color_end);
}
template <typename Fn> void fields(scene::NpcAgentComponent& c, Fn&& f) {
    auto& [enabled, target_name, sight_range, sight_fov_deg, move_speed, patrol_radius, attack_range, ability_index, ability, behavior, alert_radius,
           leash_radius, keep_distance, hearing_range, type, own, given] = c;
    F(enabled); F(target_name); F(sight_range); F(sight_fov_deg); F(move_speed); F(patrol_radius); F(attack_range); F(ability_index);
    F(ability); F(behavior); F(alert_radius); F(leash_radius); F(keep_distance); F(hearing_range);
    F(type);
    own = type.empty() ? 0 : 0xfff;    // with a type: every value its own (one that follows its type: prefab_check)
    given = 0;
}
template <typename Fn> void fields(scene::TerrainLayerRule& c, Fn&& f) {
    auto& [enabled, min_height, max_height, height_blend, min_slope, max_slope, slope_blend, noise, noise_scale, weight] = c;
    F(enabled); F(min_height); F(max_height); F(height_blend); F(min_slope); F(max_slope); F(slope_blend); F(noise); F(noise_scale); F(weight);
}
template <typename Fn> void fields(scene::TerrainStamp& c, Fn&& f) {
    auto& [name, enabled, shape, blend, x, z, radius, height, falloff, rotation, stretch, roughness, seed, paint_layer] = c;
    F(name); F(enabled); F(shape); F(blend); F(x); F(z); F(radius); F(height); F(falloff); F(rotation); F(stretch); F(roughness); F(seed);
    F(paint_layer);
}
template <typename Fn> void fields(scene::TerrainSpline& c, Fn&& f) {
    auto& [name, enabled, kind, points, shoulder, paint_layer] = c;
    F(name); F(enabled); F(kind); F(points); F(shoulder); F(paint_layer);
}
template <typename Fn> void fields(scene::Biome& c, Fn&& f) {
    auto& [name, color, min_height, max_height, height_blend, min_moisture, max_moisture, moisture_blend, weight, ground_layer, foliage,
           atmosphere, ambient_scale, fog_scale, fog_color, paint] = c;
    F(name); F(color); F(min_height); F(max_height); F(height_blend); F(min_moisture); F(max_moisture); F(moisture_blend); F(weight);
    F(ground_layer); F(foliage); F(atmosphere); F(ambient_scale); F(fog_scale); F(fog_color); F(paint);
}
template <typename Fn> void fields(scene::MoistureSettings& c, Fn&& f) {
    auto& [reach, noise, noise_scale, seed] = c;
    F(reach); F(noise); F(noise_scale); F(seed);
}
void other(scene::TerrainLayerRule& v) { fields(v, [](const char*, auto& field) { other(field); }); }
template <typename Fn> void fields(scene::FoliageLayer& c, Fn&& f) {
    auto& [name, kind, model_path, material_path, bark_material_path, color_a, color_b, density, min_scale, max_scale, size, align_to_slope,
           sink, rule, on_texture_layer, min_texture_weight, draw_distance, seed, casts_shadow, solid, clump, clump_size, clump_seed,
           clump_scale, lean, width, width_jitter, branch_spread, branch_droop, crown_start, leafiness, mask] = c;
    F(name); F(kind); F(model_path); F(material_path); F(bark_material_path); F(color_a); F(color_b); F(density); F(min_scale); F(max_scale);
    F(size); F(align_to_slope); F(sink); F(rule); F(on_texture_layer); F(min_texture_weight); F(draw_distance); F(seed); F(casts_shadow);
    F(solid); F(clump); F(clump_size); F(clump_seed); F(clump_scale); F(lean); F(width); F(width_jitter); F(branch_spread); F(branch_droop);
    F(crown_start); F(leafiness); F(mask);
}
#undef F

// Every field of a struct on its own, and all of them. `with(object, change)` hands the
// object's struct to `change`.
template <typename T, typename With>
void each_field(const std::string& name, const Change& make, With with) {
    std::vector<Setting> settings;
    const auto setting = [&](const char* field, const std::string& what, auto change) {
        settings.push_back({what, [with, field, change](scene::Entity& e) {
            with(e, [&](T& all) { fields(all, [&](const char* n, auto& value) { if (std::strcmp(n, field) == 0) change(value); }); });
        }});
    };
    T probe;
    fields(probe, [&](const char* field, auto& value) {
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>, std::string>)
            if (!value.empty())      // "Player": without it, an agent has no target
                setting(field, std::string(field) + " emptied", [](auto& v) { if constexpr (std::is_same_v<std::decay_t<decltype(v)>, std::string>) v.clear(); });
        setting(field, field, [](auto& v) { other(v); });
    });
    component(name, {}, make, settings);
}

using Mesh     = scene::MeshRendererComponent;
using Light    = scene::LightComponent;
using Collider = scene::ColliderComponent;
using Camera   = scene::CameraComponent;
using Sound    = scene::AudioSourceComponent;
using Listener = scene::AudioListenerComponent;
using Script   = scene::ScriptComponent;
using Water    = scene::WaterComponent;
using Fog      = scene::FogVolumeComponent;
using Dry      = scene::DryVolumeComponent;
using Terrain  = scene::TerrainComponent;
using Biomes   = scene::BiomeComponent;
using Foliage  = scene::FoliageComponent;

constexpr int kGround = 8;      // cells of a test terrain per side
constexpr std::size_t kGroundPoints = (kGround + 1) * (kGround + 1);

// What belongs to something that is switched off is not in a scene file: the waves of a
// terrain without water, how large the groves are in a forest that has none. So here these
// things are on.
void small_terrain(scene::Entity& e) {
    auto t = e.AddComponent<Terrain>(kGround, 40.0f);
    t->ResizeSplat(kGround);
    t->SetWaterEnabled(true);
    scene::TerrainLayerRule rule;
    rule.enabled = true;
    t->SetLayerRule(1, rule);
}

void every_setting() {
    std::printf("1. Every setting of every component, one at a time:\n");

    component("Entity", {}, [](scene::Entity&) {}, {
        {"SetName", [](scene::Entity& e) { e.SetName("Old Mill, north = \"9\""); }},
        {"SetTag", [](scene::Entity& e) { e.SetTag("enemy"); }},
        {"SetActive", [](scene::Entity& e) { e.SetActive(false); }},
        {"SetStaysWhenFar", [](scene::Entity& e) { e.SetStaysWhenFar(true); }},
        {"position", [](scene::Entity& e) { e.GetTransform()->SetLocalPosition({0.1f, -2.0f / 3.0f, 12345.678f}); }},
        {"rotation", [](scene::Entity& e) { e.GetTransform()->SetLocalRotation(glm::angleAxis(0.7f, glm::normalize(glm::vec3(1.0f, 2.0f, 3.0f)))); }},
        {"scale", [](scene::Entity& e) { e.GetTransform()->SetLocalScale({0.3f, 1.7f, -2.0f}); }},
        {"a TransformComponent", [](scene::Entity& e) { e.AddComponent<scene::TransformComponent>(); }},
        {"a line of a newer version", [](scene::Entity& e) { e.KeepText().lines.push_back("HINGE=left,90"); }},
        {"a gameplay component that nobody has taken", [](scene::Entity& e) { e.KeepText().components.push_back("Weather Sense\t0011aabb"); }},
    });
    component("MeshRendererComponent", {}, [](scene::Entity& e) { e.AddComponent<Mesh>(); }, {
        SET(Mesh, SetMeshType(scene::MeshType::Capsule)), SET(Mesh, SetColor(glm::vec4(0.1f, 0.2f, 0.3f, 0.4f))),
        SET(Mesh, SetAlphaMode(scene::AlphaMode::Blend)), SET(Mesh, SetTransparent(true)), SET(Mesh, SetAlphaCutoff(0.3f)),
        SET(Mesh, SetMetallic(0.7f)), SET(Mesh, SetRoughness(0.3f)), SET(Mesh, SetOcclusion(0.6f)),
        SET(Mesh, SetEmissive(glm::vec3(0.1f, 2.0f, 0.3f))), SET(Mesh, SetEmissiveIntensity(7.3f)),
        SET(Mesh, SetAlbedoTexturePath("assets/oak bark.png")), SET(Mesh, SetMaterialPath("assets/oak.mat")),
        SET(Mesh, SetOverrideAssetMaterial(true)), SET(Mesh, SetMaxViewDistance(123.4f)), SET(Mesh, SetSlotMaterials({{"Oak, dark|old", "assets/oak.mat"}, {"Leaf", "assets/a b.mat"}})), SET(Mesh, SetSlotMaterial("Bark", "assets/bark.mat")), SET(Mesh, SetMaterialOverrides(5u)),
        SET(Mesh, SetMaterialOverride(Mesh::kOverrideRoughness, true)), SET(Mesh, SetUvScale(glm::vec2(2.0f, 3.3f))),
        SET(Mesh, SetUvOffset(glm::vec2(0.1f, 0.7f))),
    });
    each_of(6, "shapes of a mesh", [](scene::Entity& e, int i) { e.AddComponent<Mesh>(static_cast<scene::MeshType>(i)); });
    each_of(3, "ways to be transparent", [](scene::Entity& e, int i) { e.AddComponent<Mesh>()->SetAlphaMode(static_cast<scene::AlphaMode>(i)); });

    const char* const lights[] = {"directional", "point", "spot", "area"};
    static_assert(static_cast<int>(scene::LightType::MAX_TYPES) == std::size(lights));
    for (int i = 0; i < static_cast<int>(std::size(lights)); ++i) {
        const auto type = static_cast<scene::LightType>(i);
        std::vector<Setting> settings = {
            SET(Light, SetEnabled(false)), SET(Light, SetTemperature(2700.0f)), SET(Light, SetColor(glm::vec3(0.1f, 0.2f, 0.3f))),
            SET(Light, SetIntensity(3.3f)), SET(Light, SetCastShadow(false)), SET(Light, SetShadowQuality(scene::ShadowQuality::Ultra)),
            SET(Light, SetShadowBias(0.01f, 0.3f)), SET(Light, SetShadowFilterRadius(3.3f)), SET(Light, SetShadowPlanes(0.3f, 77.7f)),
            SET(Light, SetVolumetricIntensity(0.3f)), SET(Light, SetCookiePath("assets/window.png")),
        };
        // The rest counts for some of them only.
        if (type != scene::LightType::Directional) settings.push_back(SET(Light, SetRange(33.3f)));
        else                                       settings.push_back(SET(Light, SetCascadeCount(2)));
        if (type == scene::LightType::Spot) {
            settings.push_back(SET(Light, SetSpotAngles(12.3f, 45.6f)));
            settings.push_back(SET(Light, SetSpotFalloff(3.3f)));
        }
        if (type == scene::LightType::Area) {
            settings.push_back(SET(Light, SetAreaSize(glm::vec2(3.3f, 0.7f))));
            settings.push_back(SET(Light, SetTwoSided(true)));
        }
        component("LightComponent", lights[i], [type](scene::Entity& e) { e.AddComponent<Light>(type); }, settings);
    }
    each_of(5, "qualities of a shadow", [](scene::Entity& e, int i) { e.AddComponent<Light>()->SetShadowQuality(static_cast<scene::ShadowQuality>(i)); });

    const char* const shapes[] = {"box", "sphere", "plane", "capsule", "cylinder", "mesh"};
    static_assert(static_cast<int>(scene::ColliderShape::MAX_SHAPES) == std::size(shapes));
    for (int i = 0; i < static_cast<int>(std::size(shapes)); ++i)
        component("ColliderComponent", shapes[i], [i](scene::Entity& e) { e.AddComponent<Collider>(static_cast<scene::ColliderShape>(i)); }, {
            SET(Collider, SetHalfExtents(glm::vec3(1.1f, 2.2f, 3.3f))), SET(Collider, SetRadius(0.7f)), SET(Collider, SetHeight(2.7f)),
            SET(Collider, SetPlaneNormal(glm::vec3(0.6f, 0.8f, 0.0f))), SET(Collider, SetOffset(glm::vec3(0.1f, 0.2f, 0.3f))),
            SET(Collider, SetDynamic(true)), SET(Collider, SetMass(12.3f)), SET(Collider, SetTrigger(true)), SET(Collider, SetFriction(0.05f)), SET(Collider, SetBounce(0.9f)), SET(Collider, SetLayer(7)),
            SET(Collider, SetMask(0x00ff00ffu)),
        });
    component("ColliderComponent", "its shape", [](scene::Entity& e) { e.AddComponent<Collider>(); }, {SET(Collider, SetShape(scene::ColliderShape::Capsule))});

    component("CameraComponent", {}, [](scene::Entity& e) { e.AddComponent<Camera>(); }, {
        SET(Camera, SetProjection(scene::CameraProjection::Orthographic)), SET(Camera, SetFOV(33.3f)), SET(Camera, SetOrthographicSize(7.7f)),
        SET(Camera, SetNearPlane(0.3f)), SET(Camera, SetFarPlane(77.7f)), SET(Camera, SetClearColor(glm::vec4(0.1f, 0.2f, 0.3f, 0.4f))),
    });
    component("AudioSourceComponent", {}, [](scene::Entity& e) { e.AddComponent<Sound>(); }, {
        SET(Sound, SetClipPath("assets/drip.wav")), SET(Sound, SetVolume(0.3f)), SET(Sound, SetPitch(1.7f)), SET(Sound, SetRadius(33.3f)),
        SET(Sound, SetLooping(true)), SET(Sound, SetSpatial(false)), SET(Sound, SetPlayOnStart(false)), SET(Sound, SetBus("Music")),
    });
    component("AudioListenerComponent", {}, [](scene::Entity& e) { e.AddComponent<Listener>(); }, {SET(Listener, SetMasterGain(0.3f)), SET(Listener, SetActive(false))});
    component("ScriptComponent", {}, [](scene::Entity& e) { e.AddComponent<Script>(); }, {
        SET(Script, SetScriptPath("assets/scripts/door.py")), SET(Script, SetEnabled(false)), SET(Script, SetParam("opens to", "x = 90, y = 0")),
    });
    component("WaterComponent", {}, [](scene::Entity& e) { e.AddComponent<Water>(); }, {
        SET(Water, SetSize(glm::vec2(3.3f, 7.7f))), SET(Water, SetDeepColor(glm::vec3(0.1f, 0.2f, 0.3f))),
        SET(Water, SetShallowColor(glm::vec3(0.4f, 0.5f, 0.6f))), SET(Water, SetWaveHeight(0.7f)), SET(Water, SetWaveSpeed(2.2f)),
        SET(Water, SetWaveScale(33.3f)), SET(Water, SetClarity(7.7f)), SET(Water, SetReflectivity(0.3f)), SET(Water, SetPriority(-7)),
        SET(Water, SetRiverBed(2)), SET(Water, SetPhysical(false)), SET(Water, SetSeed(glm::vec2(0.1f, 0.2f))),
        SET(Water, SetPath({{1.1f, 2.2f, 3.3f, 4.4f}, {5.5f, 6.6f, 7.7f, 8.8f}})), SET(Water, SetMask(3, 2, {0, 1, 1, 0, 1, 0})),
    });
    component("FogVolumeComponent", {}, [](scene::Entity& e) { e.AddComponent<Fog>(); }, {
        SET(Fog, SetShape(Fog::Shape::Sphere)), SET(Fog, SetSize(glm::vec3(1.1f, 2.2f, 3.3f))), SET(Fog, SetColor(glm::vec3(0.1f, 0.2f, 0.3f))),
        SET(Fog, SetDensity(0.7f)), SET(Fog, SetGlow(glm::vec3(1.1f, 2.2f, 3.3f))), SET(Fog, SetEdge(0.7f)),
    });
    component("DryVolumeComponent", {}, [](scene::Entity& e) { e.AddComponent<Dry>(); }, {
        SET(Dry, SetShape(Dry::Shape::Ellipsoid)), SET(Dry, SetSize(glm::vec3(1.1f, 2.2f, 3.3f))),
    });

    component("TerrainComponent", {}, small_terrain, {
        SET(Terrain, Resize(kGround * 2, 77.7f)), SET(Terrain, ResizeSplat(kGround * 2)), SET(Terrain, SetHeightScale(2.5f)),
        SET(Terrain, SetHeightAt(2, 3, 0.7f)), SET(Terrain, MutableHeights()[4] = 1.1f), SET(Terrain, SetHole(1, 2, true)),
        SET(Terrain, MutableHoles()[4] = 1), SET(Terrain, SetSettledFlow(2, {{0.1f, 0.2f}, {0.3f, 0.4f}, {0.5f, 0.6f}, {0.7f, 0.8f}})),
        SET(Terrain, MutableSplat()[9] = 44), SET(Terrain, SetSplatRGBA(4, std::vector<uint8_t>(4 * 4 * kGround * kGround, 11))),
        SET(Terrain, SetWaterPhysical(false)), SET(Terrain, SetWaterLevel(3.3f)), SET(Terrain, SetWaterDeepColor(glm::vec3(0.1f, 0.2f, 0.3f))),
        SET(Terrain, SetWaterShallowColor(glm::vec3(0.4f, 0.5f, 0.6f))), SET(Terrain, SetWaterWaveHeight(0.7f)),
        SET(Terrain, SetWaterWaveSpeed(2.2f)), SET(Terrain, SetWaterWaveScale(33.3f)), SET(Terrain, SetWaterClarity(7.7f)),
        SET(Terrain, SetWaterReflectivity(0.3f)), SET(Terrain, SetWaterToHorizon(true)), SET(Terrain, SetLayerPath(6, "assets/moss.png")),
        SET(Terrain, SetLayerMaterial(7, "assets/moss.mat")), SET(Terrain, SetTiling(5, 3.3f)), SET(Terrain, SetLayerMetallic(4, 0.3f)),
        SET(Terrain, SetLayerRoughness(3, 0.3f)), SET(Terrain, SetLayerNormalScale(2, 0.3f)), SET(Terrain, SetLayerRule(1, {})),
        SET(Terrain, SetTriplanar(true)), SET(Terrain, SetTriplanarSharpness(7.7f)), SET(Terrain, SetTilingVariation(0.3f)),
    });
    component("TerrainComponent", "without water", small_terrain, {SET(Terrain, SetWaterEnabled(false))});
    const auto with_stamp = [](scene::Entity& e) {
        small_terrain(e);
        auto& t = *e.GetComponent<Terrain>();
        t.MutableStamps().emplace_back();
        t.MutableSplines().emplace_back();
        t.SetStackBase(std::vector<float>(kGroundPoints, 0.3f), std::vector<uint8_t>(t.Splat().size(), 30), t.GetHeightScale());
    };
    component("TerrainComponent", "with a stamp and a road", with_stamp, {
        SET(Terrain, MutableStamps().emplace_back()), SET(Terrain, MutableSplines().emplace_back()),
        SET(Terrain, SetStackBase(std::vector<float>(kGroundPoints, 1.1f), {}, 1.0f)),
    });
    component("BiomeComponent", {}, [](scene::Entity& e) { small_terrain(e); e.AddComponent<Biomes>(); }, {
        SET(Biomes, SetMoisture({1.1f, 0.3f, 3.3f, 9})), SET(Biomes, MutableBiomes().emplace_back()),
    });
    component("FoliageComponent", {}, [](scene::Entity& e) { small_terrain(e); e.AddComponent<Foliage>(); }, {SET(Foliage, MutableLayers().emplace_back())});

    each_field<scene::MeshComponent>("MeshComponent", [](scene::Entity& e) { e.SetMesh("assets/chair.glb"); },
                                     [](scene::Entity& e, auto change) { change(*e.GetMeshComponent()); });
    each_field<scene::SkinnedMeshComponent>("SkinnedMeshComponent", [](scene::Entity& e) {
        auto& s = *e.GetSkinnedMeshComponent();
        s.gltf_path = "assets/guard.glb";
        s.attach_bone = "hand.R";
        s.drive_from_motion = s.drive_from_gameplay = true;
    }, [](scene::Entity& e, auto change) { change(*e.GetSkinnedMeshComponent()); });
    each_field<scene::ParticleEmitterComponent>("ParticleEmitterComponent", [](scene::Entity&) {}, [](scene::Entity& e, auto change) { change(*e.GetParticleEmitterComponent()); });
    each_field<scene::NpcAgentComponent>("NpcAgentComponent", [](scene::Entity&) {}, [](scene::Entity& e, auto change) { change(*e.GetNpcAgentComponent()); });
    each_field<scene::TerrainLayerRule>("TerrainLayerRule", small_terrain, [](scene::Entity& e, auto change) {
        auto& t = *e.GetComponent<Terrain>();
        scene::TerrainLayerRule rule = t.GetLayerRule(1);
        change(rule);
        t.SetLayerRule(1, rule);
    });
    each_field<scene::TerrainStamp>("TerrainStamp", with_stamp, [](scene::Entity& e, auto change) { change(e.GetComponent<Terrain>()->MutableStamps()[0]); });
    each_field<scene::TerrainSpline>("TerrainSpline", with_stamp, [](scene::Entity& e, auto change) { change(e.GetComponent<Terrain>()->MutableSplines()[0]); });
    const auto with_nature = [](scene::Entity& e) {
        small_terrain(e);
        e.AddComponent<Biomes>()->MutableBiomes().emplace_back();
        e.AddComponent<Foliage>()->MutableLayers().emplace_back().clump = 0.3f;      // in groves
    };
    each_field<scene::Biome>("Biome", with_nature, [](scene::Entity& e, auto change) { change(e.GetComponent<Biomes>()->MutableBiomes()[0]); });
    each_field<scene::MoistureSettings>("MoistureSettings", with_nature, [](scene::Entity& e, auto change) {
        scene::MoistureSettings m = e.GetComponent<Biomes>()->Moisture();
        change(m);
        e.GetComponent<Biomes>()->SetMoisture(m);
    });
    each_field<scene::FoliageLayer>("FoliageLayer", with_nature, [](scene::Entity& e, auto change) { change(e.GetComponent<Foliage>()->MutableLayers()[0]); });
    each_field<scene::TerrainLayerRule>("FoliageLayer::rule", with_nature, [](scene::Entity& e, auto change) { change(e.GetComponent<Foliage>()->MutableLayers()[0].rule); });
    each_of(scene::kFoliageKindCount, "kinds of plants", [&](scene::Entity& e, int i) {
        with_nature(e);
        e.GetComponent<Foliage>()->MutableLayers()[0].kind = static_cast<scene::FoliageKind>(i);
    });
    each_of(scene::TerrainStamp::kShapeCount, "shapes of a stamp", [&](scene::Entity& e, int i) { with_stamp(e); e.GetComponent<Terrain>()->MutableStamps()[0].shape = i; });
    each_of(scene::TerrainStamp::kBlendCount, "ways a stamp meets the ground", [&](scene::Entity& e, int i) { with_stamp(e); e.GetComponent<Terrain>()->MutableStamps()[0].blend = i; });
    each_of(scene::TerrainSpline::kKindCount, "kinds of splines", [&](scene::Entity& e, int i) { with_stamp(e); e.GetComponent<Terrain>()->MutableSplines()[0].kind = i; });
}

// ---------------------------------------------------------------------------
// Is there anything that can be set, and was not? The headers say what there is.
// ---------------------------------------------------------------------------

fs::path find_repo_root(const fs::path& exe_dir) {
    std::error_code ec;
    for (fs::path d = exe_dir; !d.empty(); d = d.parent_path()) {
        if (fs::is_directory(d / "engine" / "scene" / "include", ec) && fs::is_directory(d / "tools", ec)) return d;
        if (d == d.parent_path()) break;
    }
    return {};
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::string without_comments(const std::string& code) {
    std::string out;
    for (std::size_t i = 0; i < code.size(); ++i) {
        if (code.compare(i, 2, "//") == 0) i = std::min(code.find('\n', i), code.size());
        else if (code.compare(i, 2, "/*") == 0) { i = std::min(code.find("*/", i), code.size()) + 1; continue; }
        if (i < code.size()) out += code[i];
    }
    return out;
}

// The public functions of a class that are not const, without its constructors and the
// On... that the engine calls. `at`: where the class starts.
std::set<std::string> what_changes_it(const std::string& code, std::size_t at, const std::string& name) {
    std::set<std::string> out;
    std::string member;
    bool is_public = false;
    int depth = 0;
    const auto end_of_member = [&] {
        const std::size_t open = member.find('('), equals = member.find('=');
        const std::string text = std::exchange(member, {});
        if (!is_public || open == std::string::npos || equals < open) return;
        std::size_t from = open;
        while (from > 0 && (std::isalnum(static_cast<unsigned char>(text[from - 1])) || text[from - 1] == '_')) --from;
        const std::string function = text.substr(from, open - from);
        const std::string before = text.substr(0, from), after = text.substr(text.rfind(')'));
        if (function == name || before.find_first_of("~") != std::string::npos || before.find("operator") != std::string::npos ||
            text.find("operator") < open || before.find("static") != std::string::npos || after.find("const") != std::string::npos ||
            (function.size() > 2 && function.compare(0, 2, "On") == 0 && std::isupper(static_cast<unsigned char>(function[2]))))
            return;
        out.insert(function);
    };
    for (std::size_t i = code.find('{', at); i < code.size(); ++i) {
        const char c = code[i];
        // Among the parameters it is a default, "each = {}", and no body.
        if (c == '{' && depth == 1 && std::count(member.begin(), member.end(), '(') > std::count(member.begin(), member.end(), ')')) {
            i = std::min(code.find('}', i), code.size());
            continue;
        }
        if (c == '{') { ++depth; continue; }
        if (c == '}') {
            if (--depth == 0) break;
            if (depth == 1) end_of_member();
            continue;
        }
        if (depth != 1) continue;
        if (c == ';') { end_of_member(); continue; }
        if (c == ':' && member.find('(') == std::string::npos) {
            const std::size_t first = member.find_first_not_of(" \t\r\n");
            const std::string word = first == std::string::npos ? "" : member.substr(first);
            if (word == "public" || word == "private" || word == "protected") {
                is_public = word == "public";
                member.clear();
                continue;
            }
        }
        member += c;
    }
    return out;
}

void nothing_forgotten(const fs::path& root) {
    // What changes a component and is no setting of it.
    const std::map<std::string, std::set<std::string>> no_setting = {
        {"AudioSourceComponent", {"SetClipGuid" /* made from the path */, "SetPlaying" /* while the game runs */}},
        {"BiomeComponent", {"Touch", "Map"}},
        {"FoliageComponent", {"Touch", "Scatter", "ForgetScatter", "ForgetRegions"}},
        {"ScriptComponent", {"SetStatus" /* what came of running it */, "ClearParams"}},
        {"TerrainComponent",
         {"Flatten", "PaintSplatLocal", "ClearSettledFlow", "MarkDirty", "MarkAllDirty", "MarkDirtyRect", "ConsumeDirtyRect", "MarkSplatDirty",
          "MarkSplatRect", "ConsumeSplatRect"}},
        {"TransformComponent",      // of the object, which has them itself
         {"SetLocalPosition", "SetLocalRotation", "SetLocalScale", "SetWorldPosition", "SetWorldRotation"}},
        {"WaterComponent", {"ClearSeed", "ClearMask"}},
    };
    // Nothing makes one of these.
    const std::set<std::string> not_used = {"MeshRenderer", "SkinnedMeshRenderer", "LineRenderer"};

    std::vector<std::string> wrong;
    std::size_t classes = 0, functions = 0;
    std::vector<fs::path> headers;
    for (const auto& f : fs::directory_iterator(root / "engine" / "scene" / "include")) headers.push_back(f.path());
    std::sort(headers.begin(), headers.end());
    const std::string derived = " final : public Component";
    for (const auto& path : headers) {
        const std::string code = without_comments(read_text(path));
        if (code.find(": public Component") != std::string::npos && code.find(derived) == std::string::npos)
            wrong.push_back(path.filename().string() + " has a component that this check cannot read");
        for (std::size_t at = code.find(derived); at != std::string::npos; at = code.find(derived, at + 1)) {
            const std::size_t from = code.rfind(' ', at - 1) + 1;
            const std::string name = code.substr(from, at - from);
            if (not_used.count(name)) continue;
            ++classes;
            const auto& called = g_called[name];
            const auto exempt = no_setting.find(name);
            const std::set<std::string> there = what_changes_it(code, at, name);
            functions += there.size();
            for (const auto& f : there)
                if (!called.count(f) && (exempt == no_setting.end() || !exempt->second.count(f)))
                    wrong.push_back(name + "::" + f + " is not among the settings above: does a copy have what it sets?");
            if (exempt != no_setting.end())
                for (const auto& f : exempt->second)
                    if (!there.count(f)) wrong.push_back(name + "::" + f + " is an exception, and there is no such function");
        }
    }
    // The components that every object has: GetMeshComponent() and its like.
    const std::string entity = without_comments(read_text(root / "engine" / "scene" / "include" / "entity.h"));
    for (const auto& f : what_changes_it(entity, entity.find("class Entity : public"), "Entity")) {
        const std::string end = "Component";
        if (f.size() <= 3 + end.size() || f.compare(0, 3, "Get") != 0 || f.compare(f.size() - end.size(), end.size(), end) != 0) continue;
        ++classes;
        if (!g_called.count(f.substr(3))) wrong.push_back("Entity::" + f + ": its fields are not among those above");
    }
    check(classes >= 18 && functions >= 130, "(the headers have " + std::to_string(classes) + " components and " + std::to_string(functions) + " functions that change one)");
    check(wrong, "no setting of a component is missing above");
}

// ---------------------------------------------------------------------------
// 2. Gameplay components
// ---------------------------------------------------------------------------

template <typename T> T* part(editor::EcsSceneBridge& bridge, const Object& o, bool make = false) {
    const auto at = bridge.components_of(*o, make);
    if (!at) return nullptr;
    const auto e = static_cast<ecs::Entity>(at.entity);
    if (make && !at.world->has<T>(e)) at.world->add<T>(e, T{});
    return at.world->try_get<T>(e);
}

// Makes a component as different from a new one as its bytes allow: one more element in
// every list and text that is empty, and the lowest bit of every byte. A size that does
// not fit is not read, so nothing is taken over that would not come back.
std::size_t change_all(const ecs::AuthorableComponent& type, void* component) {
    std::size_t changed = 0;
    std::vector<uint8_t> now = ecs::serialize_authorable(type, component);
    const auto becomes = [&](const std::vector<uint8_t>& next) {
        ecs::deserialize_authorable(type, component, next.data(), next.size());
        if (ecs::serialize_authorable(type, component) == next) { now = next; ++changed; return true; }
        ecs::deserialize_authorable(type, component, now.data(), now.size());
        return false;
    };
    for (std::size_t i = 0; i < now.size(); ++i) {
        if (type.serialize && i + 4 <= now.size() && std::count(now.begin() + static_cast<std::ptrdiff_t>(i), now.begin() + static_cast<std::ptrdiff_t>(i) + 4, 0) == 4) {
            bool longer = false;
            for (std::size_t size = 1; size <= 96 && !longer; ++size) {
                auto next = now;
                next[i] = 1;
                next.insert(next.begin() + static_cast<std::ptrdiff_t>(i) + 4, size, 0);
                longer = becomes(next);
            }
            if (longer) { i += 3; continue; }
        }
        auto next = now;
        next[i] ^= 1;
        becomes(next);
    }
    return changed;
}

std::vector<std::string> without_save_id(std::vector<std::string> lines) {
    std::erase_if(lines, [](const std::string& l) { return l.compare(0, 8, "Save Id\t") == 0; });
    return lines;
}

void every_kind_of_gameplay() {
    std::printf("\n2. Gameplay components:\n");
    editor::EcsSceneBridge bridge;
    const Scene s = new_scene("kinds");
    bridge.sync_and_run(s);      // from here on it is this scene's
    std::vector<std::string> wrong;
    std::size_t kinds = 0, changes = 0;
    for (const auto& type : ecs::authorable_components()) {
        const std::string name = type.name;
        const Object o = s->CreateEntity(name);
        const auto at = bridge.components_of(*o, /*make=*/true);
        const auto e = static_cast<ecs::Entity>(at.entity);
        type.add(*at.world, e);
        const std::size_t changed = change_all(type, type.get(*at.world, e));
        if (changed == 0) wrong.push_back(name + ": nothing of it could be changed, so this says nothing about it");
        ++kinds;
        changes += changed;
        const auto original = bridge.components(*o);
        const Object copy = copy_beside(s, {o}, 1, &bridge).front();
        if (original.size() != 1) wrong.push_back(name + " is not in the text");
        else if (name != "Save Id" && bridge.components(*copy) != original) wrong.push_back(name + " is another one in the copy");
    }
    check(wrong, "a copy has each of the " + std::to_string(kinds) + " kinds as its original does (" + std::to_string(changes) + " values that are not the default)");
}

void gameplay() {
    editor::EcsSceneBridge bridge;
    const Scene s = new_scene("gameplay");
    bridge.sync_and_run(s);
    const Object guard = s->CreateEntity("Guard"), sword = s->CreateEntity("Sword");
    sword->SetParent(guard);
    part<ecs::Health>(bridge, guard, true)->current = 35.0f;
    part<ecs::Health>(bridge, sword, true)->current = 7.0f;
    bridge.sync_and_run(s);
    {
        const Object copy = copy_beside(s, {guard}, 1, &bridge).front();
        const Object below = copy->GetChildren().empty() ? nullptr : copy->GetChildren().front();
        const auto* h = part<ecs::Health>(bridge, copy);
        const auto* b = below ? part<ecs::Health>(bridge, below) : nullptr;
        check(h && h->current == 35.0f && b && b->current == 7.0f, "a guard and the sword below it, each with its own");
        if (h && b) {
            part<ecs::Health>(bridge, copy)->current = 1.0f;
            check(part<ecs::Health>(bridge, guard)->current == 35.0f, "and a change of the copy is none of the original");
            bridge.sync_and_run(s);
            check(part<ecs::Health>(bridge, copy)->current == 1.0f && part<ecs::Health>(bridge, below)->current == 7.0f, "also in the frame after it");
        }
    }
    {
        guard->SetActive(false);
        bridge.sync_and_run(s);
        const Object copy = copy_beside(s, {guard}, 1, &bridge).front();
        bridge.sync_and_run(s);
        const auto waiting = bridge.components_of(*copy);
        check(!copy->IsActive() && copy->GetChildren().front()->IsActive() && waiting && waiting.world != &bridge.world() &&
                  bridge.components(*copy) == bridge.components(*guard),
              "one that is switched off is copied switched off, and nothing runs for it");
        guard->SetActive(true);
        copy->SetActive(true);
        bridge.sync_and_run(s);
        const auto on = bridge.components_of(*copy);
        check(on.world == &bridge.world() && bridge.components(*copy) == bridge.components(*guard), "switched on, it is like the original");
    }
    {
        guard->KeepText().components = {"Weather Sense\t0011aabb"};
        guard->KeepText().component_ends = {{"Health", "0000803f"}};
        const auto lines = bridge.components(*guard);
        const Object copy = copy_beside(s, {guard}, 1, &bridge).front();
        check(lines.size() == 2 && lines[0].size() > 8 && lines[0].compare(lines[0].size() - 8, 8, "0000803f") == 0 && bridge.components(*copy) == lines,
              "what a newer version has added is copied too: a component, and a field of Health");
    }
    {
        // A saved game finds an object by this number.
        part<ecs::SaveId>(bridge, guard, true)->value = 40;
        const Object off = s->CreateEntity("Switched off");
        off->SetActive(false);
        part<ecs::SaveId>(bridge, off, true)->value = 90;
        const Objects copies = copy_beside(s, {guard}, 2, &bridge);
        const auto *a = part<ecs::SaveId>(bridge, copies[0]), *b = part<ecs::SaveId>(bridge, copies[1]);
        check(a && b && a->value == 91 && b->value == 92 && part<ecs::SaveId>(bridge, guard)->value == 40,
              "each copy gets a Save Id that nothing else has, the original keeps its own");
        check(without_save_id(bridge.components(*copies[0])) == without_save_id(bridge.components(*guard)), "the rest is the same");
        editor::EcsSceneBridge empty;
        const Scene alone = new_scene("alone");
        const Object first = alone->CreateEntity("Only one");
        empty.sync_and_run(alone);
        part<ecs::SaveId>(empty, first, true)->value = 1;
        const Object second = copy_beside(alone, {first}, 1, &empty).front();
        check(part<ecs::SaveId>(empty, second)->value > ecs::kSaveKeyPlayer, "and none of the numbers that the engine uses itself");

        bridge.update_gameplay(/*playing=*/true, /*paused=*/false, 0.0f);
        const Object in_play = copy_beside(s, {guard}, 1, &bridge).front();
        check(!part<ecs::SaveId>(bridge, in_play) && part<ecs::Health>(bridge, in_play), "made in Play it has none: a saved game could not make that object again");
        bridge.update_gameplay(/*playing=*/false, /*paused=*/false, 0.0f);
    }
    {
        editor::EcsSceneBridge second;
        const Scene there = new_scene("there");
        second.sync_and_run(there);
        const auto taken = copy_objects(*s, {guard}, &bridge);
        const Object in_other = paste_objects(there, taken, &second).front();
        check(without_save_id(second.components(*in_other)) == without_save_id(bridge.components(*guard)), "pasted into a scene of another editor window, it has them as well");
        const Object as_text = paste_objects(there, taken, nullptr).front();
        check(second.components(*as_text) == bridge.components(*guard), "and where nobody takes them they stay with the object as text");
    }
}

// Until 0.9.49 a placed prefab of a newer version left the lines of its components in the
// scene file, unread.
void in_the_scene_file(const fs::path& dir) {
    ecs::Health hurt;
    hurt.current = 30.0f;
    const std::string health = "Health\t" + ecs::to_hex(ecs::serialize_authorable(*ecs::find_authorable("Health"), &hurt));
    const std::string file = (dir / "lines.scene").string();
    std::ofstream(file, std::ios::binary) << "SCENE_VERSION=2\nSCENE_NAME=lines\nENTITY_COUNT=\n\n[ENTITY_x12]\nNAME=Door\nID=x12\nCOMPONENT=" << health
                                          << "\nCOMPONENT=Weather Sense\t0011\nCOMPONENT=no name\n\n";
    editor::EcsSceneBridge bridge;
    editor::EditorScene ed;
    ed.SetEcsBridge(&bridge);
    const Object door = ed.LoadScene(file) ? ed.GetScene()->GetEntityByName("Door") : nullptr;
    const auto* h = door ? part<ecs::Health>(bridge, door) : nullptr;
    check(h && h->current == 30.0f, "components that stand in a scene file itself are given to their object");
    const bool saved = ed.SaveScene(file);
    const std::string scene = read_text(file), with_it = read_text(file + ".gameplay");
    check(saved && scene.find("Health") == std::string::npos && scene.find("COMPONENT=no name\n") != std::string::npos &&
              with_it.find(health + "\nWeather Sense\t0011\n") != std::string::npos,
          "and saved where they belong, in its gameplay file");
}

// ---------------------------------------------------------------------------
// 3. Where copies go
// ---------------------------------------------------------------------------

// The scene as the hierarchy has it: the objects in their order, each with its children.
std::string rows(const Scene& s) {
    std::string out;
    for (const auto& e : s->GetEntities()) {
        out += (out.empty() ? "" : ", ") + e->GetName();
        std::string below;
        for (const auto& c : e->GetChildren()) below += (below.empty() ? "" : "|") + c->GetName();
        if (!below.empty()) out += "(" + below + ")";
    }
    return out;
}

struct Street {
    Scene  s = new_scene("street");
    Object house = add("House"), door = add("Door", house), handle = add("Handle", door), window = add("Window", house), tree = add("Tree");

    Object add(const char* name, const Object& parent = nullptr) {
        const Object o = s->CreateEntity(name);
        if (parent) o->SetParent(parent);
        return o;
    }
};

void where_they_go() {
    std::printf("\n3. Where copies go:\n");
    {
        const Street st;
        check(rows(st.s) == "House(Door|Window), Door(Handle), Handle, Window, Tree", "(a house with a door and a window, and a tree)");
        const Objects made = copy_beside(st.s, {st.house}, 1, nullptr);
        check(rows(st.s) == "House(Door|Window), Door(Handle), Handle, Window, House 2(Door|Window), Door(Handle), Handle, Window, Tree" && made.size() == 1,
              "the copy of the house comes right after it, with all that is below it");
        check(made[0]->GetName() == "House 2" && !made[0]->GetParent() && made[0]->GetPermanentId() == 0, "it is another object, called House 2");
        std::string first = said({st.house}), second = said(made);
        second.replace(second.find("House 2"), 7, "House");
        check(first == second && made[0]->GetPermanentId() != st.house->GetPermanentId(), "and apart from its name and its ID it is the same");
    }
    {
        const Street st;
        const Objects made = copy_beside(st.s, {st.door}, 1, nullptr);
        check(rows(st.s) == "House(Door|Door 2|Window), Door(Handle), Handle, Door 2(Handle), Handle, Window, Tree" && made[0]->GetParent() == st.house,
              "a door's copy is in the same house, next to the door");
    }
    {
        // Undo and redo as the editor does them.
        const Street st;
        const std::string before = rows(st.s);
        const Objects made = copy_beside(st.s, {st.door, st.window, st.handle}, 2, nullptr);
        const std::string after = rows(st.s);
        check(after == "House(Door|Door 2|Door 3|Window|Window 2|Window 3), Door(Handle), Handle, Door 2(Handle), Handle, Door 3(Handle), Handle, "
                       "Window, Window 2, Window 3, Tree",
              "two copies each of the door and the window; the handle was chosen too, and comes with its door");
        check(made.size() == 4 && made[0]->GetName() == "Door 2" && made[1]->GetName() == "Door 3" && made[2]->GetName() == "Window 2" && made[3]->GetName() == "Window 3",
              "all of the first, then of the next");
        editor::UndoRedoManager undo;
        undo.PushExecuted(std::make_unique<editor::ObjectsStep>(editor::ObjectsStep::Kind::Made, st.s, made, "Duplicate"));
        undo.Undo();
        const bool gone = rows(st.s) == before;
        undo.Redo();
        check(gone && rows(st.s) == after && st.s->GetEntityById(made[0]->GetId()) == made[0], "undo takes them out, redo puts the same ones back");
    }
    {
        // Objects of one parent need not follow each other in the list.
        const Scene s = new_scene();
        const Object cart = s->CreateEntity("Cart"), road = s->CreateEntity("Road"), wheel = s->CreateEntity("Wheel");
        wheel->SetParent(cart);
        copy_beside(s, {cart}, 1, nullptr);
        check(rows(s) == "Cart(Wheel), Cart 2(Wheel), Wheel, Road, Wheel", "a wheel that is somewhere else in the list is copied with its cart");
        const Street st;
        check(copy_beside(st.s, {road, nullptr}, 1, nullptr).empty() && copy_beside(st.s, {st.tree}, 0, nullptr).empty() && st.s->GetEntityCount() == 5,
              "what is not in the scene is not copied into it");
    }
    {
        const Scene s = new_scene();
        for (const char* n : {"Crate", "Crate 7", "Room 101", "7", "Crate 2b", "Tower 99999999999"}) s->CreateEntity(n);
        editor::CopyNames names(*s);
        check(names.next("Crate") == "Crate 8" && names.next("Crate") == "Crate 9" && names.next("Crate 7") == "Crate 10", "names go on where the numbers end");
        check(names.next("Room 101") == "Room 102" && names.next("7") == "7 2" && names.next("Crate 2b") == "Crate 2b 2" &&
                  names.next("Tower 99999999999") == "Tower 99999999999 2",
              "and only a number at the end counts as one");
        check(names.next("Lantern") == "Lantern" && names.next("Lantern") == "Lantern 2", "a name that is free stays as it is");
    }
    {
        editor::EcsSceneBridge bridge;
        const Scene s = new_scene();
        bridge.sync_and_run(s);
        const Object post = s->CreateEntity("Post"), lamp = s->CreateEntity("Lamp"), rope = s->CreateEntity("Rope");
        lamp->SetParent(post);
        rope->SetParent(post);
        lamp->AddComponent<Light>();
        for (const auto& o : {post, rope}) { o->AddComponent<Mesh>(); o->AddComponent<Collider>(); }
        part<ecs::Health>(bridge, post, true);
        const auto start = std::chrono::steady_clock::now();
        const auto made = copy_beside(s, {post}, 1000, &bridge);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        check(made.size() == 1000 && s->GetEntityCount() == 3003 && ms < 5000.0, "1000 copies of an object with two below it: " + std::to_string(static_cast<int>(ms + 0.5)) + " ms");
    }
}

// ---------------------------------------------------------------------------
// 4. Copy and Paste
// ---------------------------------------------------------------------------

bool near(const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < 1e-3f; }

void copy_and_paste() {
    std::printf("\n4. Copy and Paste:\n");
    const Scene s = new_scene("yard");
    const Object cart = s->CreateEntity("Cart"), lamp = s->CreateEntity("Lamp"), bulb = s->CreateEntity("Bulb"), post = s->CreateEntity("Post");
    lamp->SetParent(cart);
    bulb->SetParent(lamp);
    cart->GetTransform()->SetLocalPosition({10.0f, 0.0f, 5.0f});
    cart->GetTransform()->SetLocalRotation(glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
    cart->GetTransform()->SetLocalScale(glm::vec3(2.0f));
    lamp->GetTransform()->SetLocalPosition({1.0f, 3.0f, 0.0f});
    bulb->GetTransform()->SetLocalPosition({0.0f, 0.5f, 0.0f});
    lamp->AddComponent<Light>()->SetIntensity(3.0f);

    const auto copied = copy_objects(*s, {lamp}, nullptr);
    const glm::vec3 at = lamp->GetTransform()->GetWorldPosition(), bulb_at = bulb->GetTransform()->GetWorldPosition();
    const std::string was = said({lamp});
    check(copied.what == "Lamp" && rows(s) == "Cart(Lamp), Lamp(Bulb), Bulb, Post", "copying changes nothing");

    lamp->SetName("Broken lamp");
    lamp->GetComponent<Light>()->SetIntensity(0.0f);
    s->RemoveEntity(cart);
    const Object back = paste_objects(s, copied, nullptr).front();
    check(rows(s) == "Post, Lamp(Bulb), Bulb" && back->GetComponent<Light>()->GetIntensity() == 3.0f, "pasted, it is as it was when it was copied, though the original is gone");
    check(!back->GetParent() && near(back->GetTransform()->GetWorldPosition(), at) && near(back->GetTransform()->GetWorldScale(), glm::vec3(2.0f)) &&
              near(back->GetTransform()->GetWorldRotation() * glm::vec3(1.0f, 0.0f, 0.0f), {0.0f, 0.0f, -1.0f}) &&
              near(back->GetChildren()[0]->GetTransform()->GetWorldPosition(), bulb_at),
          "in the same place in the world, without the cart it hung on");
    paste_objects(s, copied, nullptr);
    check(rows(s) == "Post, Lamp(Bulb), Bulb, Lamp 2(Bulb), Bulb", "as often as you like");

    const Object child = paste_objects(s, copied, nullptr, post).front();
    check(child->GetParent() == post && child->GetTransform()->GetLocalPosition() == glm::vec3(1.0f, 3.0f, 0.0f) && said({child}).find("LIGHT_INTENSITY=3\n") != std::string::npos,
          "below another object it hangs as it did below its own");
    const Scene there = new_scene("there");
    std::string in_other = said(paste_objects(there, copied, nullptr, there->CreateEntity("Cart")));
    check(in_other == was, "and into another scene it comes with all it had");

    // World Streaming moves the world so that the camera stays near its middle.
    const glm::vec3 moved(-1000.0f, 0.0f, 500.0f);
    const Object far_away = s->CreateEntity("Far away"), below = s->CreateEntity("Below");
    below->SetParent(far_away);
    below->GetTransform()->SetLocalPosition({0.0f, 1.0f, 0.0f});
    far_away->GetTransform()->SetLocalPosition(glm::vec3(1003.0f, 0.0f, 7.0f) + moved);
    post->GetTransform()->SetLocalPosition(moved);
    const auto two = copy_objects(*s, {far_away, below, post}, nullptr, moved), on_child = copy_objects(*s, {below}, nullptr, moved);
    const Scene still = new_scene("still");
    const Objects both = paste_objects(still, two, nullptr);      // in the order of the scene they are from
    check(two.what == "2 objects" && both.size() == 2 && both[0]->GetName() == "Post" && near(both[0]->GetTransform()->GetWorldPosition(), {0.0f, 0.0f, 0.0f}) &&
              near(both[1]->GetTransform()->GetWorldPosition(), {1003.0f, 0.0f, 7.0f}) &&
              near(both[1]->GetChildren()[0]->GetTransform()->GetWorldPosition(), {1003.0f, 1.0f, 7.0f}),
          "copied while World Streaming has moved the world, they are where they belong in another scene");
    check(near(paste_objects(still, on_child, nullptr).front()->GetTransform()->GetWorldPosition(), {1003.0f, 1.0f, 7.0f}) &&
              near(paste_objects(s, two, nullptr, nullptr, 2.0f * moved).back()->GetTransform()->GetWorldPosition(), glm::vec3(1003.0f, 0.0f, 7.0f) + 2.0f * moved),
          "one that hung on another as well, and pasted when it has moved further");
    check(copy_objects(*s, {}, nullptr).empty() && copy_objects(*s, {cart}, nullptr).empty() && paste_objects(s, {}, nullptr).empty(), "nothing copied, nothing pasted");
}

// ---------------------------------------------------------------------------
// 5. Terrains
// ---------------------------------------------------------------------------

// All that is painted or sculpted, which lies in files beside a scene.
void sculpt(scene::Entity& e, float height, uint8_t paint) {
    auto& t = *e.GetComponent<Terrain>();
    t.SetHeightAt(1, 1, height);
    t.SetHole(3, paint % kGround, true);
    t.MutableSplat()[13] = paint;      // a layer of the upper four
    t.MutableSplat()[2] = paint;
    t.SetSettledFlow(2, std::vector<glm::vec2>(4, glm::vec2(height)));
    std::vector<float> under(kGroundPoints, 0.0f);
    under[5] = height;
    t.SetStackBase(std::move(under), {}, t.GetHeightScale());
    e.GetComponent<Biomes>()->MutableBiomes()[0].paint.assign(static_cast<std::size_t>(scene::kBiomeRes) * scene::kBiomeRes, paint);
    e.GetComponent<Foliage>()->MutableLayers()[0].mask.assign(static_cast<std::size_t>(scene::kFoliageMaskRes) * scene::kFoliageMaskRes, paint);
}

// A terrain that has one of everything.
Object full_terrain(const Scene& s, const char* name, float height, uint8_t paint) {
    const Object land = s->CreateEntity(name);
    small_terrain(*land);
    land->GetComponent<Terrain>()->MutableStamps().emplace_back();
    land->AddComponent<Biomes>()->MutableBiomes().emplace_back();
    land->AddComponent<Foliage>()->MutableLayers().emplace_back();
    sculpt(*land, height, paint);
    return land;
}

void terrains(const fs::path& dir) {
    std::printf("\n5. The ground of a terrain:\n");
    const Scene s = new_scene("land");
    const Object land = full_terrain(s, "Land", 2.5f, 90);

    const Object copy = copy_beside(s, {land}, 1, nullptr).front();
    copy->SetName("Land");
    const std::string first = said({land});
    check(said({copy}) == first && first.find("terrain_0.stack=") != std::string::npos && first.find("biome_0_0.paint=") != std::string::npos &&
              first.find("terrain_0.splat2=") != std::string::npos && first.find("foliage_0_0.mask=") != std::string::npos &&
              first.find("terrain_0.holes=") != std::string::npos && first.find("terrain_0.flow=") != std::string::npos,
          "the copy has all of it: heights, holes, paint, stamps, currents, biomes, plants");
    sculpt(*copy, -7.0f, 33);
    const std::string second = said({copy});
    check(said({land}) == first && second != first, "sculpting the copy leaves the first one alone");
    sculpt(*land, 1.0f, 60);
    check(said({copy}) == second && said({land}) != first, "and the other way round");
    sculpt(*land, 2.5f, 90);

    // Each has files of its own; and nothing asks for the files of the scene it came from.
    const std::string file = (dir / "land.scene").string();
    const std::string was[] = {said({land}), second};
    const bool saved = editor::SceneSerializer::SaveScene(file, s);
    const Scene again = editor::SceneSerializer::LoadScene(file);
    for (const auto& f : fs::directory_iterator(dir)) fs::remove(f.path());
    check(saved && again && said({again->GetEntities()[0]}) == was[0] && said({again->GetEntities()[1]}) == was[1], "saved and opened again, each has its own ground");
    const Object third = again ? copy_beside(again, {again->GetEntities()[1]}, 1, nullptr).front() : nullptr;
    if (third) third->SetName("Land");
    check(third && said({third}) == was[1], "one that came from a file is copied from memory: the file is gone by now");
}

// ---------------------------------------------------------------------------
// 6. The computer's clipboard
// ---------------------------------------------------------------------------

bool same(const editor::CopiedObjects& a, const editor::CopiedObjects& b) {
    return a.what == b.what && a.text.text == b.text.text && a.text.data == b.text.data &&
           std::equal(a.places.begin(), a.places.end(), b.places.begin(), b.places.end(), [](const auto& x, const auto& y) {
               return x.position == y.position && x.rotation == y.rotation && x.scale == y.scale && x.had_parent == y.had_parent;
           });
}

void clipboard() {
    std::printf("\n6. The computer's clipboard:\n");
    const Scene s = new_scene("workshop");
    const Object cart = s->CreateEntity("Cart"), wheel = s->CreateEntity("Wheel"), bolt = s->CreateEntity("Bolt");
    const Object hill = full_terrain(s, "Hill", 0.1f, 200);
    wheel->SetParent(cart);
    bolt->SetParent(wheel);
    cart->GetTransform()->SetLocalPosition({0.1f, -12345.678f, 3.0e-7f});
    cart->GetTransform()->SetLocalRotation(glm::normalize(glm::quat(0.3f, -0.7f, 0.2f, 0.6f)));
    bolt->AddComponent<Light>()->SetIntensity(0.7f);

    // Two editors, and what the computer's clipboard has.
    editor::ObjectClipboard here, there;
    std::string computer = here.put(copy_objects(*s, {cart}, nullptr));
    check(there.look(computer).empty() && same(there.copied(), here.copied()) && there.copied().what == "Cart", "what was copied in one editor is there in another one");
    const Scene other = new_scene("other");
    const Object first = paste_objects(other, there.copied(), nullptr).front();
    paste_objects(other, there.copied(), nullptr);
    check(rows(other) == "Cart(Wheel), Wheel(Bolt), Bolt, Cart 2(Wheel), Wheel(Bolt), Bolt" && said({first}) == said({cart}) &&
              first->GetTransform()->GetLocalPosition() == cart->GetTransform()->GetLocalPosition(),
          "pasted there twice, with all that is below it, and exactly where it was");

    std::string bytes;
    for (int i = 0; i < 256; ++i) bytes += static_cast<char>(i);
    bool exact = true;
    for (std::size_t n = 0; n <= bytes.size(); ++n) {
        editor::CopiedObjects c = here.copied();
        c.text.data["a|b"] = bytes.substr(bytes.size() - n);
        std::string note;
        exact &= same(editor::from_clipboard_text(editor::to_clipboard_text(c), note), c) && note.empty();
    }
    check(exact, "bytes of every value and any number of them get through");
    const editor::CopiedObjects land = copy_objects(*s, {hill, wheel}, nullptr);
    computer = here.put(land);
    there.look(computer);
    const Scene third = new_scene("third");
    const Objects both = paste_objects(third, there.copied(), nullptr);
    check(!land.text.data.empty() && same(there.copied(), land) && both.size() == 2 && said({both[1]}) == said({hill}), "a terrain comes with its ground and its paint");

    // It can go through a message, which ends lines in its own way.
    std::string note, sent = "GameWorldshaper objects 1\r\n";
    for (std::size_t i = computer.find('\n') + 1; i < computer.size(); ++i) sent += computer[i] == '\n' ? std::string("\r\n") : std::string(1, computer[i]);
    const Scene fourth = new_scene("fourth");
    check(said(paste_objects(fourth, editor::from_clipboard_text(sent, note), nullptr)) == said(both) && note.empty(), "lines may end as they do in Windows");

    there.look("Buy milk");
    there.look("");
    check(there.look(std::string("GameWorldshaper\0objects 1", 25)).empty() && same(there.copied(), land), "any other text there changes nothing: the last objects can still be pasted");

    // Left out, and said so. In the editor that has them nothing is missing.
    const std::string shortened = editor::to_clipboard_text(land, 100);
    editor::CopiedObjects flat = editor::from_clipboard_text(shortened, note);
    check(shortened.size() < land.text.text.size() + 300 && flat.text.data.empty() && flat.text.text == land.text.text && note.find("too large") != std::string::npos,
          "ground that is too large for the clipboard stays behind, and the user is told");
    check(here.look(computer).empty() && same(here.copied(), land), "the editor that copied it still has all of it");

    const std::string newer = "GameWorldshaper objects 2\nWHAT=Crate\nSHAPE=round\n";
    check(there.look(newer).find("newer version") != std::string::npos && there.copied().empty() && there.look(newer).find("newer version") != std::string::npos,
          "what a newer version has copied is not pasted, and the user is told each time");

    // Cut off anywhere, or with something else in it: it is refused, or makes objects.
    spdlog::set_level(spdlog::level::off);
    const Scene bin = new_scene("bin");
    std::string small = editor::to_clipboard_text(copy_objects(*s, {cart, wheel}, nullptr));
    std::size_t refused = 0, tries = 0;
    const auto attempt = [&](const std::string& text) {
        std::string why;
        const auto c = editor::from_clipboard_text(text, why);
        refused += c.empty();
        ++tries;
        if (c.empty() && why.empty()) return false;
        paste_objects(bin, c, nullptr);
        for (const auto& e : bin->GetEntities())
            if (!std::isfinite(glm::length(e->GetTransform()->GetWorldPosition()))) return false;
        bin->Clear();
        return true;
    };
    bool fine = true;
    for (std::size_t n = 0; n < small.size(); ++n) fine &= attempt(small.substr(0, n));
    std::uint32_t r = 7;
    const auto next = [&r] { return r = r * 1664525u + 1013904223u, r >> 8; };
    for (int i = 0; i < 3000; ++i) {
        std::string text = small;
        for (std::uint32_t k = next() % 4 + 1; k > 0; --k) {
            const std::size_t at = next() % text.size();
            switch (next() % 3) {
                case 0:  text[at] = static_cast<char>(next()); break;
                case 1:  text.erase(at, next() % 40); break;
                default: text.insert(at, text.substr(next() % text.size(), next() % 60)); break;
            }
        }
        fine &= attempt(text);
    }
    spdlog::set_level(spdlog::level::warn);
    check(fine && refused > 100 && refused < tries - 1000, "cut off or changed anywhere it does no harm: " + std::to_string(refused) + " of " + std::to_string(tries) + " are refused");
}

}  // namespace

int main(int, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);      // what was said before a crash is worth having
    spdlog::set_level(spdlog::level::warn);
    std::printf("=== objecttext_check ===\n\n");
    const fs::path dir = fs::temp_directory_path() / "gws_objecttext_check";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    every_setting();
    const fs::path root = find_repo_root(fs::absolute(fs::path(argv[0])).parent_path());
    if (root.empty()) std::printf("  SKIP the headers: they need a source checkout\n");
    else              nothing_forgotten(root);
    every_kind_of_gameplay();
    gameplay();
    in_the_scene_file(dir);
    where_they_go();
    copy_and_paste();
    terrains(dir);
    clipboard();

    fs::remove_all(dir, ec);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
