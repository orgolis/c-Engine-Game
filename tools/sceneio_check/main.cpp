// ============================================================================
// sceneio_check — a scene file gives back the scene that was saved.
//
// The scene format had no round-trip test, which is how particle emitters and
// NPC agents came to be missing from it entirely. Both components were added
// this phase, both were reflected specifically so they could be serialized, and
// neither was ever written: configure an emitter, save, reopen, and every
// setting was silently back at its default.
//
// reflectio_check covers the reflection layer. This covers the thing that was
// actually broken -- the WIRING. A library that round-trips perfectly and a
// serializer that never calls it look identical from the library's side.
//
// Every value here is deliberately non-default. Against defaults, a serializer
// that writes nothing and one that writes correctly give the same answer.
// ============================================================================
#include "scene_serializer.h"
#include "scene_words.h"

#include "assets/exact_numbers.h"
#include "audio_components.h"
#include "camera_component.h"
#include "collider_component.h"
#include "entity.h"
#include "entity_factory.h"
#include "foliage.h"
#include "biome.h"
#include "light_component.h"
#include "npc_agent_component.h"
#include "particle_emitter_component.h"
#include "scene.h"
#include "scene_component_reflect.h"
#include "skinned_mesh_component.h"
#include "transform.h"
#include "water_component.h"
#include "fog_volume_component.h"
#include "dry_volume_component.h"

#include "mesh_renderer_component.h"
#include "terrain_component.h"
#include "terrain_stamps.h"

#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <cstdio>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace schizo;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

namespace fs = std::filesystem;

std::string text_of(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// ---- the ground of two scenes in one folder ---------------------------------

// A terrain that uses every data file a scene can have, all of it from `v`.
std::shared_ptr<scene::Entity> add_ground(const std::shared_ptr<scene::Scene>& s, const std::string& name, int v) {
    auto e = s->CreateEntity(name);
    e->AddComponent<scene::TerrainComponent>();
    auto t = e->GetComponent<scene::TerrainComponent>();
    std::fill(t->MutableHeights().begin(), t->MutableHeights().end(), static_cast<float>(v));
    t->PaintSplatLocal(0.0f, 0.0f, 10.0f, v % 4, 1.0f, 0.0f);          // .splat
    t->PaintSplatLocal(20.0f, 0.0f, 10.0f, 4 + v % 4, 1.0f, 0.0f);     // .splat2
    t->SetHole(v, 3, true);
    t->SetSettledFlow(2, std::vector<glm::vec2>(4, glm::vec2(static_cast<float>(v))));
    scene::TerrainStamp hill;
    hill.shape = scene::TerrainStamp::Hill; hill.radius = 10.0f; hill.height = static_cast<float>(v);
    t->MutableStamps().push_back(hill);
    scene::rebuild_terrain_stack(*t);
    scene::Biome b;
    b.name = "Marsh";
    b.paint.assign(static_cast<size_t>(scene::kBiomeRes) * scene::kBiomeRes, static_cast<uint8_t>(v));
    e->AddComponent<scene::BiomeComponent>()->MutableBiomes() = {b};
    scene::FoliageLayer l;
    l.name = "Pines";
    l.mask.assign(static_cast<size_t>(scene::kFoliageMaskRes) * scene::kFoliageMaskRes, static_cast<uint8_t>(v));
    e->AddComponent<scene::FoliageComponent>()->MutableLayers() = {l};
    return e;
}

// Which `v` (1 to 3) each part of that terrain has: "22222222" when all of it is from 2.
std::string ground_of(const std::shared_ptr<scene::Scene>& s, const std::string& name = "Ground") {
    auto e = s ? s->GetEntityByName(name) : nullptr;
    auto t = e ? e->GetComponent<scene::TerrainComponent>() : nullptr;
    auto b = e ? e->GetComponent<scene::BiomeComponent>() : nullptr;
    auto f = e ? e->GetComponent<scene::FoliageComponent>() : nullptr;
    if (!t || !b || !f || b->Biomes().empty() || f->Layers().empty()) return "no ground";
    std::string r;
    const auto digit = [&](double v) { r += v >= 0.0 && v < 10.0 ? static_cast<char>('0' + static_cast<int>(v + 0.5)) : '?'; };
    digit(t->Heights().front());
    digit(t->StackBaseHeights().empty() ? -1.0 : t->StackBaseHeights()[t->StackBaseHeights().size() / 2]);
    int layer = -1, upper = -1, hole = -1;
    const std::vector<uint8_t> lower4 = t->SplatRGBA(0), upper4 = t->SplatRGBA(4);
    for (size_t p = 0; p < lower4.size() && layer < 0; ++p) if (p % 4 && lower4[p] > 200) layer = static_cast<int>(p % 4);
    for (size_t p = 0; p < upper4.size() && upper < 0; ++p) if (upper4[p] > 200) upper = static_cast<int>(p % 4);
    for (size_t i = 0; i < t->Holes().size() && hole < 0; ++i) if (t->Holes()[i]) hole = static_cast<int>(i % static_cast<size_t>(t->GetResolution()));
    digit(layer); digit(upper); digit(hole);
    digit(t->HasSettledFlow() ? t->SettledFlow()[0].x : -1.0);
    digit(b->Biomes()[0].paint.empty() ? -1.0 : b->Biomes()[0].paint[7]);
    digit(f->Layers()[0].mask.empty() ? -1.0 : f->Layers()[0].mask[7]);
    return r;
}

// ---- every number comes back as it was --------------------------------------

// Numbers that need all of a float's digits, the same ones in every run.
struct Odd {
    uint32_t state = 12345u;
    float operator()(float low, float high) {
        state = state * 1664525u + 1013904223u;
        return low + (high - low) * (static_cast<float>(state >> 8) / 16777216.0f);
    }
    glm::vec2 v2(float low, float high) { const float x = (*this)(low, high); return {x, (*this)(low, high)}; }
    glm::vec3 v3(float low, float high) { const glm::vec2 a = v2(low, high); return {a, (*this)(low, high)}; }
    glm::vec4 v4(float low, float high) { const glm::vec3 a = v3(low, high); return {a, (*this)(low, high)}; }
    template <class T> void fields(T& object) {
        for (const auto& f : gws::reflect::reflect<T>()->fields) {
            if (f.type_id == gws::reflect::type_id_of<float>())     gws::reflect::field_ref<float>(&object, f) = (*this)(0.1f, 90.0f);
            if (f.type_id == gws::reflect::type_id_of<glm::vec3>()) gws::reflect::field_ref<glm::vec3>(&object, f) = v3(-2.0f, 2.0f);
            if (f.type_id == gws::reflect::type_id_of<glm::vec4>()) gws::reflect::field_ref<glm::vec4>(&object, f) = v4(0.0f, 1.0f);
        }
    }
};

// One of everything a scene file can hold, with such numbers wherever there is one.
std::shared_ptr<scene::Scene> scene_of_odd_numbers() {
    auto s = std::make_shared<scene::Scene>("odd numbers");
    Odd odd;
    const auto object = [&](const std::string& name) {
        auto e = s->CreateEntity(name);
        e->GetTransform()->SetLocalPosition(odd.v3(-12000.0f, 12000.0f));
        e->GetTransform()->SetLocalRotation(glm::normalize(glm::quat(odd(0.1f, 1.0f), odd(-1.0f, 1.0f), odd(-1.0f, 1.0f), odd(-1.0f, 1.0f))));
        e->GetTransform()->SetLocalScale(odd.v3(0.001f, 40.0f));
        return e;
    };

    s->SetSkyIntensity(odd(0.1f, 3.0f));
    s->SetPutAwayBeyond(odd(60.0f, 2000.0f));
    scene::SceneAtmosphere a;
    a.fog = true;
    a.density = odd(0.001f, 0.1f); a.height_base = odd(-20.0f, 20.0f); a.height_falloff = odd(0.01f, 1.0f); a.range = odd(50.0f, 900.0f);
    a.colour = odd.v3(0.0f, 1.0f); a.ambient = odd.v3(0.0f, 1.0f);
    a.sun_scatter = odd(0.0f, 2.0f); a.anisotropy = odd(0.0f, 0.9f); a.back_scatter = odd(0.0f, 1.0f); a.local_lights = odd(0.0f, 3.0f);
    a.wisps = odd(0.0f, 1.0f); a.wisp_size = odd(1.0f, 30.0f); a.wind = odd.v3(-4.0f, 4.0f);
    a.foliage_wind = odd(0.1f, 3.0f); a.gusts = odd(0.1f, 2.0f); a.tree_stiffness = odd(0.5f, 2.0f);
    s->SetAtmosphere(a);
    scene::SceneLook look;
    for (const auto& f : scene::kLookFields) {
        if (f.flag) look.*f.flag = !(look.*f.flag);
        else look.*f.number = odd(f.low, f.high);
    }
    s->SetLook(look);

    for (const auto type : {scene::LightType::Directional, scene::LightType::Point, scene::LightType::Spot, scene::LightType::Area}) {
        auto l = object("Light " + std::to_string(static_cast<int>(type)))->AddComponent<scene::LightComponent>(type, "Light");
        l->SetTemperature(odd(1500.0f, 9500.0f)); l->SetColor(odd.v3(0.0f, 1.0f));
        l->SetIntensity(odd(0.1f, 90000.0f)); l->SetRange(odd(1.0f, 200.0f));
        l->SetSpotAngles(odd(5.0f, 30.0f), odd(31.0f, 80.0f)); l->SetSpotFalloff(odd(0.2f, 4.0f));
        l->SetShadowBias(odd(0.0001f, 0.01f), odd(0.0001f, 0.01f)); l->SetShadowFilterRadius(odd(0.6f, 4.0f));
        l->SetShadowPlanes(odd(0.02f, 0.5f), odd(20.0f, 400.0f)); l->SetVolumetricIntensity(odd(0.0f, 1.0f));
        l->SetAreaSize(odd.v2(0.1f, 9.0f));
    }
    auto m = object("Mesh")->AddComponent<scene::MeshRendererComponent>();
    m->SetColor(odd.v4(0.0f, 1.0f)); m->SetEmissive(odd.v3(0.0f, 9.0f)); m->SetAlphaCutoff(odd(0.0f, 1.0f));
    m->SetMetallic(odd(0.0f, 1.0f)); m->SetRoughness(odd(0.05f, 1.0f)); m->SetOcclusion(odd(0.0f, 1.0f));
    m->SetMaterialOverride(scene::MeshRendererComponent::kOverrideUv, true);
    m->SetUvScale(odd.v2(0.1f, 9.0f)); m->SetUvOffset(odd.v2(-1.0f, 1.0f));

    for (const auto shape : {scene::ColliderShape::Box, scene::ColliderShape::Sphere, scene::ColliderShape::Capsule, scene::ColliderShape::Plane}) {
        auto c = object("Collider " + std::to_string(static_cast<int>(shape)))->AddComponent<scene::ColliderComponent>(shape);
        c->SetHalfExtents(odd.v3(0.1f, 9.0f)); c->SetRadius(odd(0.1f, 9.0f)); c->SetHeight(odd(0.1f, 9.0f));
        c->SetPlaneNormal(odd.v3(0.1f, 1.0f)); c->SetOffset(odd.v3(-2.0f, 2.0f)); c->SetMass(odd(0.1f, 900.0f));
    }
    auto cam = object("Camera")->AddComponent<scene::CameraComponent>();
    cam->SetFOV(odd(30.0f, 110.0f)); cam->SetNearPlane(odd(0.01f, 0.5f)); cam->SetFarPlane(odd(200.0f, 90000.0f));
    cam->SetOrthographicSize(odd(1.0f, 50.0f)); cam->SetClearColor(odd.v4(0.0f, 1.0f));

    auto sound = object("Sound")->AddComponent<scene::AudioSourceComponent>();
    sound->SetVolume(odd(0.1f, 1.0f)); sound->SetPitch(odd(0.5f, 2.0f)); sound->SetRadius(odd(1.0f, 90.0f));
    object("Ear")->AddComponent<scene::AudioListenerComponent>()->SetMasterGain(odd(0.1f, 1.0f));

    auto* emitter = object("Emitter")->GetParticleEmitterComponent();
    odd.fields(*emitter); emitter->enabled = true;
    auto* agent = object("Agent")->GetNpcAgentComponent();
    odd.fields(*agent); agent->enabled = true;
    // Switched off, both keep what was set.
    auto* spare = object("Emitter, off")->GetParticleEmitterComponent();
    odd.fields(*spare); spare->enabled = false; spare->vfx_path = "smoke.vfx";
    auto* asleep = object("Agent, off")->GetNpcAgentComponent();
    odd.fields(*asleep); asleep->enabled = false; asleep->ability = "bite";
    auto* skin = object("Character")->GetSkinnedMeshComponent();
    odd.fields(*skin);
    skin->gltf_path = "hero.glb"; skin->attach_bone = "hand"; skin->drive_from_motion = true; skin->drive_from_gameplay = true;

    auto river = object("River")->AddComponent<scene::WaterComponent>();
    river->SetSize(odd.v2(5.0f, 90.0f)); river->SetDeepColor(odd.v3(0.0f, 1.0f)); river->SetShallowColor(odd.v3(0.0f, 1.0f));
    river->SetWaveHeight(odd(0.1f, 4.0f)); river->SetWaveSpeed(odd(0.1f, 9.0f)); river->SetWaveScale(odd(1.0f, 90.0f));
    river->SetClarity(odd(0.1f, 40.0f)); river->SetReflectivity(odd(0.0f, 1.0f)); river->SetSeed(odd.v2(-90.0f, 90.0f));
    river->SetPath({odd.v4(1.0f, 900.0f), odd.v4(1.0f, 900.0f), odd.v4(1.0f, 900.0f)});
    auto fog = object("Fog")->AddComponent<scene::FogVolumeComponent>();
    fog->SetSize(odd.v3(0.1f, 90.0f)); fog->SetColor(odd.v3(0.0f, 1.0f)); fog->SetDensity(odd(0.01f, 1.0f));
    fog->SetGlow(odd.v3(0.0f, 9.0f)); fog->SetEdge(odd(0.01f, 1.0f));
    object("Dry")->AddComponent<scene::DryVolumeComponent>()->SetSize(odd.v3(0.1f, 90.0f));

    auto ground = object("Ground");
    auto t = ground->AddComponent<scene::TerrainComponent>(33, odd(60.0f, 900.0f));
    t->SetHeightScale(odd(0.5f, 40.0f)); t->SetTriplanarSharpness(odd(1.0f, 15.0f)); t->SetTilingVariation(odd(0.0f, 1.0f));
    const auto rule = [&] {
        scene::TerrainLayerRule r;
        r.enabled = true;
        r.min_height = odd(-9.0f, 9.0f); r.max_height = odd(10.0f, 900.0f); r.height_blend = odd(0.1f, 9.0f);
        r.min_slope = odd(0.0f, 20.0f); r.max_slope = odd(21.0f, 89.0f); r.slope_blend = odd(0.1f, 9.0f);
        r.noise = odd(0.0f, 1.0f); r.noise_scale = odd(1.0f, 90.0f); r.weight = odd(0.1f, 9.0f);
        return r;
    };
    for (int i = 0; i < scene::kTerrainLayers; ++i) {
        t->SetTiling(i, odd(0.1f, 90.0f)); t->SetLayerMetallic(i, odd(0.0f, 1.0f)); t->SetLayerRoughness(i, odd(0.1f, 1.0f));
        t->SetLayerNormalScale(i, odd(0.0f, 4.0f)); t->SetLayerRule(i, rule());
    }
    t->SetWaterEnabled(true); t->SetWaterLevel(odd(-9.0f, 9.0f)); t->SetWaterDeepColor(odd.v3(0.0f, 1.0f)); t->SetWaterShallowColor(odd.v3(0.0f, 1.0f));
    t->SetWaterWaveHeight(odd(0.1f, 4.0f)); t->SetWaterWaveSpeed(odd(0.1f, 9.0f)); t->SetWaterWaveScale(odd(1.0f, 90.0f));
    t->SetWaterClarity(odd(0.1f, 40.0f)); t->SetWaterReflectivity(odd(0.0f, 1.0f));
    scene::TerrainStamp stamp;
    stamp.x = odd(-90.0f, 90.0f); stamp.z = odd(-90.0f, 90.0f); stamp.radius = odd(1.0f, 90.0f); stamp.height = odd(-9.0f, 90.0f);
    stamp.falloff = odd(0.1f, 1.0f); stamp.rotation = odd(0.0f, 360.0f); stamp.stretch = odd(0.5f, 2.0f); stamp.roughness = odd(0.0f, 1.0f);
    stamp.seed = 4294967295u;
    t->MutableStamps().push_back(stamp);
    scene::TerrainSpline spline;
    spline.shoulder = odd(0.1f, 9.0f);
    spline.points = {odd.v4(1.0f, 90.0f), odd.v4(1.0f, 90.0f)};
    t->MutableSplines().push_back(spline);
    scene::rebuild_terrain_stack(*t);
    auto biomes = ground->AddComponent<scene::BiomeComponent>();
    scene::MoistureSettings wet;
    wet.reach = odd(1.0f, 90.0f); wet.noise = odd(0.0f, 1.0f); wet.noise_scale = odd(1.0f, 90.0f);
    biomes->SetMoisture(wet);
    scene::Biome b;
    b.color = odd.v3(0.0f, 1.0f); b.fog_color = odd.v3(0.0f, 1.0f); b.min_height = odd(-9.0f, 9.0f); b.max_height = odd(10.0f, 90.0f);
    b.height_blend = odd(0.1f, 9.0f); b.min_moisture = odd(0.0f, 0.4f); b.max_moisture = odd(0.5f, 1.0f); b.moisture_blend = odd(0.0f, 1.0f);
    b.weight = odd(0.1f, 9.0f); b.ambient_scale = odd(0.1f, 2.0f); b.fog_scale = odd(0.1f, 9.0f); b.foliage = {odd(0.0f, 1.0f), odd(0.0f, 1.0f)};
    biomes->MutableBiomes() = {b};
    scene::FoliageLayer l;
    l.density = odd(0.1f, 9.0f); l.min_scale = odd(0.1f, 0.9f); l.max_scale = odd(1.0f, 3.0f); l.size = odd(0.5f, 12.0f); l.sink = odd(0.0f, 1.0f);
    l.rule = rule(); l.min_texture_weight = odd(0.0f, 1.0f); l.draw_distance = odd(20.0f, 900.0f);
    l.color_a = odd.v3(0.0f, 1.0f); l.color_b = odd.v3(0.0f, 1.0f);
    l.clump = odd(0.1f, 1.0f); l.clump_size = odd(5.0f, 90.0f); l.clump_scale = odd(0.0f, 1.0f); l.lean = odd(1.0f, 30.0f);
    l.width = odd(0.5f, 1.9f); l.width_jitter = odd(0.0f, 0.9f);
    l.branch_spread = odd(0.3f, 1.7f); l.branch_droop = odd(0.1f, 0.9f); l.crown_start = odd(0.3f, 1.7f); l.leafiness = odd(0.6f, 1.9f);
    ground->AddComponent<scene::FoliageComponent>()->MutableLayers() = {l};
    return s;
}

// The first line in which two files differ, or nothing.
std::string first_difference(const std::string& a, const std::string& b) {
    std::istringstream x(a), y(b);
    std::string l, r;
    while (true) {
        const bool more = static_cast<bool>(std::getline(x, l)), too = static_cast<bool>(std::getline(y, r));
        if (!more && !too) return {};
        if (more != too || l != r) return (more ? l : "(end)") + "  |  " + (too ? r : "(end)");
    }
}

// Files that somebody has changed by hand, or that a merge has.
void check_ids_by_hand() {
    using Io = editor::SceneSerializer;
    std::printf("\nIDs in a file changed by hand:\n");
    const fs::path dir = fs::temp_directory_path() / "gws_sceneio_ids";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string at = (dir / "a.scene").string();
    const auto load = [&](const std::string& objects) {
        std::ofstream(at, std::ios::binary) << "SCENE_VERSION=2\nSCENE_NAME=a\nENTITY_COUNT=\n\n" << objects;
        return Io::LoadScene(at);
    };
    const auto ids = [](const std::shared_ptr<scene::Scene>& s) {
        std::vector<uint64_t> v;
        if (s) for (const auto& e : s->GetEntities()) v.push_back(e->GetPermanentId());
        return v;
    };
    const std::string house = "[ENTITY_x70]\nNAME=House\nID=x70\n\n[ENTITY_x71]\nNAME=Door\nID=x71\nPARENT_ID=x70\n\n";
    auto s = load(house + house);                  // copied and pasted
    const auto twice = ids(s);
    check(twice.size() == 4 && twice[0] == 70 && twice[1] == 71 && twice[2] > 71 && twice[3] > 71 && twice[2] != twice[3], "a block copied in the file: the first one keeps the ID, the copy gets one of its own");
    check(s && s->GetEntities()[1]->GetParent() == s->GetEntities()[0] && s->GetEntities()[3]->GetParent() == s->GetEntities()[2], "and each door hangs on its own house");
    check(ids(load(house + house)) == twice, "the same one every time the file is read");
    s = load("[ENTITY_]\nNAME=No ID\n\n[ENTITY_]\nNAME=Nonsense\nID=xyz\nPARENT_ID=\nCOLLIDER_SHAPE=box\n\n[ENTITY_]\nNAME=Zero\nID=x0\n\n" + house);
    const auto odd = ids(s);
    check(odd.size() == 5 && odd[0] && odd[1] && odd[2] && odd[0] != odd[1] && odd[1] != odd[2] && odd[3] == 70, "an object without an ID, or with nonsense for one, gets one too, and the rest of the scene loads");
    s = load("[ENTITY_x5]\nNAME=Child\nID=x5\nPARENT_ID=x9\n\n[ENTITY_x6]\nNAME=Orphan\nID=x6\nPARENT_ID=x1234\n\n[ENTITY_x9]\nNAME=Parent\nID=x9\n\n");
    check(s && s->GetEntities()[0]->GetParent() == s->GetEntities()[2] && !s->GetEntities()[1]->GetParent(), "a parent may come later in the file; one that is not there is none");

    // What finds an object by its ID, while objects come and go.
    auto door = s->GetEntityByPermanentId(9);
    check(door && door->GetName() == "Parent" && !s->GetEntityByPermanentId(0) && !s->GetEntityByPermanentId(4), "an object is found by it");
    s->RemoveEntity(door);
    check(!s->GetEntityByPermanentId(9), "not when it is deleted");
    s->AddEntity(door);
    check(s->GetEntityByPermanentId(9) == door, "and again when that is undone");
    auto made = s->CreateEntity("New");
    check(made->GetPermanentId() == 0 && made->EnsurePermanentId() == made->EnsurePermanentId() && s->GetEntityByPermanentId(made->GetPermanentId()) == made, "a new object is found from when it has one");
    fs::remove_all(dir);
}

// An object below one that is switched off: what its own switch says.
void check_switches() {
    using Io = editor::SceneSerializer;
    std::printf("\nSwitched off by itself or by what is above it:\n");
    const fs::path dir = fs::temp_directory_path() / "gws_sceneio_switches";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string at = (dir / "a.scene").string();
    const auto state = [](const std::shared_ptr<scene::Scene>& s) {
        std::string t;
        if (s) for (const auto& e : s->GetEntities()) t += e->GetName() + (e->IsActive() ? "+" : "-") + (e->IsActiveInHierarchy() ? "+ " : "- ");
        return t;
    };
    auto s = std::make_shared<scene::Scene>("s");
    auto house = s->CreateEntity("House"), room = s->CreateEntity("Room"), lamp = s->CreateEntity("Lamp"), spare = s->CreateEntity("Spare");
    room->SetParent(house);
    lamp->SetParent(room);
    spare->SetParent(room);
    spare->SetActive(false);
    house->SetActive(false);
    check(Io::SaveScene(at, s) && state(Io::LoadScene(at)) == "House-- Room+- Lamp+- Spare-- ", "saved with the house off, each object keeps its own switch");

    // The editors up to 0.9.48 wrote every object below it as off. And a child
    // may stand before its parent.
    const auto old = [&](const char* first_line) {
        std::ofstream(at, std::ios::binary) << first_line <<
            "ENTITY_COUNT=5\n\n[ENTITY_0]\nNAME=Lamp\nID=3\nACTIVE=0\nPARENT_ID=2\n\n[ENTITY_1]\nNAME=House\nID=1\nACTIVE=0\n\n"
            "[ENTITY_2]\nNAME=Room\nID=2\nACTIVE=0\nPARENT_ID=1\n\n[ENTITY_3]\nNAME=Garden\nID=4\nACTIVE=1\n\n[ENTITY_4]\nNAME=Gnome\nID=5\nACTIVE=0\nPARENT_ID=4\n\n";
    };
    old("SCENE_NAME=s\n");
    auto back = Io::LoadScene(at);
    check(state(back) == "Lamp+- House-- Room+- Garden++ Gnome-- ", "an older file: what is below the house is off because of the house, the gnome by itself: " + state(back));
    if (back) back->GetEntityByName("House")->SetActive(true);
    check(state(back) == "Lamp++ House++ Room++ Garden++ Gnome-- ", "and comes on with it, as it did in the editor that wrote it");
    auto into = std::make_shared<scene::Scene>("placed");
    old("PREFAB_NAME=s\nPREFAB_VERSION=1\n");
    check(Io::LoadPrefab(at, into, nullptr) && state(into) == "Lamp+- House-- Room+- Garden++ Gnome-- ", "the same for an older prefab: " + state(into));
    old("SCENE_VERSION=2\nSCENE_NAME=s\n");
    check(state(Io::LoadScene(at)) == "Lamp-- House-- Room-- Garden++ Gnome-- ", "in a new file off means off by itself");
    fs::remove_all(dir);
}

void check_numbers() {
    using Io = editor::SceneSerializer;
    const fs::path dir = fs::temp_directory_path() / "gws_sceneio_numbers";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto at = [&](const char* name) { return (dir / name).string(); };

    auto s = scene_of_odd_numbers();
    // Same file name: the names of the data files begin with it.
    fs::create_directories(dir / "again");
    check(Io::SaveScene(at("a.scene"), s), "a scene of awkward numbers saves");
    auto back = Io::LoadScene(at("a.scene"));
    check(back != nullptr, "and loads");
    if (!back) return;
    const auto spare = std::as_const(*s->GetEntityByName("Emitter, off")).GetParticleEmitterComponent(), kept = std::as_const(*back->GetEntityByName("Emitter, off")).GetParticleEmitterComponent();
    const auto asleep = std::as_const(*s->GetEntityByName("Agent, off")).GetNpcAgentComponent(), still = std::as_const(*back->GetEntityByName("Agent, off")).GetNpcAgentComponent();
    check(*spare == *kept && *asleep == *still && !kept->enabled && !still->enabled, "a switched-off emitter and a switched-off agent keep their settings");
    size_t moved = 0;
    for (size_t i = 0; i < s->GetEntities().size(); ++i) {
        const auto was = s->GetEntities()[i]->GetTransform(), is = back->GetEntities()[i]->GetTransform();
        moved += was->GetLocalPosition() != is->GetLocalPosition() || was->GetLocalRotation() != is->GetLocalRotation() ||
                 was->GetLocalScale() != is->GetLocalScale();
    }
    check(moved == 0, "every object stands where it stood, to the last bit (" + std::to_string(moved) + " of " +
                          std::to_string(s->GetEntities().size()) + " moved)");
    check(Io::SaveScene((dir / "again" / "a.scene").string(), back), "(the loaded one saved again)");
    const std::string first = text_of(dir / "a.scene"), second = text_of(dir / "again" / "a.scene");
    check(first == second, "saving it again gives the same file: " + first_difference(first, second));
    std::string other;
    for (const auto& f : fs::directory_iterator(dir))
        if (f.is_regular_file() && text_of(f.path()) != text_of(dir / "again" / f.path().filename())) other += " " + f.path().filename().string();
    check(other.empty(), "and the same data files" + other);

    // A lamp's colour does not give way to the one its temperature makes.
    auto lamp = std::make_shared<scene::Scene>("lamp");
    lamp->CreateEntity("Red")->AddComponent<scene::LightComponent>(scene::LightType::Point, "Light")->SetColor(glm::vec3(0.9f, 0.1f, 0.05f));
    check(Io::SaveScene(at("lamp.scene"), lamp), "(a red lamp saved)");
    const auto lamp_of = [&](const char* name) {
        auto l = Io::LoadScene(at(name));
        auto e = l ? l->GetEntityByName("Red") : nullptr;
        auto c = e ? e->GetComponent<scene::LightComponent>() : nullptr;
        return c ? c->GetColor() : glm::vec3(-1.0f);
    };
    check(lamp_of("lamp.scene") == glm::vec3(0.9f, 0.1f, 0.05f), "a red lamp is still red after loading");
    std::string warm = text_of(dir / "lamp.scene");
    warm.erase(warm.find("LIGHT_COLOR="), warm.find("LIGHT_INTENSITY=") - warm.find("LIGHT_COLOR="));
    warm.replace(warm.find("LIGHT_TEMPERATURE="), std::string("LIGHT_TEMPERATURE=6500").size(), "LIGHT_TEMPERATURE=2000");
    std::ofstream(dir / "warm.scene", std::ios::binary) << warm;
    const glm::vec3 w = lamp_of("warm.scene");
    check(w.r > 0.9f && w.g < 0.7f && w.b < 0.2f, "one with nothing but a temperature shines in that");

    // Numbers a person typed, and those of an older file, stay as they are.
    std::string changed;
    for (const char* text : {"0", "-0", "1", "0.1", "0.7", "-12.5", "0.333333", "12345.6", "999999", "0.0001", "-4.37114e-08", "1e+20"}) {
        float v = 0.0f;
        if (!gws::assets::read_float(std::string(text), v) || gws::assets::float_text(v) != text) changed += std::string(" ") + text;
    }
    check(changed.empty(), "a number with six digits is written as it was read" + changed);
    check(gws::assets::float_text(100000000.0f) == "100000000", "a large round number is written out, not as 1e+08");

    s->SetSkyIntensity(1e-40f);
    back = Io::SaveScene(at("tiny.scene"), s) ? Io::LoadScene(at("tiny.scene")) : nullptr;
    check(back && back->GetSkyIntensity() == 1e-40f, "one tiny number does not stop a scene from loading");
    fs::remove_all(dir);
}

// The program again: every run of the editor numbers its objects from 1.
bool in_a_run_of_its_own(const char* self, const fs::path& file, int v) {
    std::string cmd = "\"" + std::string(self) + "\" --ground \"" + file.string() + "\" " + std::to_string(v);
#ifdef _WIN32
    cmd = "\"" + cmd + "\"";     // cmd.exe takes the outer pair off
#endif
    return std::system(cmd.c_str()) == 0;
}

void check_ground_of_each_scene(const char* self) {
    const fs::path dir = fs::temp_directory_path() / "gws_sceneio_ground";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto at = [&](const char* name) { return (dir / name).string(); };
    using Io = editor::SceneSerializer;

    // Two scenes, each made in a run of its own.
    check(in_a_run_of_its_own(self, dir / "north.scene", 1) && in_a_run_of_its_own(self, dir / "south.scene", 2),
          "(two scenes with a ground, saved into one folder)");
    const std::string north = ground_of(Io::LoadScene(at("north.scene"))), south = ground_of(Io::LoadScene(at("south.scene")));
    check(north == "11111111" && south == "22222222", "each scene has its own ground (" + north + ", " + south + ")");

    // A copy made with Save As, and changed.
    auto copy = Io::LoadScene(at("north.scene"));
    check(copy && Io::SaveScene(at("north, tried out.scene"), copy), "(a copy of one, made with Save As)");
    if (copy) {
        copy->RemoveEntity(copy->GetEntityByName("Ground"));
        add_ground(copy, "Ground", 3);
        check(Io::SaveScene(at("north, tried out.scene"), copy), "(its ground changed and saved)");
    }
    const std::string original = ground_of(Io::LoadScene(at("north.scene"))), changed = ground_of(Io::LoadScene(at("north, tried out.scene")));
    check(original == "11111111", "the original keeps its ground (" + original + ")");
    check(changed == "33333333", "and the copy has the new one (" + changed + ")");

    // Two in one scene, and a prefab with the scene's name.
    {
        auto s = std::make_shared<scene::Scene>("two");
        add_ground(s, "West", 1);
        add_ground(s, "East", 2);
        check(Io::SaveScene(at("tree.scene"), s), "(a scene with two terrains)");
        auto p = std::make_shared<scene::Scene>("prefab");
        check(Io::SavePrefab(at("tree.prefab"), add_ground(p, "Ground", 3), nullptr), "(and a prefab of the same name)");
        auto back = Io::LoadScene(at("tree.scene"));
        auto into = std::make_shared<scene::Scene>("into");
        Io::LoadPrefab(at("tree.prefab"), into, nullptr);
        const std::string got = ground_of(back, "West") + " " + ground_of(back, "East") + " " + ground_of(into);
        check(got == "11111111 22222222 33333333", "keep all three apart (" + got + ")");
    }

    // The names say which scene a file belongs to.
    std::string strays;
    for (const auto& f : fs::directory_iterator(dir)) {
        const std::string n = f.path().filename().string();
        bool named = false;
        for (const char* s : {"north.scene", "south.scene", "north, tried out.scene", "tree.scene", "tree.prefab"})
            named = named || n == s || n.rfind(std::string(s) + ".", 0) == 0;
        if (!named) strays += " " + n;
    }
    check(strays.empty(), "every data file is named after its scene" + strays);

    // A scene from before: its files are found, and saving it leaves them to
    // whoever else still reads them.
    {
        std::string old = text_of(at("north.scene"));
        std::vector<std::pair<std::string, std::string>> files;    // the name now -> as it was before
        for (const auto& f : fs::directory_iterator(dir)) {
            const std::string n = f.path().filename().string();
            if (n.rfind("north.scene.", 0) == 0) files.push_back({n, "terrain_11" + f.path().extension().string()});
        }
        for (const auto& [now, before] : files) {
            fs::rename(dir / now, dir / before);
            for (size_t i; (i = old.find(now)) != std::string::npos;) old.replace(i, now.size(), before);
        }
        std::ofstream(dir / "old.scene", std::ios::binary) << old;
        auto s = Io::LoadScene(at("old.scene"));
        check(files.size() == 8 && ground_of(s) == "11111111", "a scene with the old names still loads (" + ground_of(s) + ", " + std::to_string(files.size()) + " files)");
        const std::string heights = text_of(dir / "terrain_11.r32");
        if (s) {
            s->RemoveEntity(s->GetEntityByName("Ground"));
            add_ground(s, "Ground", 3);
            Io::SaveScene(at("old.scene"), s);
        }
        check(ground_of(Io::LoadScene(at("old.scene"))) == "33333333" && !heights.empty() && text_of(dir / "terrain_11.r32") == heights,
              "and saved again it has files of its own; the old ones are left alone");
    }
    fs::remove_all(dir);
}

// A terrain's files with more or fewer values than the terrain has: the scene was changed
// by hand, or the files were made with a program.
void check_ground_of_another_size() {
    std::printf("\nA terrain whose files have another size:\n");
    using Io = editor::SceneSerializer;
    using Terrain = scene::TerrainComponent;
    const fs::path dir = fs::temp_directory_path() / "gws_sceneio_size";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path file = dir / "map.scene", heights = dir / "map.scene.terrain_0.r32", holes = dir / "map.scene.terrain_0.holes", paint = dir / "map.scene.terrain_0.splat";
    const auto put = [](const fs::path& p, const void* bytes, size_t n) { std::ofstream(p, std::ios::binary).write(static_cast<const char*>(bytes), static_cast<std::streamsize>(n)); };

    // 8 cells: a height that says where it is, a hole in cell (6, 2), layer 3 along one side.
    const auto height = [](double x, double z) { return static_cast<float>(100.0 * z + 4.0 * x); };
    {
        auto s = std::make_shared<scene::Scene>("map");
        auto e = s->CreateEntity("Ground");
        e->AddComponent<Terrain>(8, 80.0f);
        auto t = e->GetComponent<Terrain>();
        for (int z = 0; z <= 8; ++z) for (int x = 0; x <= 8; ++x) t->SetHeightAt(x, z, height(x, z));
        t->SetHole(6, 2, true);
        t->ResizeSplat(16);
        for (int z = 0; z < 16; ++z) { auto* dot = &t->MutableSplat()[static_cast<size_t>(z * 16 + 15) * scene::kSplatChannels]; dot[0] = 0; dot[3] = 255; }
        check(Io::SaveScene(file.string(), s), "(a scene with a terrain of 8 cells)");
    }
    const std::string text = text_of(file), as_saved = text_of(heights);
    // The scene read again, and whether every point of its terrain has the height that belongs there.
    const auto read = [&](const std::string& scene_text, const char* what) {
        put(file, scene_text.data(), scene_text.size());
        auto s = Io::LoadScene(file.string());
        auto e = s ? s->GetEntityByName("Ground") : nullptr;
        auto t = e ? e->GetComponent<Terrain>() : nullptr;
        check(t != nullptr, std::string("(") + what + ")");
        return t ? t : std::make_shared<Terrain>(1, 1.0f);
    };
    const auto worst = [&](const Terrain& t) {
        double most = 0.0;
        const int res = t.GetResolution();
        for (int z = 0; z <= res; ++z) for (int x = 0; x <= res; ++x) most = std::max(most, std::abs(double(t.HeightAt(x, z)) - height(8.0 * x / res, 8.0 * z / res)));
        return most;
    };
    const auto with_cells = [&](const std::string& n) { std::string s = text; s.replace(s.find("TERRAIN_RES=8"), 13, "TERRAIN_RES=" + n); return s; };

    for (const char* cells : {"16", "24", "4", "20"}) {
        auto t = read(with_cells(cells), (std::string("TERRAIN_RES changed to ") + cells).c_str());
        const int res = t->GetResolution();
        const int hx = static_cast<int>(6.5 * res / 8), hz = static_cast<int>(2.5 * res / 8);
        check(res == std::atoi(cells) && worst(*t) < 1e-3, "its ground is the same, with " + std::string(cells) + " cells");
        check(t->HasHole(hx, hz) && !t->HasHole(res - 1, res - 1) && !t->HasHole(0, 0), "and the hole is where it was");
    }
    {
        auto t = read(with_cells("16"), "and saved with 16");
        auto s = std::make_shared<scene::Scene>("again");
        auto e = s->CreateEntity("Ground");
        e->AddComponent<Terrain>(16, 80.0f);
        e->GetComponent<Terrain>()->MutableHeights() = t->Heights();
        check(Io::SaveScene((dir / "again.scene").string(), s) && text_of(dir / "again.scene.terrain_0.r32").size() == 17u * 17u * 4u, "its file has 17 x 17 heights then");
    }
    {   // Heights that are no square: what is there is used, and the rest is flat.
        put(heights, as_saved.data(), 40 * 4);
        auto t = read(text, "a heights file cut short");
        bool right = t->GetResolution() == 8;
        for (int i = 0; i < 81 && right; ++i) right = t->Heights()[static_cast<size_t>(i)] == (i < 40 ? height(i % 9, i / 9) : 0.0f);
        check(right, "the heights it has are where they belong, and the rest is flat");
        put(heights, as_saved.data(), 0);
        check(worst(*read(text, "an empty one")) > 1.0, "an empty one is flat and breaks nothing");
        put(heights, as_saved.data(), as_saved.size());
    }
    {   // The paint: another number of dots, one that lies about it, and one that is missing.
        const auto layer3 = [](const Terrain& t, double u, double v) {
            const int r = t.SplatResolution();
            return int(t.Splat()[(static_cast<size_t>(v * r) * r + static_cast<size_t>(u * r)) * scene::kSplatChannels + 3]);
        };
        std::string small = "4\n";
        for (int i = 0; i < 16; ++i) small += i % 4 == 3 ? std::string("\0\0\0\xff", 4) : std::string("\xff\0\0\0", 4);
        put(paint, small.data(), small.size());
        auto t = read(text, "paint of 4 x 4 dots, fewer than a terrain has");
        check(t->SplatResolution() == 8 && layer3(*t, 0.9, 0.1) == 255 && layer3(*t, 0.9, 0.9) == 255 && layer3(*t, 0.6, 0.5) == 0, "it is where it was");
        for (const char* wrong : {"99999\nabc", "-3\n", "x", ""}) {
            put(paint, wrong, std::string(wrong).size());
            t = read(text, "broken paint");
            check(worst(*t) < 1e-3 && layer3(*t, 0.9, 0.9) == 0 && t->Splat()[0] == 255, "the terrain has its first layer everywhere");
        }
        fs::remove(paint);
        check(worst(*read(text, "and none at all")) < 1e-3, "that changes nothing on the ground");
    }
    fs::remove_all(dir);
}

}  // namespace

/// What is different between two versions of a scene, in words (the Git window).
void check_words() {
    const auto file = [](const std::string& p) { std::ifstream in(p, std::ios::binary); return std::string{std::istreambuf_iterator<char>(in), {}}; };
    const auto path = (std::filesystem::temp_directory_path() / "gws_words_check.scene").string();
    const auto saved = [&](const std::shared_ptr<scene::Scene>& s) {
        editor::SceneSerializer::SaveScene(path, s);
        return editor::FileVersion{file(path), file(path + ".gameplay")};
    };
    auto s    = std::make_shared<scene::Scene>("words");
    auto lamp = s->CreateEntity("Lamp");
    lamp->AddComponent<scene::LightComponent>();
    auto crate = s->CreateEntity("Crate");
    crate->AddComponent<scene::MeshRendererComponent>();
    const auto before = saved(s);
    check(editor::difference_of("a.scene", before, before).in_short == "no difference", "the same scene: no difference");
    const auto light = lamp->GetComponent<scene::LightComponent>();
    light->SetIntensity(light->GetIntensity() + 400.0f);
    s->CreateEntity("Tree");
    s->CreateEntity("Stone");
    const auto two = editor::difference_of("a.scene", before, saved(s));
    check(two.in_short == "2 objects added, 1 light changed", "two objects and a lamp: " + two.in_short);
    check(two.all.size() == 3, "each of them is named");
    crate->SetName("Box");
    crate->GetTransform()->SetLocalPosition({4.0f, 0.0f, 0.0f});
    const auto all = editor::difference_of("a.scene", before, saved(s)).all;
    const auto box = std::find_if(all.begin(), all.end(), [](const auto& o) { return o.object == "Box"; });
    check(box != all.end() && box->what == "was called Crate, moved", "another name and another place: " + (box == all.end() ? "not there" : box->what));
    const auto gone = editor::difference_of("a.scene", saved(s), before).in_short;
    check(gone == "2 objects deleted, 1 light changed, 1 object changed" || gone == "2 objects deleted, 1 object changed, 1 light changed" || gone.find("2 objects deleted") == 0, "the other way round: " + gone);
    check(editor::difference_of("a.mat", {"rough 0.5\nmetal 0\n", {}}, {"rough 0.7\nmetal 0\n", {}}).all.front().what == "rough 0.5 to 0.7", "a file of lines: the value that changed");
    check(editor::difference_of("a.scene", before, {}).in_short == "deleted", "a file that is gone");
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--ground") {
        auto s = std::make_shared<scene::Scene>("made elsewhere");
        add_ground(s, "Ground", std::atoi(argv[3]));
        return editor::SceneSerializer::SaveScene(argv[2], s) ? 0 : 1;
    }
    std::printf("=== sceneio_check ===\n\n");
    check_ids_by_hand();
    check_switches();
    check_words();
    check_ground_of_another_size();

    const std::string path =
        (std::filesystem::temp_directory_path() / "gws_sceneio_check.scene").string();
    std::vector<uint8_t> saved_splat;   // the Ground's eight-layer splat as saved (0.9.23)
    std::vector<float> saved_stack_base, saved_heights;   // the Ground under its stamps, and with them (0.9.24)

    // ---- build a scene worth saving -----------------------------------------
    {
        auto scn = std::make_shared<scene::Scene>("roundtrip");

        auto fire = scn->CreateEntity("Campfire");
        fire->GetTransform()->SetLocalPosition({3.0f, 1.0f, -2.0f});
        auto* pec = fire->GetParticleEmitterComponent();
        pec->enabled       = true;
        pec->emitting      = true;
        pec->spawn_rate    = 37.5f;
        pec->max_particles = 2048;
        pec->color_start   = glm::vec4(1.0f, 0.6f, 0.1f, 0.9f);
        pec->color_end     = glm::vec4(0.2f, 0.05f, 0.0f, 0.0f);

        auto guard = scn->CreateEntity("Guard");
        guard->GetTransform()->SetLocalPosition({-8.0f, 0.0f, 5.0f});
        auto* nac = guard->GetNpcAgentComponent();
        nac->enabled       = true;
        nac->target_name   = "Hero";      // NOT the default "Player"
        nac->sight_range   = 42.0f;
        nac->sight_fov_deg = 77.0f;
        nac->move_speed    = 6.5f;
        nac->patrol_radius = 12.0f;
        nac->attack_range  = 3.5f;
        nac->ability_index = 2;

        // Terrain per-layer surface. Values chosen to be nothing like the
        // defaults, so a field that silently fails to round-trip reads as its
        // default and the assertion catches it.
        // A river: one continuous surface along a path.
        auto river = scn->CreateEntity("River");
        if (auto wc = river->AddComponent<scene::WaterComponent>()) {
            wc->SetPath({glm::vec4(-10.0f, 4.0f, 2.5f, 3.3f), glm::vec4(0.0f, 5.0f, 2.25f, 3.3f), glm::vec4(12.5f, 6.0f, 1.75f, 3.6f)});
            wc->SetRiverBed(3);   // Meander (W6.3)
        }
        // A lake with a shape: water in an L, starting and ending dry.
        auto lake = scn->CreateEntity("Lake");
        if (auto wc = lake->AddComponent<scene::WaterComponent>()) {
            wc->SetSize(glm::vec2(10.0f, 8.0f));
            std::vector<uint8_t> m(5 * 4, 0);
            for (int x = 1; x < 4; ++x) m[1 * 5 + x] = 1;
            for (int z = 1; z < 4; ++z) m[z * 5 + 1] = 1;
            wc->SetMask(5, 4, m);
            wc->SetSeed(glm::vec2(-3.25f, 1.5f));
        }

        // A fog volume (0.9.3): a glowing sphere of tinted haze, nothing like the defaults.
        auto haze = scn->CreateEntity("Haze");
        if (auto fv = haze->AddComponent<scene::FogVolumeComponent>()) {
            fv->SetShape(scene::FogVolumeComponent::Shape::Sphere);
            fv->SetSize(glm::vec3(3.5f, 2.25f, 6.0f));
            fv->SetColor(glm::vec3(0.25f, 0.5f, 0.75f));
            fv->SetDensity(0.625f);
            fv->SetGlow(glm::vec3(1.5f, 0.0f, 3.25f));
            fv->SetEdge(0.875f);
        }
        // A dry volume (W6.2): an ellipsoid hull, not the default size.
        auto hull = scn->CreateEntity("Hull");
        if (auto dv = hull->AddComponent<scene::DryVolumeComponent>()) {
            dv->SetShape(scene::DryVolumeComponent::Shape::Ellipsoid);
            dv->SetSize(glm::vec3(2.5f, 1.25f, 7.5f));
        }

        auto ground = scn->CreateEntity("Ground");
        ground->AddComponent<scene::TerrainComponent>();
        auto tc = ground->GetComponent<scene::TerrainComponent>();
        tc->SetLayerPath(0, "assets/textures/rock.png");
        tc->SetLayerMetallic(0, 0.80f);
        tc->SetLayerRoughness(0, 0.15f);
        tc->SetLayerNormalScale(0, 2.50f);
        tc->SetTilingVariation(0.35f);   // 0.9.4
        {   // Settled water (W4.6): a 4x4 current, NaN where none.
            std::vector<glm::vec2> fl(16, glm::vec2(std::numeric_limits<float>::quiet_NaN()));
            fl[5] = glm::vec2(1.25f, -0.5f);
            tc->SetSettledFlow(4, fl);
        }
        tc->SetWaterEnabled(true);        // the sea, on to the horizon (W5.3)
        tc->SetWaterLevel(-1.5f);
        tc->SetWaterToHorizon(true);
        // Layers 4-7 (0.9.23): a painted upper layer goes to the .splat2
        // sidecar, and its surface keys use the same names as layers 0-3.
        tc->PaintSplatLocal(0.0f, 0.0f, 20.0f, 6, 1.0f, 0.0f);
        tc->PaintSplatLocal(30.0f, 10.0f, 12.0f, 2, 0.7f, 0.5f);
        tc->SetLayerPath(6, "assets/textures/moss.png");
        tc->SetLayerRoughness(6, 0.40f);
        tc->SetTiling(7, 42.0f);
        // Stamps and splines (0.9.24): saved as lines, with the ground beneath
        // in a sidecar, so they can still be moved after loading.
        {
            scene::TerrainStamp h;
            h.shape = scene::TerrainStamp::Hill; h.x = -20.0f; h.z = 15.0f; h.radius = 12.0f; h.height = 9.0f;
            h.name = "Hill, west";
            tc->MutableStamps().push_back(h);
            scene::TerrainSpline r;
            r.kind = scene::TerrainSpline::Ridge; r.shoulder = 5.0f;
            r.points = {glm::vec4(10, -30, 4, 3), glm::vec4(25, -10, 6, 2), glm::vec4(35, 20, 3, 3)};
            tc->MutableSplines().push_back(r);
            scene::rebuild_terrain_stack(*tc);
            saved_stack_base = tc->StackBaseHeights();
            // Sculpted after that, and saved without a shape having changed since.
            tc->SetHeightAt(5, 5, 2.5f);
            tc->MarkDirtyRect(5, 5, 5, 5);
            saved_heights = tc->Heights();
        }
        saved_splat = tc->Splat();
        // The scene's air (0.9.4): every field away from its default.
        {
            scene::SceneAtmosphere a;
            a.fog = true; a.density = 0.0125f; a.height_base = 12.5f; a.height_falloff = 0.25f; a.range = 220.0f;
            a.colour = glm::vec3(0.5f, 0.25f, 0.75f); a.ambient = glm::vec3(0.2f, 0.1f, 0.3f);
            a.sun_scatter = 1.5f; a.anisotropy = 0.3f; a.back_scatter = 0.45f; a.local_lights = 2.5f;
            a.wisps = 0.6f; a.wisp_size = 14.0f; a.wind = glm::vec3(-2.0f, 0.5f, 3.0f);
            scn->SetAtmosphere(a);
        }
        {
            // Foliage: every field of a layer away from its default, a model
            // path with a space, and a painted density mask.
            auto fc = ground->AddComponent<scene::FoliageComponent>();
            scene::FoliageLayer a;
            a.name = "Old pines";
            a.kind = scene::FoliageKind::Model;
            a.model_path = "assets/models/my pine.glb";
            a.color_a = glm::vec3(0.1f, 0.2f, 0.3f);
            a.color_b = glm::vec3(0.4f, 0.5f, 0.6f);
            a.density = 3.25f; a.min_scale = 0.6f; a.max_scale = 1.9f; a.size = 11.5f;
            a.align_to_slope = true; a.sink = 0.25f;
            a.rule.enabled = true; a.rule.min_height = 5.0f; a.rule.max_height = 55.0f; a.rule.max_slope = 33.0f; a.rule.noise = 0.35f;
            a.on_texture_layer = 2; a.min_texture_weight = 0.7f; a.draw_distance = 420.0f; a.seed = 77; a.casts_shadow = false;
            a.mask.assign(300u * 300u, 200);
            a.mask[1234] = 7;
            a.clump = 0.7f; a.clump_size = 55.0f; a.clump_seed = 9; a.clump_scale = 0.3f; a.lean = 12.0f; a.width = 1.3f; a.width_jitter = 0.25f;
            a.branch_spread = 0.45f; a.branch_droop = 0.8f; a.crown_start = 1.6f;
            a.leafiness = 1.5f; a.bark_material_path = "materials/bark_test.mat";   // 0.9.20
            scene::FoliageLayer b;
            b.name = "Grass";
            b.kind = scene::FoliageKind::Grass;
            b.material_path = "materials/moss stone.mat";   // 0.9.4, with a space
            fc->MutableLayers() = {a, b};
        }
        {
            auto bc = ground->AddComponent<scene::BiomeComponent>();
            scene::MoistureSettings ms;
            ms.reach = 55.0f; ms.noise = 0.4f; ms.noise_scale = 90.0f; ms.seed = 12;
            bc->SetMoisture(ms);
            scene::Biome m;
            m.name = "Salt marsh";
            m.color = glm::vec3(0.2f, 0.4f, 0.6f);
            m.min_height = -3.0f; m.max_height = 9.5f; m.height_blend = 1.5f;
            m.min_moisture = 0.65f; m.max_moisture = 0.95f; m.moisture_blend = 0.05f; m.weight = 2.5f; m.ground_layer = 3;
            m.foliage = {0.0f, 0.75f};
            m.atmosphere = true; m.ambient_scale = 0.6f; m.fog_scale = 4.0f; m.fog_color = glm::vec3(0.3f, 0.35f, 0.3f);
            m.paint.assign(static_cast<size_t>(scene::kBiomeRes) * scene::kBiomeRes, 0);
            m.paint[4321] = 99;
            scene::Biome h;
            h.name = "Peaks";
            bc->MutableBiomes() = {m, h};
        }
        tc->SetTiling(0, 48.0f);
        tc->SetTriplanar(true);
        tc->SetTriplanarSharpness(9.5f);
        {
            // A layer rule, every field away from its default.
            schizo::scene::TerrainLayerRule lr;
            lr.enabled = true;
            lr.min_height = 12.5f; lr.max_height = 80.25f; lr.height_blend = 3.5f;
            lr.min_slope = 20.0f; lr.max_slope = 70.0f; lr.slope_blend = 7.5f;
            lr.noise = 0.4f; lr.noise_scale = 33.0f; lr.weight = 2.5f;
            tc->SetLayerRule(2, lr);
        }
        tc->SetLayerMetallic(2, 0.30f);
        tc->SetLayerRoughness(2, 0.60f);

        // Material-instance overrides: a shared .mat plus this object's own
        // tint and UV. The mask and the values are separate state, so both are
        // pushed off their defaults.
        auto crate = scn->CreateEntity("Crate");
        crate->AddComponent<scene::MeshRendererComponent>();
        auto mrc = crate->GetComponent<scene::MeshRendererComponent>();
        check(mrc != nullptr, "the crate has a mesh renderer to override on");
        mrc->SetMaterialPath("assets/materials/wood.mat");
        using MR = scene::MeshRendererComponent;
        mrc->SetMaterialOverride(MR::kOverrideBaseColor, true);
        mrc->SetMaterialOverride(MR::kOverrideUv, true);
        mrc->SetColor(glm::vec4(0.9f, 0.2f, 0.1f, 1.0f));
        mrc->SetUvScale(glm::vec2(3.0f, 7.0f));
        mrc->SetUvOffset(glm::vec2(-0.25f, 0.5f));

        // The default-project contract: one Player root, one PlayerCamera.
        // First/third person is a playback mode that moves this SAME camera;
        // it must not be represented as two separately configurable cameras.
        auto player = scene::EntityFactory::CreatePlayer(
            scn, "Player", glm::vec3(0.0f, 1.0f, 3.0f));
        check(player != nullptr, "CreatePlayer produces a starter player");
        if (player) {
            check(player->GetComponent<scene::ColliderComponent>() != nullptr,
                  "the starter player has its playback collider");
            auto camera = scn->GetEntityByName("PlayerCamera");
            check(camera && camera->GetParent() == player,
                  "the single PlayerCamera is parented to Player");
            check(camera && camera->GetComponent<scene::CameraComponent>() != nullptr,
                  "PlayerCamera is a real CameraComponent");
            check(!scn->GetEntityByName("FirstPersonCamera") &&
                  !scn->GetEntityByName("ThirdPersonCamera"),
                  "CreatePlayer does not duplicate first/third-person cameras");

            int camera_children = 0;
            for (const auto& child : player->GetChildren())
                if (child && child->GetComponent<scene::CameraComponent>()) ++camera_children;
            check(camera_children == 1, "Player has exactly one camera child");
        }

        check(editor::SceneSerializer::SaveScene(path, scn), "the scene saves");

        // The ground beneath the stamps, byte for byte as releases since 0.9.24 read it.
        const auto  t = scn->GetEntityByName("Ground")->GetComponent<scene::TerrainComponent>();
        std::string want = "GWSSTACK1\n";
        const auto  put = [&](const void* data, size_t size) { want.append(static_cast<const char*>(data), size); };
        const uint32_t heights = 65 * 65, no_paint = 0;
        put(&heights, 4);
        put(saved_stack_base.data(), saved_stack_base.size() * sizeof(float));
        put(&no_paint, 4);
        check(t && text_of(path + ".terrain_0.stack") == want, "its .stack file has the form it always had");

        // Without that file the heights are the same, and shapes that add to the ground still come off.
        fs::rename(path + ".terrain_0.stack", path + ".away");
        const auto alone = editor::SceneSerializer::LoadScene(path);
        fs::rename(path + ".away", path + ".terrain_0.stack");
        const auto e = alone ? alone->GetEntityByName("Ground") : nullptr;
        const auto g = e ? e->GetComponent<scene::TerrainComponent>() : nullptr;
        bool same = g && g->Heights() == saved_heights && !scene::rebuild_terrain_stack(*g), off = same;
        if (g) {
            g->MutableStamps().clear();
            g->MutableSplines().clear();
            scene::rebuild_terrain_stack(*g);
            for (size_t i = 0; i < g->Heights().size(); ++i) off = off && std::fabs(g->Heights()[i] - (i == 5 * 65 + 5 ? 2.5f : 0.0f)) < 1e-4f;
        }
        check(same && off, "without that file the heights are as they were, and what adds to the ground still comes off");
    }

    // ---- load it back into a fresh scene ------------------------------------
    auto loaded = editor::SceneSerializer::LoadScene(path);
    check(loaded != nullptr, "and loads again");
    if (!loaded) {
        std::printf("\n%d passed, %d failed\nFAIL sceneio_check\n", g_pass, g_fail + 1);
        return 1;
    }

    // ---- starter player + single camera -------------------------------------
    // This is the bit that matters for a fresh project: saving main.scene must
    // preserve the one-camera contract before the user ever presses Play.
    {
        auto player = loaded->GetEntityByName("Player");
        auto camera = loaded->GetEntityByName("PlayerCamera");
        check(player != nullptr, "Player survives the scene round trip");
        check(player && player->GetComponent<scene::ColliderComponent>() != nullptr,
              "and keeps the collider Play mode needs");
        check(camera && player && camera->GetParent() == player,
              "PlayerCamera keeps its Player parent");
        check(camera && camera->GetComponent<scene::CameraComponent>() != nullptr,
              "PlayerCamera keeps its CameraComponent");
        check(!loaded->GetEntityByName("FirstPersonCamera") &&
              !loaded->GetEntityByName("ThirdPersonCamera"),
              "the scene round trip does not invent a second camera");

        int camera_children = 0;
        if (player) {
            for (const auto& child : player->GetChildren())
                if (child && child->GetComponent<scene::CameraComponent>()) ++camera_children;
        }
        check(camera_children == 1, "exactly one player camera survives the round trip");

        {
            auto g = loaded->GetEntityByName("Ground");
            auto fc = g ? g->GetComponent<scene::FoliageComponent>() : nullptr;
            const bool two = fc && fc->Layers().size() == 2;
            check(two, "a foliage component and its two layers survive");
            if (two) {
                const scene::FoliageLayer& l = fc->Layers()[0];
                check(l.name == "Old pines" && l.kind == scene::FoliageKind::Model && l.model_path == "assets/models/my pine.glb",
                      "a foliage layer's name, kind and model path (with a space) survive");
                check(std::fabs(l.color_a.y - 0.2f) < 1e-4f && std::fabs(l.color_b.z - 0.6f) < 1e-4f && std::fabs(l.density - 3.25f) < 1e-4f &&
                          std::fabs(l.min_scale - 0.6f) < 1e-4f && std::fabs(l.max_scale - 1.9f) < 1e-4f && std::fabs(l.size - 11.5f) < 1e-4f &&
                          l.align_to_slope && std::fabs(l.sink - 0.25f) < 1e-4f && std::fabs(l.draw_distance - 420.0f) < 1e-3f &&
                          l.seed == 77 && !l.casts_shadow && l.on_texture_layer == 2 && std::fabs(l.min_texture_weight - 0.7f) < 1e-4f,
                      "every number of a foliage layer survives");
                check(l.rule.enabled && std::fabs(l.rule.min_height - 5.0f) < 1e-4f && std::fabs(l.rule.max_slope - 33.0f) < 1e-4f &&
                          std::fabs(l.rule.noise - 0.35f) < 1e-4f,
                      "a foliage layer's placement rule survives");
                check(l.mask.size() == 300u * 300u && l.mask[1234] == 7 && l.mask[0] == 200 && l.mask.back() == 200,
                      "a painted foliage density mask survives, of any size");
                check(fc->Layers()[1].kind == scene::FoliageKind::Grass && fc->Layers()[1].mask.empty(),
                      "a layer that was never painted stays without a mask");
                check(fc->Layers()[1].material_path == "materials/moss stone.mat" && l.material_path.empty(),
                      "a layer's material survives (0.9.4); one without stays without");
                check(std::fabs(l.clump - 0.7f) < 1e-4f && std::fabs(l.clump_size - 55.0f) < 1e-3f && l.clump_seed == 9 &&
                          std::fabs(l.clump_scale - 0.3f) < 1e-4f && std::fabs(l.lean - 12.0f) < 1e-4f && std::fabs(l.width - 1.3f) < 1e-4f &&
                          std::fabs(l.width_jitter - 0.25f) < 1e-4f && fc->Layers()[1].clump == 0.0f && fc->Layers()[1].width == 1.0f,
                      "how a layer grows survives (0.9.18: groves, lean, width); a layer without keeps the defaults");
                check(std::fabs(l.branch_spread - 0.45f) < 1e-4f && std::fabs(l.branch_droop - 0.8f) < 1e-4f &&
                          std::fabs(l.crown_start - 1.6f) < 1e-4f && fc->Layers()[1].branch_spread == 1.0f &&
                          fc->Layers()[1].branch_droop == 0.0f && fc->Layers()[1].crown_start == 1.0f,
                      "a tree layer's crown survives (0.9.19: branch angle, droop, crown start); a layer without keeps the kind's own");
                check(std::fabs(l.leafiness - 1.5f) < 1e-4f && l.bark_material_path == "materials/bark_test.mat" &&
                          fc->Layers()[1].leafiness == 1.0f && fc->Layers()[1].bark_material_path.empty(),
                      "a tree layer's leafiness and bark material survive (0.9.20); a layer without keeps none");

                // A mask out of another program that is not square would be read as stripes.
                size_t masks = 0;
                for (const auto& f : std::filesystem::directory_iterator(std::filesystem::path(path).parent_path()))
                    if (f.path().extension() == ".mask" && f.path().filename().string().rfind(std::filesystem::path(path).filename().string(), 0) == 0 && ++masks)
                        std::ofstream(f.path(), std::ios::binary | std::ios::app) << 'x';
                auto again = editor::SceneSerializer::LoadScene(path);
                auto ground = again ? again->GetEntityByName("Ground") : nullptr;
                auto plants = ground ? ground->GetComponent<scene::FoliageComponent>() : nullptr;
                check(masks == 1 && plants && plants->Layers().size() == 2 && plants->Layers()[0].mask.empty(), "a mask that is not square is not taken");
            }
        }
        {
            auto g = loaded->GetEntityByName("Ground");
            auto bc = g ? g->GetComponent<scene::BiomeComponent>() : nullptr;
            const bool two = bc && bc->Biomes().size() == 2;
            check(two, "a biome component and its two biomes survive");
            if (two) {
                const scene::Biome& m = bc->Biomes()[0];
                check(m.name == "Salt marsh" && std::fabs(m.color.z - 0.6f) < 1e-4f && std::fabs(m.min_height + 3.0f) < 1e-4f &&
                          std::fabs(m.max_height - 9.5f) < 1e-4f && std::fabs(m.height_blend - 1.5f) < 1e-4f &&
                          std::fabs(m.min_moisture - 0.65f) < 1e-4f && std::fabs(m.max_moisture - 0.95f) < 1e-4f &&
                          std::fabs(m.moisture_blend - 0.05f) < 1e-4f && std::fabs(m.weight - 2.5f) < 1e-4f && m.ground_layer == 3,
                      "a biome's name, colour and where it is survive");
                check(m.foliage.size() == 2 && m.foliage[0] == 0.0f && std::fabs(m.foliage[1] - 0.75f) < 1e-4f && m.atmosphere &&
                          std::fabs(m.ambient_scale - 0.6f) < 1e-4f && std::fabs(m.fog_scale - 4.0f) < 1e-4f && std::fabs(m.fog_color.y - 0.35f) < 1e-4f,
                      "a biome's foliage and atmosphere survive");
                check(m.paint.size() == static_cast<size_t>(scene::kBiomeRes) * scene::kBiomeRes && m.paint[4321] == 99 && bc->Biomes()[1].paint.empty(),
                      "a painted biome area survives, and an unpainted biome stays unpainted");
                const scene::MoistureSettings& ms = bc->Moisture();
                check(std::fabs(ms.reach - 55.0f) < 1e-4f && std::fabs(ms.noise - 0.4f) < 1e-4f && std::fabs(ms.noise_scale - 90.0f) < 1e-4f && ms.seed == 12,
                      "the moisture settings survive");
            }
        }
    }

    // ---- the scene's air (0.9.4) -----------------------------------------------
    {
        const scene::SceneAtmosphere& a = loaded->GetAtmosphere();
        auto same1 = [](float x, float y) { return std::fabs(x - y) < 1e-4f; };
        auto same3 = [](const glm::vec3& x, const glm::vec3& y) { return glm::length(x - y) < 1e-4f; };
        check(a.fog && same1(a.density, 0.0125f) && same1(a.height_base, 12.5f) && same1(a.height_falloff, 0.25f) &&
                  same1(a.range, 220.0f),
              "the scene's fog comes back: on, density, height, falloff, range");
        check(same3(a.colour, glm::vec3(0.5f, 0.25f, 0.75f)) && same3(a.ambient, glm::vec3(0.2f, 0.1f, 0.3f)) &&
                  same1(a.sun_scatter, 1.5f) && same1(a.anisotropy, 0.3f) && same1(a.back_scatter, 0.45f) &&
                  same1(a.local_lights, 2.5f),
              "and its colour, sky light, sunlight, glow, back scatter, lamps");
        check(same1(a.wisps, 0.6f) && same1(a.wisp_size, 14.0f) && same3(a.wind, glm::vec3(-2.0f, 0.5f, 3.0f)),
              "and its wisps and wind");
    }

    // ---- terrain per-layer surface -----------------------------------------
    // Without these a terrain layer could only be dielectric and 0.95 rough,
    // because the fallback material hard-coded both -- so terrain could not be
    // made to reflect without authoring a .mat.
    if (auto ground = loaded->GetEntityByName("Ground")) {
        auto tc = ground->GetComponent<scene::TerrainComponent>();
        check(tc != nullptr, "the terrain entity round-trips");
        if (tc) {
            check(tc->GetTriplanar(), "triplanar survives the round trip");
            check(std::fabs(tc->GetTriplanarSharpness() - 9.5f) < 1e-3f,
                  "and its blend sharpness with it");
            check(std::fabs(tc->GetLayerMetallic(0)    - 0.80f) < 1e-3f, "layer 0 metallic survives");
            check(std::fabs(tc->GetLayerRoughness(0)   - 0.15f) < 1e-3f, "layer 0 roughness survives");
            check(std::fabs(tc->GetLayerNormalScale(0) - 2.50f) < 1e-3f, "layer 0 normal scale survives");
            check(std::fabs(tc->GetTilingVariation() - 0.35f) < 1e-3f, "the tiling's variation survives (0.9.4)");
            check(tc->SettledFlowRes() == 4 && tc->SettledFlow().size() == 16 && tc->SettledFlow()[5] == glm::vec2(1.25f, -0.5f) &&
                      std::isnan(tc->SettledFlow()[0].x),
                  "settled water's current survives the round trip (W4.6)");
            check(tc->IsWaterEnabled() && std::fabs(tc->GetWaterLevel() + 1.5f) < 1e-4f && tc->IsWaterToHorizon(),
                  "a terrain's sea and Sea to the horizon survive the round trip (W5.3)");
            {
                const schizo::scene::TerrainLayerRule& lr = tc->GetLayerRule(2);
                check(lr.enabled && std::fabs(lr.min_height - 12.5f) < 1e-3f && std::fabs(lr.max_height - 80.25f) < 1e-3f &&
                          std::fabs(lr.height_blend - 3.5f) < 1e-3f && std::fabs(lr.min_slope - 20.0f) < 1e-3f &&
                          std::fabs(lr.max_slope - 70.0f) < 1e-3f && std::fabs(lr.slope_blend - 7.5f) < 1e-3f &&
                          std::fabs(lr.noise - 0.4f) < 1e-3f && std::fabs(lr.noise_scale - 33.0f) < 1e-3f &&
                          std::fabs(lr.weight - 2.5f) < 1e-3f,
                      "a layer's placement rule survives, every field");
                check(!tc->GetLayerRule(1).enabled, "a layer with no rule still has none");
            }
            check(std::fabs(tc->GetLayerMetallic(2)    - 0.30f) < 1e-3f, "layer 2 metallic survives");
            check(std::fabs(tc->GetLayerRoughness(2)   - 0.60f) < 1e-3f, "layer 2 roughness survives");

            // The albedo path must be untouched by the surface keys sharing
            // its prefix. Not the trap it looks like -- starts_with demands an
            // '=' right after the key, so no collision is actually reachable,
            // and reversing the reader's key order leaves this passing. Kept
            // anyway: it costs nothing and it pins the round trip of a field
            // that sits next to five new ones.
            check(tc->GetLayerPath(0) == "assets/textures/rock.png",
                  "the albedo path did not swallow a surface key");

            // Untouched layers keep the historical look exactly.
            check(std::fabs(tc->GetLayerRoughness(1) - 0.95f) < 1e-3f,
                  "an untouched layer still defaults to the pre-0.7.6 roughness");
            check(std::fabs(tc->GetLayerMetallic(1)) < 1e-3f,
                  "and to dielectric");

            // Eight layers (0.9.23): the splat comes back byte for byte across
            // both files, and layers 4-7 keep their surface keys.
            check(tc->UsesUpperLayers() && tc->Splat() == saved_splat,
                  "all eight layers' paint survives, layers 4-7 through the .splat2 file (0.9.23)");
            check(tc->Stamps().size() == 1 && tc->Splines().size() == 1 && tc->Stamps()[0].name == "Hill, west" &&
                      tc->Splines()[0].points.size() == 3 && tc->Splines()[0].kind == scene::TerrainSpline::Ridge,
                  "terrain stamps and splines come back (0.9.24)");
            check(tc->StackBaseHeights() == saved_stack_base && tc->Heights() == saved_heights &&
                      !scene::rebuild_terrain_stack(*tc),
                  "with the ground beneath them, and no rebuild on load");
            {
                auto& st = tc->MutableStamps();
                st.clear();
                tc->MutableSplines().clear();
                scene::rebuild_terrain_stack(*tc);
                check(std::fabs(tc->HeightAt(5, 5) - 2.5f) < 1e-5f, "deleting them after a reload keeps what was sculpted before the save");
                tc->SetHeightAt(5, 5, 0.0f);
                bool flat = true;
                for (float v : tc->Heights()) if (std::fabs(v) > 1e-5f) flat = false;
                check(flat, "and gives back the flat ground");
            }
            check(tc->GetLayerPath(6) == "assets/textures/moss.png" &&
                      std::fabs(tc->GetLayerRoughness(6) - 0.40f) < 1e-3f &&
                      std::fabs(tc->GetTiling(7) - 42.0f) < 1e-3f,
                  "layers 6 and 7 keep their texture, roughness and tiling");
        }
    } else {
        check(false, "the terrain entity round-trips");
    }

    // ---- material instance overrides ---------------------------------------
    if (auto crate = loaded->GetEntityByName("Crate")) {
        auto mrc = crate->GetComponent<scene::MeshRendererComponent>();
        check(mrc != nullptr, "the overriding object round-trips");
        if (mrc) {
            using MR = scene::MeshRendererComponent;
            check(mrc->GetMaterialPath() == "assets/materials/wood.mat",
                  "it still points at the shared material");
            check(mrc->HasMaterialOverride(MR::kOverrideBaseColor), "its tint override survives");
            check(mrc->HasMaterialOverride(MR::kOverrideUv),        "its UV override survives");
            // The MASK is not the VALUES. A serializer that writes one and not
            // the other leaves an override switched on with a default value --
            // the object renders wrong rather than not at all, which is worse.
            check(std::fabs(mrc->GetColor().r - 0.9f) < 1e-3f,   "and the tint value with it");
            check(std::fabs(mrc->GetUvScale().y - 7.0f) < 1e-3f, "and the UV tiling");
            check(std::fabs(mrc->GetUvOffset().x + 0.25f) < 1e-3f,
                  "and a negative UV offset");
            // Nothing was silently switched on.
            check(!mrc->HasMaterialOverride(MR::kOverrideMetallic),
                  "an untouched field is NOT overridden");
            check(!mrc->HasMaterialOverride(MR::kOverrideRoughness),
                  "nor is another one");
        }
    } else {
        check(false, "the overriding object round-trips");
    }

    auto fire  = loaded->GetEntityByName("Campfire");
    auto guard = loaded->GetEntityByName("Guard");
    check(fire && guard, "with both entities present");
    if (!fire || !guard) {
        std::printf("\n%d passed, %d failed\nFAIL sceneio_check\n", g_pass, g_fail + 1);
        return 1;
    }

    // ---- the emitter came back ----------------------------------------------
    {
        const auto* pec = fire->GetParticleEmitterComponent();
        check(pec && pec->enabled, "the emitter survived the round trip at all");
        check(pec && std::abs(pec->spawn_rate - 37.5f) < 1e-3f,
              "with its spawn rate, not the default");
        check(pec && pec->max_particles == 2048u, "and its particle budget");
        check(pec && std::abs(pec->color_start.r - 1.0f) < 1e-3f &&
              std::abs(pec->color_end.a - 0.0f) < 1e-3f,
              "and both colours, including a zero alpha");
    }

    // ---- the river's path came back ----------------------------------------
    {
        auto river = loaded->GetEntityByName("River");
        auto wc = river ? river->GetComponent<scene::WaterComponent>() : nullptr;
        check(wc && wc->IsRiver() && wc->GetPath().size() == 3 &&
                  glm::length(wc->GetPath()[2] - glm::vec4(12.5f, 6.0f, 1.75f, 3.6f)) < 1e-4f,
              "a river keeps its path: every point, its level and its width");
    }

    // ---- the dry volume came back (W6.2) ----------------------------------------
    {
        auto hull = loaded->GetEntityByName("Hull");
        auto dv = hull ? hull->GetComponent<scene::DryVolumeComponent>() : nullptr;
        check(dv && dv->GetShape() == scene::DryVolumeComponent::Shape::Ellipsoid &&
                  glm::length(dv->GetSize() - glm::vec3(2.5f, 1.25f, 7.5f)) < 1e-4f,
              "a dry volume keeps its shape and size");
    }

    // ---- the fog volume came back ----------------------------------------------
    {
        auto haze = loaded->GetEntityByName("Haze");
        auto fv = haze ? haze->GetComponent<scene::FogVolumeComponent>() : nullptr;
        check(fv && fv->GetShape() == scene::FogVolumeComponent::Shape::Sphere &&
                  glm::length(fv->GetSize() - glm::vec3(3.5f, 2.25f, 6.0f)) < 1e-4f &&
                  glm::length(fv->GetColor() - glm::vec3(0.25f, 0.5f, 0.75f)) < 1e-4f &&
                  std::abs(fv->GetDensity() - 0.625f) < 1e-4f &&
                  glm::length(fv->GetGlow() - glm::vec3(1.5f, 0.0f, 3.25f)) < 1e-4f &&
                  std::abs(fv->GetEdge() - 0.875f) < 1e-4f,
              "a fog volume keeps its shape, size, colour, density, glow and edge");
    }

    // ---- the lake's shape came back -------------------------------------------
    {
        auto lake = loaded->GetEntityByName("Lake");
        auto wc = lake ? lake->GetComponent<scene::WaterComponent>() : nullptr;
        bool same = wc && wc->HasMask() && wc->GetMaskNx() == 5 && wc->GetMaskNz() == 4;
        if (same)
            for (int z = 0; z < 4; ++z)
                for (int x = 0; x < 5; ++x) {
                    const bool want = (z == 1 && x >= 1 && x < 4) || (x == 1 && z >= 1 && z < 4);
                    same = same && (wc->GetMask()[static_cast<size_t>(z) * 5 + x] != 0) == want;
                }
        // cell (3, 1) is water, (3, 3) is not: x 1..2 m right, z 0..2 m forward of the centre... per 2 m cells
        check(same && wc->IsWaterAt(2.0f, -2.0f) && !wc->IsWaterAt(2.0f, 3.0f) && !wc->IsWaterAt(6.0f, 0.0f),
              "a lake keeps its shape: water where it was, dry where it was not");
        check(wc && wc->HasSeed() && wc->GetSeed() == glm::vec2(-3.25f, 1.5f),
              "a lake keeps where it was filled from (its level can be changed later)");
        auto river = loaded->GetEntityByName("River");
        auto rwc = river ? river->GetComponent<scene::WaterComponent>() : nullptr;
        check(rwc && !rwc->HasSeed(), "water without a fill spot gets none");
        check(rwc && rwc->GetRiverBed() == 3 && wc && wc->GetRiverBed() == 0,
              "a river keeps its bed shape (W6.3); a lake has the default");
    }

    // ---- the agent came back -------------------------------------------------
    {
        const auto* nac = guard->GetNpcAgentComponent();
        check(nac && nac->enabled, "the NPC agent survived");
        check(nac && nac->target_name == "Hero",
              "including its target name — a std::string, which reflection "
              "cannot carry and the serializer writes itself");
        check(nac && std::abs(nac->sight_range - 42.0f) < 1e-3f &&
              std::abs(nac->attack_range - 3.5f) < 1e-3f,
              "and its perception and combat ranges");
        check(nac && nac->ability_index == 2, "and which ability it swings");
    }

    // ---- transforms still work ----------------------------------------------
    // Proof that adding these did not disturb what already worked.
    {
        check(glm::length(fire->GetTransform()->GetLocalPosition() -
                          glm::vec3(3.0f, 1.0f, -2.0f)) < 1e-3f,
              "and the transforms that already round-tripped still do");
    }

    // ---- a scene with neither is unchanged ----------------------------------
    // Both are written only when enabled, so existing scene files must not
    // start growing lines the moment this shipped.
    {
        auto plain = std::make_shared<scene::Scene>("plain");
        plain->CreateEntity("Box")->GetTransform()->SetLocalPosition({1.0f, 2.0f, 3.0f});
        // A terrain painted only with layers 0-3 keeps the pre-0.9.23 files.
        {
            auto g = plain->CreateEntity("Flat");
            g->AddComponent<scene::TerrainComponent>();
            g->GetComponent<scene::TerrainComponent>()->PaintSplatLocal(0.0f, 0.0f, 10.0f, 3, 1.0f, 0.0f);
        }
        const std::string p2 =
            (std::filesystem::temp_directory_path() / "gws_sceneio_plain.scene").string();
        editor::SceneSerializer::SaveScene(p2, plain);

        std::FILE* f = std::fopen(p2.c_str(), "rb");
        std::string text;
        if (f) {
            char buf[4096]; size_t n;
            while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
            std::fclose(f);
        }
        check(text.find("EMITTER.") == std::string::npos &&
              text.find("NPCAGENT.") == std::string::npos,
              "a scene using neither writes neither — existing files do not churn");
        check(text.find("FOG=") == std::string::npos && text.find("FOG_") == std::string::npos,
              "a scene with the default air writes no fog lines (0.9.4)");
        check(text.find("TERRAIN_SPLAT=") != std::string::npos && text.find("TERRAIN_SPLAT2") == std::string::npos,
              "a terrain using only layers 0-3 writes no second splat file (0.9.23)");
        std::filesystem::remove(p2);
    }

    check_ground_of_each_scene(argv[0]);
    check_numbers();

    std::filesystem::remove(path);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail) std::printf("FAIL sceneio_check\n");
    return g_fail ? 1 : 0;
}