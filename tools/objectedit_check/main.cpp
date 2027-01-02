// ============================================================================
// objectedit_check -- undo for what the Inspector changes on an object.
//
// An undo step is the lines of the object's text that are not the same any more
// (field_edits.h), so nobody writes anything for the undo of a new setting. It is
// there when the setting is in that text, and missing without a word when it is not.
// So the editor's source is read here: every setter the Inspector calls has to be in
// the table below, and what it sets has to be in the text.
//
// The table is then used the way a person would: hundreds of changes in a mixed order,
// each one a step, all of them undone and done again. After every single one the object
// has to say exactly what it said then. That covers the settings that have no line while
// they are at their default, and those that change another one.
//
// And one drag is one step, whatever happens in the middle of it: another object is
// selected, the panel is closed, somebody presses Ctrl+Z.
// ============================================================================
#include "field_edits.h"
#include "grid_change.h"
#include "object_edits.h"
#include "object_properties.h"
#include "scene_serializer.h"
#include "undo_redo_manager.h"

#include "audio_components.h"
#include "biome.h"
#include "camera_component.h"
#include "collider_component.h"
#include "dry_volume_component.h"
#include "entity.h"
#include "fog_volume_component.h"
#include "foliage.h"
#include "light_component.h"
#include "mesh_renderer_component.h"
#include "npc_agent_component.h"
#include "particle_emitter_component.h"
#include "scene.h"
#include "scene_component_reflect.h"
#include "script_component.h"
#include "skinned_mesh_component.h"
#include "terrain_brush.h"
#include "terrain_component.h"
#include "transform.h"
#include "transform_component.h"
#include "water_component.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace schizo::scene;
using namespace schizo::editor;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

std::string text_of(const Entity& o) { return SceneSerializer::WriteSettings(o); }

// The first line that is not the same, for a message.
std::string difference(const std::string& is, const std::string& should) {
    const auto c = changed_fields(is, should);
    return c.empty() ? "the same lines in another order" : "is " + c.front().before + "        should be " + c.front().after;
}

// ---- every setting the Inspector can change ---------------------------------

// `put` with 0 sets what a new component has, with 1 and 2 something else. `call` is how
// the Inspector's source does it.
struct Setting {
    std::string                       call;
    std::function<void(Entity&, int)> put;
};

template <class T>
T pick(int i, T a, T b, T c) { return i == 0 ? a : i == 1 ? b : c; }

// A member of one of the structs that every object has.
template <class S, class T>
Setting member(const char* call, S* (Entity::*of)(), T S::*m, T one, T two) {
    return {call, [=](Entity& o, int i) { (o.*of)()->*m = pick(i, S{}.*m, one, two); }};
}

// A setter of a component. It is not there in an object that has lost the component.
template <class C, class Put>
Setting setter(const char* call, Put put) {
    return {call, [put](Entity& o, int i) { if (const auto c = o.GetComponent<C>()) put(*c, i); }};
}

// A member of a terrain layer's rule, or of the moisture.
template <class T>
Setting rule(const char* call, T TerrainLayerRule::*m, T one, T two) {
    return setter<TerrainComponent>(call, [=](TerrainComponent& t, int i) {
        const int layer = i == 2 ? 5 : 1;
        TerrainLayerRule r = t.GetLayerRule(layer);
        r.*m = pick(i, TerrainLayerRule{}.*m, one, two);
        t.SetLayerRule(layer, r);
    });
}
Setting moisture(const char* call, float MoistureSettings::*m, float one, float two) {
    return setter<BiomeComponent>(call, [=](BiomeComponent& b, int i) {
        MoistureSettings s = b.Moisture();
        s.*m = pick(i, MoistureSettings{}.*m, one, two);
        b.SetMoisture(s);
    });
}

const std::vector<Setting>& settings() {
    using V2 = glm::vec2;
    using V3 = glm::vec3;
    using V4 = glm::vec4;
    using std::string;
    using Mr = MeshRendererComponent;
    using Li = LightComponent;
    using Co = ColliderComponent;
    using Ca = CameraComponent;
    using So = AudioSourceComponent;
    using Te = TerrainComponent;
    using Wa = WaterComponent;
    using Fo = FogVolumeComponent;
    using Dr = DryVolumeComponent;
    using Sc = ScriptComponent;
    using Smc = SkinnedMeshComponent;
    using Pec = ParticleEmitterComponent;
    using Nac = NpcAgentComponent;
    Smc* (Entity::*const rig_of)() = &Entity::GetSkinnedMeshComponent;
    Pec* (Entity::*const emitter_of)() = &Entity::GetParticleEmitterComponent;
    Nac* (Entity::*const npc_of)() = &Entity::GetNpcAgentComponent;
    static const std::vector<Setting> all = {
        {"selected_entity->SetName", [](Entity& o, int i) { o.SetName(pick<string>(i, "Entity", "Crate = 1", "Kiste \xC3\xA4")); }},
        {"selected_entity->SetActive", [](Entity& o, int i) { o.SetActive(i == 0); }},
        {"selected_entity->SetStaysWhenFar", [](Entity& o, int i) { o.SetStaysWhenFar(i != 0); }},
        {"(tag)", [](Entity& o, int i) { o.SetTag(pick<string>(i, "", "Enemy", "Loot")); }},
        {"transform->SetLocalPosition", [](Entity& o, int i) { o.GetTransform()->SetLocalPosition(pick(i, V3(0.0f), V3(1.1f, -2.2f, 3.3f), V3(1e5f, 0.1f, -7.0f))); }},
        {"transform->SetLocalRotation", [](Entity& o, int i) { o.GetTransform()->SetLocalRotation(pick(i, glm::quat(1, 0, 0, 0), glm::quat(V3(0.3f, 1.0f, -2.0f)), glm::quat(V3(-1.0f, 0.2f, 0.7f)))); }},
        {"transform->SetLocalScale", [](Entity& o, int i) { o.GetTransform()->SetLocalScale(pick(i, V3(1.0f), V3(0.3f, 2.0f, 1.7f), V3(12.0f))); }},
        {"(model)", [](Entity& o, int i) { o.GetMeshComponent()->mesh_path = pick<string>(i, "", "assets/models/crate.obj", "assets/models/a b.glb"); }},
        {"(model's own look)", [](Entity& o, int i) { o.GetMeshComponent()->use_asset_mesh = i == 0 ? MeshComponent{}.use_asset_mesh : !MeshComponent{}.use_asset_mesh; }},

        member("smc->gltf_path", rig_of, &Smc::gltf_path, string("assets/models/guard.glb"), string("assets/models/wolf.glb")),
        member("smc->clip_index", rig_of, &Smc::clip_index, 3, 7),
        member("smc->playing", rig_of, &Smc::playing, false, false),
        member("smc->speed", rig_of, &Smc::speed, 0.35f, -2.0f),
        member("(rig follows its motion)", rig_of, &Smc::drive_from_motion, true, true),
        member("(rig's clip at rest)", rig_of, &Smc::idle_clip, 2, 5),
        member("(rig's clip on the move)", rig_of, &Smc::move_clip, 4, 9),
        member("(rig moves above)", rig_of, &Smc::move_threshold, 0.4f, 1.1f),
        member("smc->drive_from_gameplay", rig_of, &Smc::drive_from_gameplay, true, true),
        member("smc->clips", rig_of, &Smc::clips, string("idle=Idle,walk=Walk"), string("run=Fast run")),
        member("smc->run_speed", rig_of, &Smc::run_speed, 4.4f, 6.1f),
        member("smc->upper_body", rig_of, &Smc::upper_body, string("spine_01"), string("Bip01 Spine")),
        member("smc->graph", rig_of, &Smc::graph, string("assets/animgraphs/guard.animgraph"), string("a.animgraph")),
        member("smc->attach_bone", rig_of, &Smc::attach_bone, string("hand_r"), string("Bip01 R Hand")),
        member("smc->attach_pos", rig_of, &Smc::attach_pos, V3(0.1f, 0.2f, -0.3f), V3(1.0f, 0.0f, 0.0f)),
        member("smc->attach_rot", rig_of, &Smc::attach_rot, V3(90.0f, 0.0f, 15.5f), V3(0.0f, 45.0f, 0.0f)),

        member("(particles on)", emitter_of, &Pec::enabled, true, true),
        member("(particles)", emitter_of, &Pec::spawn_rate, 37.5f, 8.0f),
        member("(particles at most)", emitter_of, &Pec::max_particles, decltype(Pec::max_particles)(64), decltype(Pec::max_particles)(4096)),
        member("pec->color_start", emitter_of, &Pec::color_start, V4(0.1f, 0.2f, 0.3f, 0.4f), V4(1.0f, 0.0f, 0.0f, 1.0f)),
        member("pec->color_end", emitter_of, &Pec::color_end, V4(0.5f, 0.6f, 0.7f, 0.8f), V4(0.0f)),
        member("(particle effect)", emitter_of, &Pec::vfx_path, string("assets/vfx/fire.vfx"), string("smoke.vfx")),
        member("(NPC on)", npc_of, &Nac::enabled, true, true),
        member("(NPC sees)", npc_of, &Nac::sight_range, 42.0f, 5.5f),
        member("nac->target_name", npc_of, &Nac::target_name, string("The other one"), string("$hostile")),
        member("nac->ability", npc_of, &Nac::ability, string("claw"), string("spit")),

        setter<Mr>("(shape of the surface)", [](Mr& c, int i) { c.SetMeshType(pick(i, MeshType::Cube, MeshType::Sphere, MeshType::Plane)); }),
        setter<Mr>("mr->SetColor", [](Mr& c, int i) { c.SetColor(pick(i, V4(1.0f), V4(0.1f, 0.2f, 0.3f, 0.4f), V4(1.0f, 0.5f, 0.0f, 1.0f))); }),
        setter<Mr>("mr->SetAlphaMode", [](Mr& c, int i) { c.SetAlphaMode(static_cast<AlphaMode>(i)); }),
        setter<Mr>("mr->SetAlphaCutoff", [](Mr& c, int i) { c.SetAlphaCutoff(pick(i, 0.5f, 0.2f, 0.9f)); }),
        setter<Mr>("mr->SetMetallic", [](Mr& c, int i) { c.SetMetallic(pick(i, 0.0f, 0.4f, 1.0f)); }),
        setter<Mr>("mr->SetRoughness", [](Mr& c, int i) { c.SetRoughness(pick(i, 1.0f, 0.3f, 0.05f)); }),
        setter<Mr>("mr->SetOcclusion", [](Mr& c, int i) { c.SetOcclusion(pick(i, 1.0f, 0.3f, 0.6f)); }),
        setter<Mr>("mr->SetEmissive", [](Mr& c, int i) { c.SetEmissive(pick(i, V3(0.0f), V3(1.0f, 0.4f, 0.1f), V3(0.2f))); }),
        setter<Mr>("mr->SetEmissiveIntensity", [](Mr& c, int i) { c.SetEmissiveIntensity(pick(i, 1.0f, 7.5f, 0.0f)); }),
        setter<Mr>("mr->SetAlbedoTexturePath", [](Mr& c, int i) { c.SetAlbedoTexturePath(pick<string>(i, "", "assets/textures/wood.png", "a.png")); }),
        setter<Mr>("mr->SetMaterialPath", [](Mr& c, int i) { c.SetMaterialPath(pick<string>(i, "", "assets/materials/stone.mat", "b.mat")); }),
        setter<Mr>("mr->SetOverrideAssetMaterial", [](Mr& c, int i) { c.SetOverrideAssetMaterial(i != 0); }),
        setter<Mr>("mr.SetSlotMaterial", [](Mr& c, int i) { c.SetSlotMaterial("Oak, dark|old", pick<string>(i, "", "assets/materials/stone.mat", "b.mat")); }),
        setter<Mr>("mr->SetMaxViewDistance", [](Mr& c, int i) { c.SetMaxViewDistance(pick(i, 0.0f, 120.0f, 35.5f)); }),
        setter<Mr>("mr->SetMaterialOverrides", [](Mr& c, int i) { c.SetMaterialOverrides(pick(i, 0u, 3u, 16u)); }),
        setter<Mr>("mr->SetMaterialOverride", [](Mr& c, int i) { c.SetMaterialOverride(Mr::kOverrideRoughness, i != 0); }),
        setter<Mr>("mr->SetUvScale", [](Mr& c, int i) { c.SetUvScale(pick(i, V2(1.0f), V2(4.0f, 2.0f), V2(0.5f))); }),
        setter<Mr>("mr->SetUvOffset", [](Mr& c, int i) { c.SetUvOffset(pick(i, V2(0.0f), V2(0.25f, 0.5f), V2(-1.0f, 0.0f))); }),

        setter<Li>("light_comp->SetEnabled", [](Li& c, int i) { c.SetEnabled(i == 0); }),
        setter<Li>("light_comp->SetColor", [](Li& c, int i) { c.SetColor(pick(i, V3(1.0f), V3(0.9f, 0.5f, 0.1f), V3(0.2f, 0.3f, 1.0f))); }),
        setter<Li>("light_comp->SetIntensity", [](Li& c, int i) { c.SetIntensity(pick(i, 1.0f, 3.5f, 0.0f)); }),
        setter<Li>("light_comp->SetTemperature", [](Li& c, int i) { c.SetTemperature(pick(i, 6500.0f, 2700.0f, 9000.0f)); }),
        setter<Li>("light_comp->SetRange", [](Li& c, int i) { c.SetRange(pick(i, Li().GetRange(), 33.0f, 4.0f)); }),
        setter<Li>("light_comp->SetSpotAngles", [](Li& c, int i) { const V2 d = Li().GetSpotAngles(); c.SetSpotAngles(pick(i, d.x, 10.0f, 25.0f), pick(i, d.y, 60.0f, 80.0f)); }),
        setter<Li>("light_comp->SetCookiePath", [](Li& c, int i) { c.SetCookiePath(pick<string>(i, "", "assets/textures/blinds.png", "c.png")); }),
        setter<Li>("light_comp->SetAreaSize", [](Li& c, int i) { c.SetAreaSize(pick(i, Li().GetAreaSize(), V2(3.0f, 0.5f), V2(7.0f))); }),
        setter<Li>("light_comp->SetTwoSided", [](Li& c, int i) { c.SetTwoSided(i != 0); }),
        setter<Li>("light_comp->SetCastShadow", [](Li& c, int i) { c.SetCastShadow(i == 0); }),
        setter<Li>("light_comp->SetShadowFilterRadius", [](Li& c, int i) { c.SetShadowFilterRadius(pick(i, Li().GetShadowFilterRadius(), 0.0f, 4.5f)); }),
        setter<Li>("light_comp->SetShadowQuality", [](Li& c, int i) { c.SetShadowQuality(pick(i, Li().GetShadowQuality(), schizo::scene::ShadowQuality::Low, schizo::scene::ShadowQuality::High)); }),

        setter<Co>("collider->SetShape", [](Co& c, int i) { c.SetShape(pick(i, ColliderShape::Box, ColliderShape::Capsule, ColliderShape::Plane)); }),
        setter<Co>("collider->SetHalfExtents", [](Co& c, int i) { c.SetHalfExtents(pick(i, V3(0.5f), V3(1.0f, 2.0f, 3.0f), V3(0.1f))); }),
        setter<Co>("collider->SetRadius", [](Co& c, int i) { c.SetRadius(pick(i, 0.5f, 1.25f, 0.05f)); }),
        setter<Co>("collider->SetHeight", [](Co& c, int i) { c.SetHeight(pick(i, 1.0f, 2.2f, 0.0f)); }),
        setter<Co>("(collider's normal)", [](Co& c, int i) { c.SetPlaneNormal(pick(i, V3(0, 1, 0), V3(1, 0, 0), V3(1, 1, 0))); }),
        setter<Co>("collider->SetOffset", [](Co& c, int i) { c.SetOffset(pick(i, V3(0.0f), V3(0.0f, 0.9f, 0.0f), V3(-1.0f))); }),
        setter<Co>("collider->SetTrigger", [](Co& c, int i) { c.SetTrigger(i != 0); }),
        setter<Co>("collider->SetDynamic", [](Co& c, int i) { c.SetDynamic(i != 0); }),
        setter<Co>("collider->SetMass", [](Co& c, int i) { c.SetMass(pick(i, 1.0f, 80.0f, 0.2f)); }),
        setter<Co>("collider->SetFriction", [](Co& c, int i) { c.SetFriction(pick(i, 0.5f, 0.0f, 1.0f)); }),
        setter<Co>("collider->SetBounce", [](Co& c, int i) { c.SetBounce(pick(i, 0.2f, 0.0f, 0.95f)); }),

        setter<Ca>("cam->SetProjection", [](Ca& c, int i) { c.SetProjection(i == 0 ? CameraProjection::Perspective : CameraProjection::Orthographic); }),
        setter<Ca>("cam->SetFOV", [](Ca& c, int i) { c.SetFOV(pick(i, 60.0f, 90.0f, 25.0f)); }),
        setter<Ca>("cam->SetOrthographicSize", [](Ca& c, int i) { c.SetOrthographicSize(pick(i, 5.0f, 20.0f, 0.7f)); }),
        // The second one is behind the far plane that the next row sets, and pushes it.
        setter<Ca>("cam->SetNearPlane", [](Ca& c, int i) { c.SetNearPlane(pick(i, 0.1f, 0.5f, 900.0f)); }),
        setter<Ca>("cam->SetFarPlane", [](Ca& c, int i) { c.SetFarPlane(pick(i, 10000.0f, 25000.0f, 800.0f)); }),

        setter<So>("audio_src->SetClipPath", [](So& c, int i) { c.SetClipPath(pick<string>(i, "", "assets/audio/fire.wav", "b.ogg")); }),
        setter<So>("audio_src->SetVolume", [](So& c, int i) { c.SetVolume(pick(i, 1.0f, 0.3f, 1.8f)); }),
        setter<So>("audio_src->SetPitch", [](So& c, int i) { c.SetPitch(pick(i, 1.0f, 0.5f, 2.0f)); }),
        setter<So>("audio_src->SetRadius", [](So& c, int i) { c.SetRadius(pick(i, 10.0f, 45.0f, 2.0f)); }),
        setter<So>("audio_src->SetLooping", [](So& c, int i) { c.SetLooping(i != 0); }),
        setter<So>("audio_src->SetSpatial", [](So& c, int i) { c.SetSpatial(i == 0); }),
        setter<So>("audio_src->SetPlayOnStart", [](So& c, int i) { c.SetPlayOnStart(i == 0); }),
        setter<So>("audio_src->SetBus", [](So& c, int i) { c.SetBus(pick<string>(i, "Master", "Music", "Voices of all")); }),
        setter<AudioListenerComponent>("audio_listener->SetActive", [](AudioListenerComponent& c, int i) { c.SetActive(i == 0); }),
        setter<AudioListenerComponent>("audio_listener->SetMasterGain", [](AudioListenerComponent& c, int i) { c.SetMasterGain(pick(i, 1.0f, 0.4f, 0.0f)); }),

        setter<Fo>("fog_comp->SetShape", [](Fo& c, int i) { c.SetShape(i == 0 ? Fo::Shape::Box : Fo::Shape::Sphere); }),
        setter<Fo>("fog_comp->SetSize", [](Fo& c, int i) { c.SetSize(pick(i, V3(8, 3, 8), V3(2.5f), V3(30, 1, 30))); }),
        setter<Fo>("fog_comp->SetDensity", [](Fo& c, int i) { c.SetDensity(pick(i, 0.15f, 1.2f, 0.01f)); }),
        setter<Fo>("fog_comp->SetColor", [](Fo& c, int i) { c.SetColor(pick(i, V3(1.0f), V3(0.2f, 0.9f, 0.3f), V3(0.0f))); }),
        setter<Fo>("fog_comp->SetGlow", [](Fo& c, int i) { c.SetGlow(pick(i, V3(0.0f), V3(3.0f, 0.5f, 0.0f), V3(0.1f))); }),
        setter<Fo>("fog_comp->SetEdge", [](Fo& c, int i) { c.SetEdge(pick(i, 0.3f, 0.9f, 0.0f)); }),
        setter<Dr>("dry_comp->SetShape", [](Dr& c, int i) { c.SetShape(i == 0 ? Dr::Shape::Box : Dr::Shape::Ellipsoid); }),
        setter<Dr>("dry_comp->SetSize", [](Dr& c, int i) { c.SetSize(pick(i, V3(4, 2, 8), V3(1.5f), V3(20, 3, 6))); }),

        setter<Wa>("water_comp->SetPhysical", [](Wa& c, int i) { c.SetPhysical(i == 0); }),
        setter<Wa>("water_comp->SetSize", [](Wa& c, int i) { c.SetSize(pick(i, V2(60.0f), V2(12.0f, 300.0f), V2(5.0f))); }),
        setter<Wa>("water_comp->SetDeepColor", [](Wa& c, int i) { c.SetDeepColor(pick(i, V3(0.02f, 0.12f, 0.18f), V3(0.3f, 0.0f, 0.0f), V3(0.0f))); }),
        setter<Wa>("water_comp->SetShallowColor", [](Wa& c, int i) { c.SetShallowColor(pick(i, V3(0.10f, 0.45f, 0.50f), V3(0.6f, 0.1f, 0.0f), V3(1.0f))); }),
        setter<Wa>("water_comp->SetWaveHeight", [](Wa& c, int i) { c.SetWaveHeight(pick(i, 0.18f, 0.7f, 0.0f)); }),
        setter<Wa>("water_comp->SetWaveSpeed", [](Wa& c, int i) { c.SetWaveSpeed(pick(i, 1.0f, 2.5f, 0.1f)); }),
        setter<Wa>("water_comp->SetWaveScale", [](Wa& c, int i) { c.SetWaveScale(pick(i, 14.0f, 3.0f, 60.0f)); }),
        setter<Wa>("water_comp->SetClarity", [](Wa& c, int i) { c.SetClarity(pick(i, 4.0f, 0.5f, 15.0f)); }),
        setter<Wa>("water_comp->SetReflectivity", [](Wa& c, int i) { c.SetReflectivity(pick(i, 0.8f, 0.1f, 1.0f)); }),
        setter<Wa>("water_comp->SetRiverBed", [](Wa& c, int i) { c.SetRiverBed(i); }),
        setter<Wa>("water_comp->SetPriority", [](Wa& c, int i) { c.SetPriority(pick(i, 0, 5, -3)); }),

        setter<Sc>("script_comp->SetScriptPath", [](Sc& c, int i) { c.SetScriptPath(pick<string>(i, "", "assets/scripts/door.py", "a b.lgraph")); }),
        setter<Sc>("script_comp->SetEnabled", [](Sc& c, int i) { c.SetEnabled(i == 0); }),
        setter<Sc>("script_comp->SetParam", [](Sc& c, int i) { c.SetParam(pick<string>(i, "speed", "greeting", "target"), pick<string>(i, "5", "a=b, c", "The other one")); }),
        setter<Sc>("script_comp->ClearParams", [](Sc& c, int) { c.ClearParams(); }),

        setter<Te>("terrain_comp->SetHeightScale", [](Te& c, int i) { c.SetHeightScale(pick(i, 1.0f, 2.5f, 0.4f)); }),
        setter<Te>("terrain_comp->SetTriplanar", [](Te& c, int i) { c.SetTriplanar(i != 0); }),
        setter<Te>("terrain_comp->SetTriplanarSharpness", [](Te& c, int i) { c.SetTriplanarSharpness(pick(i, Te(8).GetTriplanarSharpness(), 9.0f, 2.0f)); }),
        setter<Te>("terrain_comp->SetTilingVariation", [](Te& c, int i) { c.SetTilingVariation(pick(i, Te(8).GetTilingVariation(), 0.35f, 0.9f)); }),
        setter<Te>("terrain_comp->SetLayerPath", [](Te& c, int i) { c.SetLayerPath(i == 2 ? 7 : 0, pick<string>(i, "", "assets/textures/grass.png", "d.png")); }),
        setter<Te>("terrain_comp->SetLayerMaterial", [](Te& c, int i) { c.SetLayerMaterial(i == 2 ? 6 : 1, pick<string>(i, "", "assets/materials/mud.mat", "e.mat")); }),
        setter<Te>("terrain_comp->SetTiling", [](Te& c, int i) { c.SetTiling(i == 2 ? 3 : 2, pick(i, Te(8).GetTiling(2), 41.0f, 300.0f)); }),
        setter<Te>("terrain_comp->SetLayerMetallic", [](Te& c, int i) { c.SetLayerMetallic(i == 2 ? 4 : 0, pick(i, Te(8).GetLayerMetallic(0), 0.6f, 1.0f)); }),
        setter<Te>("terrain_comp->SetLayerRoughness", [](Te& c, int i) { c.SetLayerRoughness(i == 2 ? 5 : 0, pick(i, Te(8).GetLayerRoughness(0), 0.25f, 0.6f)); }),
        setter<Te>("terrain_comp->SetLayerNormalScale", [](Te& c, int i) { c.SetLayerNormalScale(i == 2 ? 6 : 0, pick(i, Te(8).GetLayerNormalScale(0), 2.5f, 0.0f)); }),
        setter<Te>("terrain_comp->SetLayerRule", [](Te& c, int i) { TerrainLayerRule r; r.enabled = i != 0; c.SetLayerRule(3, r); }),
        rule("lr.enabled", &TerrainLayerRule::enabled, true, true),
        rule("lr.min_height", &TerrainLayerRule::min_height, -5.0f, 12.0f),
        rule("lr.max_height", &TerrainLayerRule::max_height, 40.0f, 13.0f),
        rule("lr.height_blend", &TerrainLayerRule::height_blend, 7.5f, 0.0f),
        rule("lr.min_slope", &TerrainLayerRule::min_slope, 11.0f, 30.0f),
        rule("lr.max_slope", &TerrainLayerRule::max_slope, 44.0f, 60.0f),
        rule("lr.slope_blend", &TerrainLayerRule::slope_blend, 9.0f, 0.0f),
        rule("lr.noise", &TerrainLayerRule::noise, 0.4f, 1.0f),
        rule("lr.noise_scale", &TerrainLayerRule::noise_scale, 33.0f, 2.0f),
        rule("lr.weight", &TerrainLayerRule::weight, 2.0f, 0.5f),
        setter<Te>("terrain_comp->SetWaterEnabled", [](Te& c, int i) { c.SetWaterEnabled(i != 0); }),
        setter<Te>("terrain_comp->SetWaterPhysical", [](Te& c, int i) { c.SetWaterPhysical(i == 0 ? Te(8).IsWaterPhysical() : !Te(8).IsWaterPhysical()); }),
        setter<Te>("terrain_comp->SetWaterLevel", [](Te& c, int i) { c.SetWaterLevel(pick(i, Te(8).GetWaterLevel(), 12.5f, -8.0f)); }),
        setter<Te>("terrain_comp->SetWaterDeepColor", [](Te& c, int i) { c.SetWaterDeepColor(pick(i, Te(8).GetWaterDeepColor(), V3(0.3f, 0.0f, 0.1f), V3(0.0f))); }),
        setter<Te>("terrain_comp->SetWaterShallowColor", [](Te& c, int i) { c.SetWaterShallowColor(pick(i, Te(8).GetWaterShallowColor(), V3(0.6f, 0.2f, 0.1f), V3(1.0f))); }),
        setter<Te>("terrain_comp->SetWaterWaveHeight", [](Te& c, int i) { c.SetWaterWaveHeight(pick(i, Te(8).GetWaterWaveHeight(), 0.9f, 0.0f)); }),
        setter<Te>("terrain_comp->SetWaterWaveSpeed", [](Te& c, int i) { c.SetWaterWaveSpeed(pick(i, Te(8).GetWaterWaveSpeed(), 2.2f, 0.3f)); }),
        setter<Te>("terrain_comp->SetWaterWaveScale", [](Te& c, int i) { c.SetWaterWaveScale(pick(i, Te(8).GetWaterWaveScale(), 5.0f, 70.0f)); }),
        setter<Te>("terrain_comp->SetWaterClarity", [](Te& c, int i) { c.SetWaterClarity(pick(i, Te(8).GetWaterClarity(), 0.7f, 18.0f)); }),
        setter<Te>("terrain_comp->SetWaterReflectivity", [](Te& c, int i) { c.SetWaterReflectivity(pick(i, Te(8).GetWaterReflectivity(), 0.15f, 1.0f)); }),
        setter<Te>("terrain_comp->SetWaterToHorizon", [](Te& c, int i) { c.SetWaterToHorizon(i == 0 ? Te(8).IsWaterToHorizon() : !Te(8).IsWaterToHorizon()); }),
        setter<BiomeComponent>("biome_comp->SetMoisture", [](BiomeComponent& c, int i) { MoistureSettings m; m.seed = pick(i, m.seed, 77u, 5u); c.SetMoisture(m); }),
        moisture("ms.reach", &MoistureSettings::reach, 12.0f, 250.0f),
        moisture("ms.noise", &MoistureSettings::noise, 0.8f, 0.0f),
        moisture("ms.noise_scale", &MoistureSettings::noise_scale, 9.0f, 280.0f),
    };
    return all;
}

// What the Inspector calls that is no setting of the object.
const std::map<std::string, const char*> kNoSetting = {
    {"audio_src->SetClipGuid", "worked out of the clip's path"},
    {"audio_src->SetPlaying", "the preview button: nothing keeps it"},
    {"script_comp->SetStatus", "what the running script says"},
    {"water_comp->SetPath", "a river's path: every change of it makes a step of its own"},
    {"water_comp->SetSeed", "where a lake was filled from: found, not set"},
    {"smc->active", "a question"},
};

// One object with everything the Inspector can show.
std::shared_ptr<Entity> everything(Scene& scene) {
    auto o = scene.CreateEntity("Entity");
    o->AddComponent<TransformComponent>();
    o->AddComponent<MeshRendererComponent>();
    o->AddComponent<LightComponent>(LightType::Spot, "Lamp");
    o->AddComponent<CameraComponent>();
    o->AddComponent<ColliderComponent>(ColliderShape::Box);
    o->AddComponent<AudioSourceComponent>();
    o->AddComponent<AudioListenerComponent>();
    o->AddComponent<TerrainComponent>(8, 40.0f);
    o->AddComponent<BiomeComponent>();
    o->AddComponent<FoliageComponent>();
    o->AddComponent<ScriptComponent>();
    o->AddComponent<WaterComponent>();
    o->AddComponent<FogVolumeComponent>();
    o->AddComponent<DryVolumeComponent>();
    return o;
}

// ---- the scene's own settings -----------------------------------------------

struct SceneSetting {
    std::string                      call;
    std::function<void(Scene&, int)> put;
};

template <class T>
SceneSetting air(const char* call, T SceneAtmosphere::*m, T one, T two) {
    return {call, [=](Scene& s, int i) {
        SceneAtmosphere a = s.GetAtmosphere();
        a.*m = pick(i, SceneAtmosphere{}.*m, one, two);
        s.SetAtmosphere(a);
    }};
}

const std::vector<SceneSetting>& scene_settings() {
    using A = SceneAtmosphere;
    using V3 = glm::vec3;
    static const std::vector<SceneSetting> all = {
        {"scene->SetSkyHdr", [](Scene& s, int i) { s.SetSkyHdr(pick<std::string>(i, "", "assets/sky/noon.hdr", "a b.hdr")); }},
        {"scene->SetSkyIntensity", [](Scene& s, int i) { s.SetSkyIntensity(pick(i, 1.0f, 2.4f, 0.1f)); }},
        {"scene->SetPutAwayBeyond", [](Scene& s, int i) { s.SetPutAwayBeyond(pick(i, 0.0f, 240.0f, 1500.5f)); }},
        {"scene->SetSkyFixedExposure", [](Scene& s, int i) { s.SetSkyFixedExposure(i != 0); }},
        {"scene->SetAtmosphere", [](Scene& s, int i) { A a; a.fog = i != 0; a.density = pick(i, a.density, 0.03f, 0.05f); s.SetAtmosphere(a); }},
        {"scene->SetLook", [](Scene& s, int i) {        // all of it, each value elsewhere than it is
            SceneLook l;
            if (i != 0)
                for (const auto& f : kLookFields) {
                    if (f.flag) l.*f.flag = !(l.*f.flag);
                    else l.*f.number = i == 1 ? f.low : f.high;
                }
            s.SetLook(l);
        }},
        air("atm.fog", &A::fog, true, true),
        air("atm.density", &A::density, 0.02f, 0.0011f),
        air("atm.height_base", &A::height_base, 40.0f, -12.5f),
        air("atm.height_falloff", &A::height_falloff, 0.4f, 0.0f),
        air("atm.range", &A::range, 9000.0f, 33.0f),
        air("atm.colour", &A::colour, V3(0.9f, 0.8f, 0.7f), V3(0.1f)),
        air("atm.ambient", &A::ambient, V3(0.3f, 0.2f, 0.1f), V3(0.0f)),
        air("atm.sun_scatter", &A::sun_scatter, 2.5f, 0.0f),
        air("atm.anisotropy", &A::anisotropy, 0.1f, 0.85f),
        air("atm.back_scatter", &A::back_scatter, 0.9f, 0.0f),
        air("atm.local_lights", &A::local_lights, 3.0f, 0.0f),
        air("atm.wisps", &A::wisps, 0.7f, 1.0f),
        air("atm.wisp_size", &A::wisp_size, 22.0f, 1.5f),
        air("atm.wind", &A::wind, V3(-3.0f, 0.5f, 1.0f), V3(0.0f)),
        air("atm.foliage_wind", &A::foliage_wind, 2.0f, 0.0f),
        air("atm.gusts", &A::gusts, 1.7f, 0.0f),
        air("atm.tree_stiffness", &A::tree_stiffness, 0.6f, 1.9f),
    };
    return all;
}

// ---- a drag, frame by frame -------------------------------------------------

struct Hand {
    FieldGesture                    gesture;
    std::vector<FieldGesture::Step> steps;

    void take(std::optional<FieldGesture::Step> s) { if (s) steps.push_back(std::move(*s)); }
    // One frame of the Inspector: `change` is what the widgets did in it.
    void frame(Entity& o, uint32_t widget, bool held, const std::function<void()>& change = {}) {
        const std::string before = text_of(o);
        if (change) change();
        take(gesture.update(o.GetId(), widget, before, text_of(o), held));
        take(gesture.end_frame());
    }
    void frame_without_panel() { take(gesture.end_frame()); }
};

struct Number : EditorCommand {      // a step that writes down what happens to it
    std::vector<std::string>& log;
    std::string name;
    Number(std::vector<std::string>& l, std::string n) : log(l), name(std::move(n)) {}
    void Execute() override { log.push_back("redo " + name); }
    void Undo() override { log.push_back("undo " + name); }
    std::string GetDescription() const override { return name; }
};

struct Ticking final : Component {   // counts what an object does with its components
    int updates = 0, came = 0, left = 0;
    void OnAttach() override { ++came; }
    void OnDetach() override { ++left; }
    void OnUpdate(float) override { ++updates; }
};

uint32_t g_random = 12345;
uint32_t next_random() { g_random = g_random * 1664525u + 1013904223u; return g_random >> 8; }

}  // namespace

int main() {
    std::printf("objectedit_check\n");
    const std::filesystem::path root = [] {
        for (auto at = std::filesystem::current_path(); ; at = at.parent_path()) {
            if (std::filesystem::exists(at / "editor" / "src" / "inspector_panel.cpp")) return at;
            if (at == at.parent_path()) return std::filesystem::path();
        }
    }();
    Scene scene;

    // ---- 1. every setting is in the text, and comes back ---------------------
    {
        size_t bad = 0;
        for (const Setting& s : settings())
            for (const int i : {1, 2}) {
                auto o = everything(scene);
                // Clearing something needs something that is there.
                if (s.call == "script_comp->ClearParams") o->GetComponent<ScriptComponent>()->SetParam("speed", "5");
                const ObjectState before = ObjectState::of(*o);
                s.put(*o, i);
                const ObjectState after = ObjectState::of(*o);
                const auto step = ObjectChange::between(before, after);
                std::string why;
                if (step.empty()) why = "it is not in the text of an object, so there is no undo for it";
                else if (!step.apply(*o, false) || text_of(*o) != before.settings) why = "undo: " + difference(text_of(*o), before.settings);
                else if (!step.apply(*o, true) || text_of(*o) != after.settings) why = "redo: " + difference(text_of(*o), after.settings);
                if (why.empty()) continue;
                ++bad;
                check(false, s.call + " (" + std::to_string(i) + "): " + why);
            }
        check(bad == 0, std::to_string(settings().size()) + " settings of an object, each undone and done again");
    }
    {
        size_t bad = 0;
        for (const SceneSetting& s : scene_settings())
            for (const int i : {1, 2}) {
                Scene one;
                const std::string before = SceneSerializer::WriteEnvironment(one);
                s.put(one, i);
                const std::string after = SceneSerializer::WriteEnvironment(one);
                const auto step = changed_fields(before, after);
                std::string why;
                if (step.empty()) why = "it is not in the text of a scene, so there is no undo for it";
                else if (!SceneSerializer::ChangeEnvironment(one, step, false) || SceneSerializer::WriteEnvironment(one) != before) why = "undo gives something else";
                else if (!SceneSerializer::ChangeEnvironment(one, step, true) || SceneSerializer::WriteEnvironment(one) != after) why = "redo gives something else";
                if (why.empty()) continue;
                ++bad;
                check(false, s.call + " (" + std::to_string(i) + "): " + why);
            }
        check(bad == 0, std::to_string(scene_settings().size()) + " settings of a scene, each undone and done again");
    }
    {
        // Those that are drawn from their description, whatever they are.
        const auto o = everything(scene);
        const std::string text = "\n" + text_of(*o);
        std::string missing;
        const auto look = [&](const char* prefix, const gws::reflect::TypeInfo& type) {
            for (const auto& f : type.fields)
                if (text.find(std::string("\n") + prefix + "." + std::string(f.name) + "=") == std::string::npos) missing += " " + std::string(f.name);
        };
        look("EMITTER", *gws::reflect::reflect<ParticleEmitterComponent>());
        look("NPCAGENT", *gws::reflect::reflect<NpcAgentComponent>());
        check(missing.empty(), "every field of particles and of an NPC is in the text" + missing);
    }

    // ---- 2. nothing the Inspector sets is missing in the tables above --------
    {
        std::set<std::string> known;
        for (const auto& s : settings()) known.insert(s.call);
        for (const auto& s : scene_settings()) known.insert(s.call);
        for (const auto& [call, why] : kNoSetting) known.insert(call);
        std::set<std::string> missing;
        size_t found = 0;
        for (const char* file : {"inspector_panel.cpp", "material_editor_panel.cpp"}) {
            std::ifstream in(root / "editor" / "src" / file, std::ios::binary);
            const std::string source{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            check(!source.empty(), std::string("the source of the Inspector is read: ") + file);
            static const std::regex setters(
                R"(\b(selected_entity|transform|scene|mr|light_comp|cam|collider|audio_src|audio_listener|fog_comp|dry_comp|water_comp|script_comp|terrain_comp|biome_comp)->(Set|Clear)\w+)");
            static const std::regex members(R"(\b(smc|pec|nac)->\w+|\b(atm|lr|ms)\.\w+)");
            for (const auto* what : {&setters, &members})
                for (std::sregex_iterator m(source.begin(), source.end(), *what), end; m != end; ++m, ++found)
                    if (!known.count(m->str())) missing.insert(m->str());
        }
        for (const auto& call : missing)
            check(false, "the Inspector has " + call + ", which this check does not know. Put it into the table: then it is seen whether undo takes it back");
        check(found > 150 && missing.empty(), "all " + std::to_string(found) + " places where the Inspector sets something are known here");
    }

    // ---- 3. a session: many changes, undone and done again -------------------
    for (int session = 0; session < 3; ++session) {
        auto o = everything(scene);
        std::vector<ObjectChange> steps;
        std::vector<std::string>  said{text_of(*o)};
        for (int n = 0; n < 250; ++n) {
            const ObjectState before = ObjectState::of(*o);
            // Now and then a button that sets several things at once.
            for (uint32_t k = next_random() % 5 == 0 ? 4 : 1; k > 0; --k)
                settings()[next_random() % settings().size()].put(*o, static_cast<int>(next_random() % 3));
            auto step = ObjectChange::between(before, ObjectState::of(*o));
            if (step.empty()) continue;
            steps.push_back(std::move(step));
            said.push_back(text_of(*o));
        }
        std::string why;
        const auto go = [&](size_t i, bool redo) {
            const bool same = steps[i].apply(*o, redo);
            const std::string &should = said[redo ? i + 1 : i], is = text_of(*o);
            if (why.empty() && (!same || is != should)) why = (redo ? ": redo of step " : ": undo of step ") + std::to_string(i) + ": " + difference(is, should);
        };
        for (int round = 0; round < 2; ++round) {
            for (size_t i = steps.size(); i-- > 0;) go(i, false);
            for (size_t i = 0; i < steps.size(); ++i) go(i, true);
        }
        // To and fro in the middle, as somebody does who compares two looks.
        for (int n = 0; n < 200; ++n) {
            const size_t i = steps.size() - 1 - static_cast<size_t>(n / 40);
            go(i, false);
            go(i, true);
            if (n % 40 == 39) go(i, false);
        }
        check(why.empty() && steps.size() > 120, std::to_string(steps.size()) + " changes in a mixed order, all undone and done again twice" + why);
    }
    {
        Scene one;
        std::vector<FieldChanges> steps;
        std::vector<std::string>  said{SceneSerializer::WriteEnvironment(one)};
        for (int n = 0; n < 200; ++n) {
            scene_settings()[next_random() % scene_settings().size()].put(one, static_cast<int>(next_random() % 3));
            const std::string now = SceneSerializer::WriteEnvironment(one);
            if (now == said.back()) continue;
            steps.push_back(changed_fields(said.back(), now));
            said.push_back(now);
        }
        bool ok = steps.size() > 80;
        for (size_t i = steps.size(); i-- > 0;) ok &= SceneSerializer::ChangeEnvironment(one, steps[i], false) && SceneSerializer::WriteEnvironment(one) == said[i];
        for (size_t i = 0; i < steps.size(); ++i) ok &= SceneSerializer::ChangeEnvironment(one, steps[i], true) && SceneSerializer::WriteEnvironment(one) == said[i + 1];
        check(ok, std::to_string(steps.size()) + " changes of a scene's sky, fog and wind, all undone and done again");
    }

    // ---- 4. a step is about what was changed, and about nothing else ----------
    {
        auto o = everything(scene);
        auto lamp = o->GetComponent<LightComponent>();
        auto ground = o->GetComponent<TerrainComponent>();
        const ObjectState before = ObjectState::of(*o);
        lamp->SetIntensity(4.0f);
        const auto step = ObjectChange::between(before, ObjectState::of(*o));
        check(step.fields.size() == 1 && step.fields.front().key == "LIGHT_INTENSITY", "a changed intensity is one line");

        lamp->SetColor(0.2f, 0.4f, 0.6f);                       // meanwhile a script
        o->GetTransform()->SetLocalPosition({7.0f, 8.0f, 9.0f}); // and gravity
        const uint64_t heights = ground->Version(), paint = ground->SplatVersion();
        const bool back = step.apply(*o, false);
        check(back && lamp->GetIntensity() == 1.0f, "undo gives the intensity back");
        check(lamp->GetColor() == glm::vec3(0.2f, 0.4f, 0.6f) && o->GetTransform()->GetLocalPosition() == glm::vec3(7.0f, 8.0f, 9.0f),
              "and leaves what else has happened to the object");
        check(ground->Version() == heights && ground->SplatVersion() == paint, "and its ground is not built again for it");
    }
    {
        // World Streaming has moved everything 1024 m since: an object goes back to the same
        // place in the world, and one below another one to the same place beside that.
        auto o = scene.CreateEntity("Crate");
        auto below = scene.CreateEntity("Lid");
        below->SetParent(o);
        for (const auto& e : {o, below}) {
            const ObjectState before = ObjectState::of(*e);
            e->GetTransform()->SetLocalPosition({5.0f, 0.0f, 0.0f});
            const auto step = ObjectChange::between(before, ObjectState::of(*e));
            e->GetTransform()->SetLocalPosition(e == o ? glm::vec3(5.0f - 1024.0f, 0.0f, 0.0f) : glm::vec3(5.0f, 0.0f, 0.0f));
            const bool ok = step.apply(*e, false, {-1024.0f, 0.0f, 0.0f});
            check(ok && e->GetTransform()->GetLocalPosition().x == (e == o ? -1024.0f : 0.0f),
                  e == o ? "undo finds its place in a world that was moved" : "one that hangs on another object stays beside it");
        }
    }

    // ---- 5. components ---------------------------------------------------------
    {
        auto o = everything(scene);
        const Components all = o->GetComponents();
        std::string names;
        bool ok = true;
        for (const auto& c : all) {
            const ObjectState before = ObjectState::of(*o);
            o->RemoveComponent(c);
            const auto step = ObjectChange::between(before, ObjectState::of(*o));
            ok &= step.apply(*o, false) && o->GetComponents() == all && text_of(*o) == before.settings && c->GetEntity() == o.get();
            ok &= step.apply(*o, true) && o->GetComponents().size() == all.size() - 1 && c->GetEntity() == nullptr;
            ok &= step.apply(*o, false) && o->GetComponents() == all;
            names += component_name(*c) + ", ";
        }
        check(ok, "every component comes back itself, with what it has, to the place it had");
        check(names == "Transform, Mesh Renderer, Light, Camera, Collider, Audio Source, Audio Listener, Terrain, Biome, Foliage, "
                       "Script, Water, Fog Volume, Dry Volume, ", "and is called what a person calls it: " + names);
    }
    {
        // Add a light, set it, undo both, redo both: the second step finds the light of the first.
        auto o = scene.CreateEntity("Post");
        ObjectState before = ObjectState::of(*o);
        auto lamp = o->AddComponent<LightComponent>(LightType::Point, "Lamp");
        const auto add = ObjectChange::between(before, ObjectState::of(*o));
        before = ObjectState::of(*o);
        lamp->SetIntensity(3.0f);
        const auto set = ObjectChange::between(before, ObjectState::of(*o));
        const std::string lit = text_of(*o);
        bool ok = set.apply(*o, false) && add.apply(*o, false) && !o->GetComponent<LightComponent>();
        ok &= add.apply(*o, true) && set.apply(*o, true) && o->GetComponent<LightComponent>() == lamp && text_of(*o) == lit;
        check(ok, "a light that was added and then set: both undone, both done again");
        check(add.name("Post") == "Add Light (Post)" && set.name("Post") == "Edit light (Post)", "and the menu says which is which");

        // A script has given it something else since: that is no part of the step.
        const auto other = o->AddComponent<ColliderComponent>(ColliderShape::Sphere);
        ok = add.apply(*o, false) && !o->GetComponent<LightComponent>() && o->GetComponent<ColliderComponent>() == other;
        ok &= add.apply(*o, true) && o->GetComponent<LightComponent>() == lamp && o->GetComponent<ColliderComponent>() == other;
        check(ok, "undo of Add leaves a component that came later");
    }
    {
        auto o = scene.CreateEntity("Clock");
        auto t = o->AddComponent<Ticking>();
        o->RemoveComponent(t);
        o->RemoveComponent(t);
        scene.Update(0.01f);
        const bool out = t->updates == 0 && t->left == 1 && o->GetComponents().empty();
        o->SetComponents({t});
        o->SetComponents({t});
        scene.Update(0.01f);
        check(out && t->came == 2 && t->updates >= 1, "a component that went runs no more, and runs again when it is back");
    }

    // ---- 6. one drag is one step ----------------------------------------------
    {
        auto o = scene.CreateEntity("Crate"), other = scene.CreateEntity("Barrel");
        Transform &t = *o->GetTransform(), &u = *other->GetTransform();
        const auto to = [](Transform& of, float x) { return [&of, x] { of.SetLocalPosition({x, 0.0f, 0.0f}); }; };

        Hand h;
        for (int i = 1; i <= 30; ++i) h.frame(*o, 7, true, to(t, 0.1f * static_cast<float>(i)));
        const bool open = h.steps.empty() && h.gesture.going_on();
        h.frame(*o, 7, false);
        check(open && h.steps.size() == 1 && h.steps[0].changes.size() == 1 && h.steps[0].object == o->GetId(), "thirty frames of a drag are one step");
        const float dragged = t.GetLocalPosition().x;
        const ObjectChange back{h.steps.empty() ? FieldChanges{} : h.steps[0].changes, {}, {}};
        const bool undone = back.apply(*o, false) && t.GetLocalPosition().x == 0.0f;
        check(undone && back.apply(*o, true) && t.GetLocalPosition().x == dragged, "undo goes to where the drag began, redo to where it ended");

        h.steps.clear();
        h.frame(*o, 7, true, to(t, 50.0f));
        h.frame(*o, 7, true, to(t, dragged));
        h.frame(*o, 7, false);
        check(h.steps.empty(), "dragged away and back again is no step");

        h.frame(*o, 8, false, [&] { o->SetActive(false); });
        check(h.steps.size() == 1 && !h.gesture.going_on(), "a checkbox is a step at once");

        // Tab: the next field has the keyboard, and the first one is complete.
        h.steps.clear();
        h.frame(*o, 1, true, [&] { o->SetName("C"); });
        h.frame(*o, 1, true, [&] { o->SetName("Cr"); });
        h.frame(*o, 2, true);
        const bool first = h.steps.size() == 1;
        h.frame(*o, 2, true, [&] { o->SetTag("Loot"); });
        h.frame(*o, 2, false);
        check(first && h.steps.size() == 2 && h.steps[0].changes[0].key == "NAME" && h.steps[1].changes[0].key == "TAG", "Tab from one field to the next: two steps");

        // The next widget changes something in the frame the last one is left.
        h.steps.clear();
        h.frame(*o, 1, true, [&] { o->SetName("Box"); });
        h.frame(*o, 7, true, to(t, 80.0f));
        const bool one = h.steps.size() == 1 && h.gesture.going_on();
        h.frame(*o, 7, true, to(t, 81.0f));
        h.frame(*o, 7, false);
        check(one && h.steps.size() == 2 && h.steps[1].changes[0].after.find("=81,") != std::string::npos, "from a field straight onto a slider: two steps, in this order");

        // Another object is selected while the mouse is held.
        h.steps.clear();
        h.frame(*o, 7, true, to(t, 90.0f));
        h.frame(*other, 7, true, to(u, 3.0f));
        h.frame(*other, 7, false);
        check(h.steps.size() == 2 && h.steps[0].object == o->GetId() && h.steps[1].object == other->GetId(), "another object in the middle of it: a step for each");

        // The panel goes away.
        h.steps.clear();
        h.frame(*o, 7, true, to(t, 95.0f));
        h.frame_without_panel();
        check(h.steps.size() == 1 && !h.gesture.going_on(), "a panel that is closed completes it");

        // The game moves the object as well: only what the hand did is the step.
        h.steps.clear();
        h.frame(*o, 9, true, [&] { o->GetTransform()->SetLocalScale(glm::vec3(2.0f)); });
        t.SetLocalPosition({0.0f, -5.0f, 0.0f});
        h.frame(*o, 9, true, [&] { o->GetTransform()->SetLocalScale(glm::vec3(3.0f)); });
        h.frame(*o, 9, false);
        check(h.steps.size() == 1 && h.steps[0].changes.size() == 1 && h.steps[0].changes[0].key == "TRANSFORM_SCALE", "what the game does to it meanwhile is not in it");

        h.steps.clear();
        h.frame(*o, 7, true, to(t, 1.0f));
        h.gesture.drop();
        h.frame(*o, 7, false);
        h.frame_without_panel();
        check(h.steps.empty(), "one that was dropped makes none");
    }

    // ---- 7. what is being changed right now, and the history --------------------
    {
        std::vector<std::string> log;
        UndoRedoManager history;
        int open = 0;                                    // edits that are not complete yet
        history.SetOpenEdits([&] { for (; open > 0; --open) history.PushFinished(std::make_unique<Number>(log, "drag")); }, [&] { open = 0; });
        const auto step = [&](const char* name) { return std::make_unique<Number>(log, name); };

        history.PushExecuted(step("first"));
        open = 1;
        history.Undo();
        check(log == std::vector<std::string>{"undo drag"} && history.GetUndoDescription() == "Undo: first" && history.GetRedoDescription() == "Redo: drag",
              "Ctrl+Z in the middle of a drag takes the drag back");
        history.Redo();
        check(log.back() == "redo drag" && history.GetUndoCount() == 2, "and Ctrl+Y does it again");

        open = 1;
        history.PushExecuted(step("second"));
        history.Undo();
        history.Undo();
        check(log[log.size() - 2] == "undo second" && log.back() == "undo drag", "a step made in the middle of a drag comes after it");

        open = 1;
        const size_t before = log.size();
        history.Redo();
        check(open == 0 && log.size() == before && !history.CanRedo(), "Redo in a drag: the drag is a new step, and what was undone is gone");

        open = 1;
        history.Clear();
        history.Undo();
        check(open == 0 && log.size() == before && !history.CanUndo(), "a history that is cleared forgets the drag as well");

        open = 1;
        history.PushFinished(step("other drag"));
        check(open == 1 && history.GetUndoCount() == 1, "the step of one edit leaves another one open");
    }

    // ---- 8. what the menu says ---------------------------------------------------
    {
        const auto name = [](const std::string& before, const std::string& after, const char* of = "Crate") { return name_of(changed_fields(before, after), of); };
        std::string wrong;
        const auto is = [&](const std::string& got, const char* should) { if (got != should) wrong += " \"" + got + "\" instead of \"" + should + "\""; };
        is(name("TRANSFORM_POS=0,0,0\n", "TRANSFORM_POS=1,0,0\n"), "Move Crate");
        is(name("NAME=Crate\n", "NAME=Box\n"), "Rename Crate");
        is(name("ACTIVE=1\n", "ACTIVE=0\n"), "Switch off Crate");
        is(name("ACTIVE=0\n", "ACTIVE=1\n"), "Switch on Crate");
        is(name("LIGHT_COLOR=1,1,1\nLIGHT_TEMPERATURE=6500\n", "LIGHT_COLOR=1,0,0\nLIGHT_TEMPERATURE=2000\n"), "Edit light (Crate)");
        is(name("", "MESH_RENDERER_MATERIAL=a.mat\n"), "Edit surface (Crate)");
        is(name("MESH_PATH=\n", "MESH_PATH=a.obj\n"), "Edit model (Crate)");
        is(name("FOG_VOLUME_LOOK=1\n", "FOG_VOLUME_LOOK=2\n"), "Edit fog volume (Crate)");
        is(name("SKY_INTENSITY=1\n", "SKY_INTENSITY=2\n", ""), "Edit sky");
        check(wrong.empty(), "a step has a name that says what it was" + wrong);

        // No line of an object or a scene without a word for it.
        auto o = everything(scene);
        for (const Setting& s : settings()) s.put(*o, 1);
        std::set<std::string> plain;
        for (const auto& c : changed_fields("", text_of(*o)))
            if (!c.key.starts_with("HAS_") && name_of({c}, "X") == "Edit (X)") plain.insert(c.key);
        Scene one;
        for (const SceneSetting& s : scene_settings()) s.put(one, 1);
        for (const auto& c : changed_fields("", SceneSerializer::WriteEnvironment(one)))
            if (name_of({c}) == "Edit") plain.insert(c.key);
        std::string list;
        for (const auto& k : plain) list += " " + k;
        check(plain.empty(), "and every kind of line has a word" + list);
    }

    // ---- 9. Play: what Stop gives back by itself ----------------------------------
    {
        check(stop_gives_back("TRANSFORM_POS", false) && stop_gives_back("ACTIVE", false) && !stop_gives_back("LIGHT_INTENSITY", true) &&
              !stop_gives_back("MESH_RENDERER_COLOR", false) && stop_gives_back("MESH_RENDERER_COLOR", true) && stop_gives_back("SKINNED_CLIP", true) &&
              !stop_gives_back("MESH_RENDERER_ROUGHNESS", true), "where an object is, and its look when a script has changed it");
    }

    // ---- 10. the ground: a step keeps what has changed, and no more ---------------
    {
        const auto grid = [](int side, int each) {
            std::vector<uint8_t> out(static_cast<size_t>(side) * side * each);
            for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(i * 31 + i / 7);
            return out;
        };
        unsigned seed = 5;
        const auto any = [&](int below) { seed = seed * 1103515245u + 12345u; return static_cast<int>((seed >> 16) % static_cast<unsigned>(below)); };
        std::string wrong;
        size_t kept = 0, whole = 0;
        for (int round = 0; round < 400; ++round) {
            const int side = 1 + any(round % 4 ? 200 : 30), each = round % 3 == 0 ? 8 : 1;
            const auto was = grid(side, each);
            auto is = was;
            // A stroke: a few places one after the other, some cells of each, in one of the values
            // of a cell. It says before where it goes, and a little more than it needs.
            GridBefore<uint8_t> stroke(side, each);
            std::set<std::pair<int, int>> cells;
            for (int at = 0, dabs = 1 + any(4); at < dabs; ++at) {
                const int cx = any(side), cz = any(side), reach = 1 + any(6);
                stroke.keep(is, cx - 2, cz - 2, cx + reach + 1, cz + reach + 1);
                for (int k = 0, touched = any(12); k < touched; ++k) {
                    const int x = std::min(side - 1, cx + any(reach)), z = std::min(side - 1, cz + any(reach));
                    is[(static_cast<size_t>(z) * side + x) * each + any(each)] += 100;
                }
            }
            for (int z = 0; z < side; ++z)
                for (int x = 0; x < side; ++x)
                    if (const size_t at = (static_cast<size_t>(z) * side + x) * each; !std::equal(&was[at], &was[at] + each, &is[at])) cells.insert({x, z});
            for (const auto& change : {GridChange<uint8_t>::between(was, is, side, each), stroke.change(is)}) {
                auto one = is, other = was;
                std::set<std::pair<int, int>> told;
                const bool back = change.put(one, false), there = change.put(other, true, [&](const auto& p) {
                    for (int z = p.z; z < p.z + p.h; ++z)
                        for (int x = p.x; x < p.x + p.w; ++x) told.insert({x, z});
                });
                if (change.empty() != cells.empty() || back == cells.empty() || there == cells.empty() || one != was || other != is) wrong += " round " + std::to_string(round);
                if (!std::includes(told.begin(), told.end(), cells.begin(), cells.end())) wrong += " not told of all in round " + std::to_string(round);
                for (const auto& p : change.parts()) {      // no row or column at its edge without a change
                    const auto has = [&](int x0, int z0, int x1, int z1) {
                        return std::any_of(cells.begin(), cells.end(), [&](const auto& c) { return c.first >= x0 && c.first <= x1 && c.second >= z0 && c.second <= z1; });
                    };
                    const int x1 = p.x + p.w - 1, z1 = p.z + p.h - 1;
                    if (!has(p.x, p.z, p.x, z1) || !has(x1, p.z, x1, z1) || !has(p.x, p.z, x1, p.z) || !has(p.x, z1, x1, z1))
                        wrong += " larger than needed in round " + std::to_string(round);
                }
                kept += change.bytes();
                whole += was.size() * 2;
            }
        }
        check(wrong.empty(), "taken back and put there again, every value is right, and nothing is kept that has not changed" + wrong.substr(0, 200));
        check(kept * 8 < whole, "a stroke keeps a small part of the map: " + std::to_string(kept) + " of " + std::to_string(whole) + " bytes");

        const auto small = grid(8, 1);
        auto changed = small;
        changed[20] = 0;
        const auto change = GridChange<uint8_t>::between(small, changed, 8);
        auto resized = grid(9, 1);
        const auto as_it_was = resized;
        GridBefore<uint8_t> stroke(8);
        stroke.keep(small, 0, 0, 7, 7);
        check(!change.put(resized, false) && resized == as_it_was && stroke.change(resized).empty(), "a map of another size by now stays as it is");
        check(GridChange<uint8_t>::between(small, grid(9, 1), 9).empty() && GridChange<float>::between({}, {}, 0).empty(),
              "two maps of different sizes: no step");

        // Every brush stays where it says it goes: undo puts back all of it.
        using schizo::scene::TerrainBrush;
        std::string outside;
        for (int brush = 0; brush < schizo::scene::kTerrainBrushCount; ++brush)
            for (int round = 0; round < 6; ++round) {
                TerrainComponent t;
                t.Resize(96, 60.0f + 40.0f * static_cast<float>(round));
                for (size_t i = 0; i < t.MutableHeights().size(); ++i) t.MutableHeights()[i] = static_cast<float>(any(1000)) * 0.004f;
                for (auto& hole : t.MutableHoles()) hole = any(5) == 0;
                const auto heights = std::as_const(t).Heights();
                const auto holes   = std::as_const(t).Holes();
                GridBefore<float>   ground(t.VertsPerSide());
                GridBefore<uint8_t> gaps(t.GetResolution());
                schizo::scene::TerrainStroke s;
                s.brush = static_cast<TerrainBrush>(brush);
                s.start_x = static_cast<float>(any(60) - 30); s.start_z = static_cast<float>(any(60) - 30);
                for (int dab = 0; dab < 5; ++dab) {
                    s.x = static_cast<float>(any(80) - 40); s.z = static_cast<float>(any(80) - 40);
                    s.radius = 1.0f + static_cast<float>(any(120)) * 0.1f; s.strength = 3.0f; s.dt = 0.1f; s.target = 1.0f;
                    const auto r = schizo::scene::terrain_brush_reach(t, s);
                    ground.keep(std::as_const(t).Heights(), r.x0, r.z0, r.x1, r.z1);
                    gaps.keep(std::as_const(t).Holes(), r.x0, r.z0, r.x1, r.z1);
                    schizo::scene::apply_terrain_brush(t, s);
                }
                auto back = std::as_const(t).Heights();
                auto filled = std::as_const(t).Holes();
                const auto did = ground.change(back);
                const auto dug = gaps.change(filled);
                did.put(back, false);
                dug.put(filled, false);
                if (back != heights || filled != holes || (did.empty() && dug.empty())) outside += std::string(" ") + schizo::scene::kTerrainBrushNames[brush];
            }
        check(outside.empty(), "every brush stays where it says it goes" + outside);
        {
            TerrainComponent t;
            t.Resize(64, 200.0f);
            const auto paint = std::as_const(t).Splat();
            GridBefore<uint8_t> stroke_of(t.SplatResolution(), schizo::scene::kSplatChannels);
            for (int dab = 0; dab < 30; ++dab) {
                const float x = static_cast<float>(any(240) - 120), z = static_cast<float>(any(240) - 120), radius = 0.5f + static_cast<float>(any(30));
                const auto r = schizo::scene::splat_brush_reach(t, x, z, radius);
                stroke_of.keep(std::as_const(t).Splat(), r.x0, r.z0, r.x1, r.z1);
                t.PaintSplatLocal(x, z, radius, 1 + dab % 3, 0.8f, 0.5f);
            }
            auto back = std::as_const(t).Splat();
            const bool painted = back != paint;
            stroke_of.change(back).put(back, false);
            check(painted && back == paint, "and so does the one that paints");
        }
    }

    // ---- 11. the history does not grow without end --------------------------------
    {
        UndoRedoManager history;
        history.limit = 1000;
        int value = 0;
        const auto step = [&](std::size_t bytes) {
            const int was = value++;
            history.PushExecuted(std::make_unique<FunctionCommand>([&value, was] { value = was + 1; }, [&value, was] { value = was; }, "step", false, bytes));
        };
        for (int i = 0; i < 500; ++i) step(0);
        check(history.GetUndoCount() == 500, "small steps all stay");
        for (int i = 0; i < 4; ++i) step(300);
        check(history.GetUndoCount() == 3, "large ones only as many as the limit allows, the oldest go first");
        step(5000);
        check(history.GetUndoCount() == 1, "the last one stays, however large");
        history.Undo();
        check(value == 504 && !history.CanUndo() && history.CanRedo(), "and can be taken back");
        history.Redo();
        history.BeginPlay();
        for (int i = 0; i < 3; ++i) step(900);
        const auto in_play = history.GetUndoCount();
        history.EndPlay();
        step(10);
        check(in_play == 4 && history.GetUndoCount() == 2, "in Play none is forgotten, after it the limit counts again");
    }

    // ---- 12. what Get Property and Set Property reach ------------------------------
    {
        using namespace schizo::editor;
        Scene scene("properties");
        const auto o = scene.CreateEntity("everything");
        o->AddComponent<LightComponent>();
        o->AddComponent<MeshRendererComponent>();
        o->AddComponent<AudioSourceComponent>();
        o->AddComponent<CameraComponent>();
        o->AddComponent<FogVolumeComponent>();
        o->AddComponent<WaterComponent>();
        std::string wrong;
        std::set<std::string> names;
        int own = 0;
        for (const ObjectProperty& p : object_properties()) {
            if (!names.insert(p.name).second) wrong += " twice:" + p.name;
            PropertyValue was, now;
            if (!get_property(*o, nullptr, 0, p.name, was)) continue;   // a gameplay one: the object has none
            ++own;
            PropertyValue next = was;
            if (p.kind == PropertyKind::YesNo) next.v[0] = was.v[0] != 0.0f ? 0.0f : 1.0f;
            else if (p.kind == PropertyKind::Text) next.text = "materials/other.mat";
            else if (p.kind == PropertyKind::Number) next.v[0] = was.v[0] > 0.5f ? was.v[0] - 1.0f : was.v[0] + 1.0f;      // (some are whole numbers, some go up to 1)
            else for (int i = 0; i < 3; ++i) next.v[i] = was.v[i] > 0.5f ? was.v[i] * 0.5f : was.v[i] + 0.25f;
            const bool set = set_property(*o, nullptr, 0, p.name, next);
            get_property(*o, nullptr, 0, p.name, now);
            if (was.kind != p.kind || !set || (now.text == was.text && std::equal(now.v, now.v + 4, was.v))) wrong += " " + p.name;
        }
        check(own > 40 && wrong.empty(), "every property of an object can be read and set (" + std::to_string(own) + ")" + wrong);
        PropertyValue v;
        check(property_kind("Health.current") == PropertyKind::Number && !get_property(*o, nullptr, 0, "Health.current", v) &&
              property_kind("Light.Brightness") == PropertyKind::None, "the gameplay ones are there too, and a wrong name is no property");
        v.kind = PropertyKind::Number;
        v.v[0] = std::numeric_limits<float>::quiet_NaN();
        check(!set_property(*o, nullptr, 0, "Light.Intensity", v), "what is no number is not taken");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    std::printf(g_fail ? "FAIL objectedit_check\n" : "ALL OK\n");
    return g_fail ? 1 : 0;
}
