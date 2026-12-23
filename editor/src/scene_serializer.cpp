#include "scene_serializer.h"
#include "entity.h"
#include "transform.h"
#include "transform_component.h"
#include "mesh_renderer_component.h"
#include "mesh_component.h"
#include "light_component.h"
#include "collider_component.h"
#include "camera_component.h"
#include "audio_components.h"
#include "terrain_component.h"
#include "terrain_stamps.h"
#include "foliage.h"
#include "biome.h"
#include "script_component.h"
#include "water_component.h"
#include "fog_volume_component.h"
#include "dry_volume_component.h"
#include "particle_emitter_component.h"
#include "npc_agent_component.h"
#include "save_files.h"                // all files of a save, or none; disk_path
#include "scene_component_reflect.h"   // registers the reflected scene components
#include "reflected_text_io.h"         // KEY=value driven by reflection
#include "assets/exact_numbers.h"      // floats that read back exactly
#include "assets/permanent_id.h"
#include <spdlog/spdlog.h>
#include <algorithm>
#include <unordered_set>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <istream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <unordered_map>
#include <glm/glm.hpp>
#include <cstdint>
#include <cctype>

namespace schizo::editor {

using gws::assets::permanent_id_text;
using gws::assets::read_float;
using gws::assets::read_permanent_id;

// Directory portion of a path (incl. the trailing separator), or "" if none.
// Used to place terrain sidecar heightmap files next to the .scene file.
static std::string dir_of(const std::string& path) {
    const size_t s = path.find_last_of("/\\");
    return (s == std::string::npos) ? std::string() : path.substr(0, s + 1);
}

namespace {

// The names of a scene's data files: the ground, its paint, its plants. They
// lie beside the scene and carry its file name -- `north.scene.terrain_0.r32`,
// like `north.scene.gameplay` -- so a file belongs to one scene. Until 0.9.47
// they carried the object's number (`terrain_11.r32`). That number starts at 1
// in every run, so two scenes in one folder wrote into the same file, and a
// copy made with Save As always did.
//
// The scene stores the names it was saved with, so those older files are still
// found. Saving writes new ones and leaves the old ones alone: another scene
// may still read them.
//
// An object that is copied in memory has them in its ObjectText.
struct DataFiles {
    schizo::scene::SaveFiles*           files = nullptr;
    std::map<std::string, std::string>* memory = nullptr;
    std::string dir;       // the scene's folder, with its slash
    std::string prefix;    // "north.scene."
    int grounds = 0;       // terrains written so far: the number in the name

    DataFiles(schizo::scene::SaveFiles& save, const std::string& scene_path)
        : files(&save), dir(dir_of(scene_path)), prefix(scene_path.substr(dir.size()) + ".") {
        // '|' separates the fields of the lines these names are written into.
        for (char& c : prefix)
            if (c == '|' || std::iscntrl(static_cast<unsigned char>(c))) c = '_';
    }
    explicit DataFiles(ObjectText& text) : memory(&text.data) {}

    void write(const std::string& name, std::initializer_list<schizo::scene::SaveFiles::Bytes> parts) {
        if (files) { files->write(dir + name, parts); return; }
        std::string& bytes = (*memory)[name];
        for (const auto& part : parts) bytes.append(static_cast<const char*>(part.data), part.size);
    }
};

// The same for reading.
struct DataSource {
    std::string dir;
    const std::map<std::string, std::string>* memory = nullptr;

    // Null when there is no such file.
    std::unique_ptr<std::istream> open(const std::string& name) const {
        if (memory) {
            const auto at = memory->find(name);
            return at == memory->end() ? nullptr : std::make_unique<std::istringstream>(at->second, std::ios::binary);
        }
        auto file = std::make_unique<std::ifstream>(schizo::scene::disk_path(dir + name), std::ios::binary);
        return *file ? std::move(file) : nullptr;
    }
};

const char* const kNewerFormat = "it was saved by a newer version of the editor. Update this one to open it";
const char* const kConflict    = "it has a merge conflict that nobody has resolved yet: look for <<<<<<< in the file";
const char* const kNewerOnDisk = "the file on the disk is from a newer version of the editor, and saving over it would "
                                 "delete what this one does not know. Update the editor, or save under another name";

// Where git has put both versions of a line into the file. Read on, one of them
// would win, and the next save would make it look as if nothing had happened.
bool is_conflict(const std::string& line) { return line.compare(0, 8, "<<<<<<< ") == 0; }

}  // namespace

// The format, line by line: KEY=value.
//
//     SCENE_VERSION=2            a prefab: PREFAB_NAME, PREFAB_VERSION
//     SCENE_NAME=north           the header: the scene's name, sky, fog, wind
//     ...
//     ENTITY_COUNT=              ends the header. Without a number: two people who each
//                                add an object would get a conflict in it
//     [ENTITY_x4556123987]       one block for each object, named by its permanent ID, so
//     NAME=Door                  taking one out does not change the lines of the others
//     ID=x4556123987
//     PARENT_ID=x8712340011
//     ...
//
// A new setting gets a line of its own and only when it is not the default. An
// editor that does not know it keeps the line; it does not keep a value added at
// the end of a line it knows. So a new setting does not need a new version. The
// version goes up (kSceneFormat) when an existing line means something else, and
// editors before that refuse the file.
//
// In a prefab, and in the text of a copy, the gameplay components stand in the block
// of their object: COMPONENT=<name><tab><its bytes>. A scene has a file for them
// (north.scene.gameplay). Prefabs up to 0.9.49 have none of them; what was saved with
// the button in the Inspector then has nothing else (see component_prefab).
//
// Version 1, up to 0.9.48, had no version line. ID was the number the object had
// while the editor ran, another one in every run. ACTIVE=0 also stood on every
// object below a switched-off one.

// ============================================================================
// Save
// ============================================================================

// Write one entity as an [ENTITY_x] block. Extracted from SaveScene so that
// PREFABS use the identical writer -- a prefab is a scene file holding one
// subtree, and two writers would drift the moment a component gained a field.
//
// `subtree_ids`, when given, is the set of ids being written: a prefab, or a copy.
// PARENT_ID is emitted only for a parent INSIDE that set, which is what detaches a
// prefab's root from whatever it was parented to in the scene it came from. And the
// gameplay components stand in the block; a scene has them in a file of their own.
// Passing nullptr writes the parent unconditionally, which is the scene-save case.
void write_entity_block(std::ostream& file,
                       const std::shared_ptr<schizo::scene::Entity>& entity,
                       DataFiles& data,
                       const std::unordered_set<uint32_t>* subtree_ids, ObjectGameplay* gameplay = nullptr) {
    const std::string id = permanent_id_text(entity->EnsurePermanentId());
    file << "[ENTITY_" << id << "]\n";
    file << "NAME=" << entity->GetName() << "\n";
    file << "ID=" << id << "\n";
    file << "ACTIVE=" << (entity->IsActive() ? "1" : "0") << "\n";
    file << "TAG=" << entity->GetTag() << "\n";

    if (auto parent = entity->GetParent()) {
        if (!subtree_ids || subtree_ids->count(parent->GetId()))
            file << "PARENT_ID=" << permanent_id_text(parent->EnsurePermanentId()) << "\n";
    }

    if (auto t = entity->GetTransform()) {
        auto pos   = t->GetLocalPosition();
        auto rot   = t->GetLocalRotation();
        auto scale = t->GetLocalScale();
        file << "TRANSFORM_POS="   << pos.x   << "," << pos.y   << "," << pos.z   << "\n";
        file << "TRANSFORM_ROT="   << rot.x   << "," << rot.y   << "," << rot.z   << "," << rot.w << "\n";
        file << "TRANSFORM_SCALE=" << scale.x << "," << scale.y << "," << scale.z << "\n";
    }

    // Built-in MeshComponent (always present on Entity; only emit when
    // a mesh path is actually assigned to keep saves terse).
    if (auto mc = entity->GetMeshComponent()) {
        if (!mc->mesh_path.empty()) {
            file << "MESH_PATH="       << mc->mesh_path << "\n";
            file << "MESH_USE_ASSET="  << (mc->use_asset_mesh ? "1" : "0") << "\n";
        }
    }

    // Rigged character (3.8). Written only when set, like MESH_PATH, so
    // a scene without one round-trips byte-identical.
    if (auto smc = entity->GetSkinnedMeshComponent()) {
        if (smc->active()) {
            file << "SKINNED_PATH="  << smc->gltf_path  << "\n";
            file << "SKINNED_CLIP="  << smc->clip_index << "\n";
            file << "SKINNED_PLAY="  << (smc->playing ? "1" : "0") << "\n";
            file << "SKINNED_SPEED=" << smc->speed      << "\n";
            if (smc->drive_from_motion)
                file << "SKINNED_MOTION=" << smc->idle_clip << "," << smc->move_clip << "," << smc->move_threshold << "\n";
            if (smc->drive_from_gameplay) {
                file << "SKINNED_GAMEPLAY=" << smc->run_speed << "\n";
                file << "SKINNED_CLIPS=" << smc->clips << "\n";
                if (!smc->upper_body.empty()) file << "SKINNED_UPPER=" << smc->upper_body << "\n";
                if (!smc->graph.empty()) file << "SKINNED_GRAPH=" << smc->graph << "\n";
            }
            if (!smc->attach_bone.empty())
                file << "SKINNED_ATTACH=" << smc->attach_bone << "|" << smc->attach_pos.x << "," << smc->attach_pos.y << ","
                     << smc->attach_pos.z << "|" << smc->attach_rot.x << "," << smc->attach_rot.y << "," << smc->attach_rot.z << "\n";
        }
    }

    // Particle emitters (3.9) and NPC agents (3.5), written through
    // reflection. Neither was saved AT ALL before this: configure an
    // emitter or an agent, save, reopen, and the settings were silently
    // gone. That is exactly the failure the reflection work was meant to
    // prevent, and it happened because the reflection was never
    // connected to the serializer.
    //
    // Written when there is anything to it: a switched-off emitter keeps its
    // settings, and an object that never was one adds no lines.
    if (auto* pec = std::as_const(*entity).GetParticleEmitterComponent(); *pec != schizo::scene::ParticleEmitterComponent{}) {
        schizo::scene::write_reflected(
            file, "EMITTER", pec,
            *gws::reflect::reflect<schizo::scene::ParticleEmitterComponent>());
        // vfx_path is a std::string, so offset reflection cannot carry
        // it either -- same limit, same hand-written line. An emitter
        // that forgot which effect it plays falls back to its legacy
        // fields and looks like the wrong effect rather than none.
        if (!pec->vfx_path.empty())
            file << "EMITTER_VFX_PATH=" << pec->vfx_path << "\n";
    }
    if (auto* nac = std::as_const(*entity).GetNpcAgentComponent(); *nac != schizo::scene::NpcAgentComponent{}) {
        schizo::scene::write_reflected(
            file, "NPCAGENT", nac,
            *gws::reflect::reflect<schizo::scene::NpcAgentComponent>());
        // target_name is a std::string, so offset reflection cannot
        // carry it -- an agent that forgot who it was hunting would
        // simply stand still, with nothing to explain why.
        file << "NPCAGENT_TARGET=" << nac->target_name << "\n";
        if (!nac->ability.empty()) file << "NPCAGENT_ABILITY=" << nac->ability << "\n";
    }

    // TransformComponent (separate Component-derived wrapper users can
    // explicitly Add; presence-only marker, no extra data).
    if (entity->GetComponent<schizo::scene::TransformComponent>()) {
        file << "HAS_TRANSFORM_COMP=1\n";
    }

    // MeshRendererComponent — primitive type + color, used by the
    // editor's "+ Add Entity → Cube/Sphere/..." path.
    if (auto mr = entity->GetComponent<schizo::scene::MeshRendererComponent>()) {
        const auto& col = mr->GetColor();
        file << "HAS_MESH_RENDERER=1\n";
        file << "MESH_RENDERER_TYPE="  << static_cast<int>(mr->GetMeshType()) << "\n";
        file << "MESH_RENDERER_COLOR=" << col.r << "," << col.g << "," << col.b << "," << col.a << "\n";
        file << "MESH_RENDERER_ALPHA_MODE="   << static_cast<int>(mr->GetAlphaMode()) << "\n";
        // Preserve the old key for one cycle so scenes saved before
        // the AlphaMode enum still load — handled in the parser too.
        file << "MESH_RENDERER_TRANSPARENT=" << (mr->IsTransparent() ? "1" : "0") << "\n";
        file << "MESH_RENDERER_ALPHA_CUTOFF=" << mr->GetAlphaCutoff() << "\n";
        file << "MESH_RENDERER_METALLIC="    << mr->GetMetallic()    << "\n";
        file << "MESH_RENDERER_ROUGHNESS="   << mr->GetRoughness()   << "\n";
        file << "MESH_RENDERER_OCCLUSION="   << mr->GetOcclusion()   << "\n";
        auto e = mr->GetEmissive();
        file << "MESH_RENDERER_EMISSIVE="    << e.r << "," << e.g << "," << e.b << "\n";
        if (mr->GetEmissiveIntensity() != 1.0f)
            file << "MESH_RENDERER_EMISSIVE_INTENSITY=" << mr->GetEmissiveIntensity() << "\n";
        if (mr->HasAlbedoTexture())
            file << "MESH_RENDERER_ALBEDO_TEX=" << mr->GetAlbedoTexturePath() << "\n";
        // A .mat reference. The inline fields above are still written
        // even when one is assigned: they cost a line each, and they are
        // what the entity falls back to if the material asset is later
        // deleted or moved — losing the object's look entirely because a
        // file went missing would be a much worse outcome than keeping a
        // stale colour.
        if (mr->HasMaterial())
            file << "MESH_RENDERER_MATERIAL=" << mr->GetMaterialPath() << "\n";
        if (mr->GetOverrideAssetMaterial())
            file << "MESH_RENDERER_MATERIAL_OVERRIDE=1\n";
        // Material-instance overrides. Written only when something is
        // actually overridden, so scenes that use none do not churn. The tiling is
        // kept while its override is off, too.
        const bool overrides = mr->GetMaterialOverrides() != 0u;
        if (overrides) file << "MESH_RENDERER_MATOVR=" << mr->GetMaterialOverrides() << "\n";
        if (overrides || mr->GetUvScale() != glm::vec2(1.0f))
            file << "MESH_RENDERER_MATOVR_UVS=" << mr->GetUvScale().x  << ","
                 << mr->GetUvScale().y  << "\n";
        if (overrides || mr->GetUvOffset() != glm::vec2(0.0f))
            file << "MESH_RENDERER_MATOVR_UVO=" << mr->GetUvOffset().x << ","
                 << mr->GetUvOffset().y << "\n";
    }

    // LightComponent — full property emission (previous version emitted
    // these keys but the load path ignored them).
    if (auto light_comp = entity->GetComponent<schizo::scene::LightComponent>()) {
        file << "LIGHT_TYPE="        << static_cast<int>(light_comp->GetType()) << "\n";
        if (!light_comp->IsEnabled()) file << "LIGHT_ENABLED=0\n";
        auto color = light_comp->GetColor();
        file << "LIGHT_COLOR="       << color.r << "," << color.g << "," << color.b << "\n";
        file << "LIGHT_INTENSITY="   << light_comp->GetIntensity() << "\n";
        file << "LIGHT_TEMPERATURE=" << light_comp->GetTemperature() << "\n";

        if (light_comp->GetType() != schizo::scene::LightType::Directional) {
            file << "LIGHT_RANGE=" << light_comp->GetRange() << "\n";
        }

        if (light_comp->GetType() == schizo::scene::LightType::Spot) {
            auto angles = light_comp->GetSpotAngles();
            file << "LIGHT_SPOT_INNER="   << angles.x << "\n";
            file << "LIGHT_SPOT_OUTER="   << angles.y << "\n";
            file << "LIGHT_SPOT_FALLOFF=" << light_comp->GetSpotFalloff() << "\n";
        }

        file << "LIGHT_CAST_SHADOW="    << (light_comp->GetCastShadow() ? "1" : "0") << "\n";
        file << "LIGHT_SHADOW_QUALITY=" << static_cast<int>(light_comp->GetShadowQuality()) << "\n";
        auto shadow_bias = light_comp->GetShadowBias();
        file << "LIGHT_SHADOW_BIAS="    << shadow_bias.x << "," << shadow_bias.y << "\n";
        file << "LIGHT_SHADOW_FILTER="  << light_comp->GetShadowFilterRadius() << "\n";
        auto shadow_planes = light_comp->GetShadowPlanes();
        file << "LIGHT_SHADOW_PLANES="  << shadow_planes.x << "," << shadow_planes.y << "\n";

        if (light_comp->GetType() == schizo::scene::LightType::Directional) {
            file << "LIGHT_CASCADE_COUNT=" << light_comp->GetCascadeCount() << "\n";
        }

        file << "LIGHT_VOLUMETRIC=" << light_comp->GetVolumetricIntensity() << "\n";
        if (light_comp->GetType() == schizo::scene::LightType::Area) {
            auto sz = light_comp->GetAreaSize();
            file << "LIGHT_AREA_SIZE=" << sz.x << "," << sz.y << "\n";
            file << "LIGHT_TWO_SIDED=" << (light_comp->IsTwoSided() ? "1" : "0") << "\n";
        }
        if (!light_comp->GetCookiePath().empty())
            file << "LIGHT_COOKIE=" << light_comp->GetCookiePath() << "\n";
    }

    // CameraComponent — intrinsic camera attached to the entity.
    if (auto cam = entity->GetComponent<schizo::scene::CameraComponent>()) {
        file << "HAS_CAMERA=1\n";
        file << "CAMERA_PROJECTION=" << static_cast<int>(cam->GetProjection()) << "\n";
        file << "CAMERA_FOV="        << cam->GetFOV()                << "\n";
        file << "CAMERA_NEAR="       << cam->GetNearPlane()          << "\n";
        file << "CAMERA_FAR="        << cam->GetFarPlane()           << "\n";
        file << "CAMERA_ORTHO_SIZE=" << cam->GetOrthographicSize()   << "\n";
        const auto& cc = cam->GetClearColor();
        file << "CAMERA_CLEAR_COLOR=" << cc.r << "," << cc.g << "," << cc.b << "," << cc.a << "\n";
    }

    // ColliderComponent — authoring data for Phase 2 physics. The sizes that
    // its shape uses are written, and any other that was set: a cylinder's, and
    // what is left of a shape that was chosen before.
    if (auto col = entity->GetComponent<schizo::scene::ColliderComponent>()) {
        file << "HAS_COLLIDER=1\n";
        file << "COLLIDER_SHAPE=" << static_cast<int>(col->GetShape()) << "\n";
        auto off = col->GetOffset();
        file << "COLLIDER_OFFSET=" << off.x << "," << off.y << "," << off.z << "\n";
        file << "COLLIDER_DYNAMIC=" << (col->IsDynamic() ? "1" : "0") << "\n";
        file << "COLLIDER_MASS=" << col->GetMass() << "\n";
        file << "COLLIDER_FRICTION=" << col->GetFriction() << "\n";
        file << "COLLIDER_BOUNCE=" << col->GetBounce() << "\n";
        file << "COLLIDER_TRIGGER=" << (col->IsTrigger() ? "1" : "0") << "\n";
        file << "COLLIDER_LAYER=" << static_cast<int>(col->GetLayer()) << "\n";
        file << "COLLIDER_MASK=" << col->GetMask() << "\n";

        using Shape = schizo::scene::ColliderShape;
        const Shape shape = col->GetShape();
        const schizo::scene::ColliderComponent plain;
        if (const auto& he = col->GetHalfExtents(); shape == Shape::Box || he != plain.GetHalfExtents())
            file << "COLLIDER_HALF_EXTENTS=" << he.x << "," << he.y << "," << he.z << "\n";
        if (shape == Shape::Sphere || shape == Shape::Capsule || col->GetRadius() != plain.GetRadius())
            file << "COLLIDER_RADIUS=" << col->GetRadius() << "\n";
        if (shape == Shape::Capsule || col->GetHeight() != plain.GetHeight())
            file << "COLLIDER_HEIGHT=" << col->GetHeight() << "\n";
        if (const auto& n = col->GetPlaneNormal(); shape == Shape::Plane || n != plain.GetPlaneNormal())
            file << "COLLIDER_PLANE_NORMAL=" << n.x << "," << n.y << "," << n.z << "\n";
    }

    // Audio Source
    if (auto as = entity->GetComponent<schizo::scene::AudioSourceComponent>()) {
        file << "HAS_AUDIO_SRC=1\n";
        file << "AUDIO_SRC_CLIP="          << as->GetClipPath() << "\n";
        file << "AUDIO_SRC_VOLUME="        << as->GetVolume() << "\n";
        file << "AUDIO_SRC_PITCH="         << as->GetPitch() << "\n";
        file << "AUDIO_SRC_RADIUS="        << as->GetRadius() << "\n";
        file << "AUDIO_SRC_LOOP="          << (as->IsLooping() ? "1" : "0") << "\n";
        file << "AUDIO_SRC_SPATIAL="       << (as->IsSpatial() ? "1" : "0") << "\n";
        file << "AUDIO_SRC_PLAY_ON_START=" << (as->PlayOnStart() ? "1" : "0") << "\n";
        file << "AUDIO_SRC_BUS="           << as->GetBus() << "\n";
    }

    // Audio Listener
    if (auto al = entity->GetComponent<schizo::scene::AudioListenerComponent>()) {
        file << "HAS_AUDIO_LISTENER=1\n";
        file << "AUDIO_LISTENER_GAIN="   << al->GetMasterGain() << "\n";
        file << "AUDIO_LISTENER_ACTIVE=" << (al->IsActive() ? "1" : "0") << "\n";
    }

    // Terrain — params inline + the heightmap in a sidecar binary
    // (<scene>.terrain_<n>.r32) next to the .scene file. See DataFiles.
    if (auto tc = entity->GetComponent<schizo::scene::TerrainComponent>()) {
        const std::string ground  = std::to_string(data.grounds++);
        const std::string terrain = data.prefix + "terrain_" + ground;
        file << "TERRAIN_RES="          << tc->GetResolution() << "\n";
        file << "TERRAIN_SIZE="         << tc->GetSize() << "\n";
        file << "TERRAIN_HEIGHT_SCALE=" << tc->GetHeightScale() << "\n";
        const auto& H = tc->Heights();
        data.write(terrain + ".r32", {{H.data(), H.size() * sizeof(float)}});
        file << "TERRAIN_HEIGHTS=" << terrain << ".r32\n";

        // Splat painting (Phase C): per-layer texture paths + tiling
        // inline, and the RGBA splatmap in a sidecar (<scene>.terrain_<n>.splat:
        // a small "res\n" header line then res*res*4 raw bytes).
        for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
            file << "TERRAIN_LAYER" << i << "=" << tc->GetLayerPath(i) << "\n";
            file << "TERRAIN_TILING" << i << "=" << tc->GetTiling(i) << "\n";
            // A layer's .mat, when it has one. The legacy albedo path
            // above is still written: it is what the layer falls back to
            // if the material is later deleted, and losing a terrain's
            // whole look because one file went missing would be much
            // worse than showing a stale texture.
            if (tc->HasLayerMaterial(i))
                file << "TERRAIN_LAYERMAT" << i << "=" << tc->GetLayerMaterial(i) << "\n";
            // Per-layer surface for layers with no material asset.
            file << "TERRAIN_LAYERMETAL"  << i << "=" << tc->GetLayerMetallic(i)    << "\n";
            file << "TERRAIN_LAYERROUGH"  << i << "=" << tc->GetLayerRoughness(i)   << "\n";
            file << "TERRAIN_LAYERNSCALE" << i << "=" << tc->GetLayerNormalScale(i) << "\n";
            // Where the layer belongs by rule. Written only when it has one, so
            // a scene without rules is byte-for-byte what it was.
            const schizo::scene::TerrainLayerRule& lr = tc->GetLayerRule(i);
            if (lr.enabled)
                file << "TERRAIN_RULE" << i << "=" << lr.min_height << " " << lr.max_height << " " << lr.height_blend << " "
                     << lr.min_slope << " " << lr.max_slope << " " << lr.slope_blend << " " << lr.noise << " "
                     << lr.noise_scale << " " << lr.weight << "\n";
        }
        file << "TERRAIN_TRIPLANAR=" << (tc->GetTriplanar() ? 1 : 0) << "\n";
        file << "TERRAIN_TRISHARP=" << tc->GetTriplanarSharpness() << "\n";
        file << "TERRAIN_VARIATION=" << tc->GetTilingVariation() << "\n";

        const std::string splat_head = std::to_string(tc->SplatResolution()) + "\n";
        const std::vector<uint8_t> S = tc->SplatRGBA(0);   // layers 0-3, the file as before 0.9.23
        data.write(terrain + ".splat", {{splat_head.data(), splat_head.size()}, {S.data(), S.size()}});
        file << "TERRAIN_SPLAT=" << terrain << ".splat\n";
        // Layers 4-7 (0.9.23): a second file of the same form, only when used.
        if (tc->UsesUpperLayers()) {
            const std::vector<uint8_t> S2 = tc->SplatRGBA(4);
            data.write(terrain + ".splat2", {{splat_head.data(), splat_head.size()}, {S2.data(), S2.size()}});
            file << "TERRAIN_SPLAT2=" << terrain << ".splat2\n";
        }
        // Stamps and splines (0.9.24): one line each, and the ground without
        // them in a sidecar so they stay editable after a reload.
        if (tc->HasStack()) {
            for (const auto& st : tc->Stamps())  file << "TERRAIN_STAMP=" << schizo::scene::stamp_to_line(st) << "\n";
            for (const auto& sp : tc->Splines()) file << "TERRAIN_SPLINE=" << schizo::scene::spline_to_line(sp) << "\n";
            if (!tc->StackBaseHeights().empty()) {
                const std::string bytes = schizo::scene::stack_sidecar_bytes(*tc);
                data.write(terrain + ".stack", {{bytes.data(), bytes.size()}});
                file << "TERRAIN_STACK=" << terrain << ".stack\n";
            }
        }

        // Biomes: one line each, paint in a sidecar; moisture settings.
        if (auto bc = entity->GetComponent<schizo::scene::BiomeComponent>()) {
            const auto& ms = bc->Moisture();
            file << "BIOME_MOISTURE=" << ms.reach << " " << ms.noise << " " << ms.noise_scale << " " << ms.seed << "\n";
            const auto& bs = bc->Biomes();
            for (size_t bi = 0; bi < bs.size(); ++bi) {
                const schizo::scene::Biome& b = bs[bi];
                std::string paint_file;
                if (!b.paint.empty()) {
                    paint_file = data.prefix + "biome_" + ground + "_" + std::to_string(bi) + ".paint";
                    data.write(paint_file, {{b.paint.data(), b.paint.size()}});
                }
                file << "BIOME=" << b.color.r << " " << b.color.g << " " << b.color.b << " " << b.min_height << " " << b.max_height << " "
                     << b.height_blend << " " << b.min_moisture << " " << b.max_moisture << " " << b.moisture_blend << " " << b.weight << " "
                     << b.ground_layer << " " << (b.atmosphere ? 1 : 0) << " " << b.ambient_scale << " " << b.fog_scale << " "
                     << b.fog_color.r << " " << b.fog_color.g << " " << b.fog_color.b << " " << b.foliage.size();
                for (float f : b.foliage) file << " " << f;
                file << "|" << b.name << "|" << paint_file << "\n";
            }
        }

        // Foliage layers: settings inline, a painted density mask in a sidecar.
        if (auto fc = entity->GetComponent<schizo::scene::FoliageComponent>()) {
            const auto& layers = fc->Layers();
            for (size_t li = 0; li < layers.size(); ++li) {
                const schizo::scene::FoliageLayer& l = layers[li];
                const schizo::scene::TerrainLayerRule& r = l.rule;
                std::string mask_file;
                if (!l.mask.empty()) {
                    mask_file = data.prefix + "foliage_" + ground + "_" + std::to_string(li) + ".mask";
                    data.write(mask_file, {{l.mask.data(), l.mask.size()}});
                }
                // Numbers first, then the three strings, '|'-separated (a name
                // or a path may hold spaces; neither holds a '|').
                file << "FOLIAGE_LAYER=" << static_cast<int>(l.kind) << " " << l.density << " " << l.min_scale << " "
                     << l.max_scale << " " << l.size << " " << (l.align_to_slope ? 1 : 0) << " " << l.sink << " "
                     << (r.enabled ? 1 : 0) << " " << r.min_height << " " << r.max_height << " " << r.height_blend << " "
                     << r.min_slope << " " << r.max_slope << " " << r.slope_blend << " " << r.noise << " " << r.noise_scale
                     << " " << r.weight << " " << l.on_texture_layer << " " << l.min_texture_weight << " " << l.draw_distance
                     << " " << l.seed << " " << (l.casts_shadow ? 1 : 0) << " " << l.color_a.r << " " << l.color_a.g << " "
                     << l.color_a.b << " " << l.color_b.r << " " << l.color_b.g << " " << l.color_b.b << " " << l.solid;
                // 0.9.18: growth pattern and shape, only when one differs from the
                // default (older engines stop reading after `solid`).
                const bool leafy = l.leafiness != 1.0f;   // 0.9.20, after the crown
                const bool shaped = leafy || l.branch_spread != 1.0f || l.branch_droop != 0.0f || l.crown_start != 1.0f;
                if (shaped || l.clump != 0.0f || l.lean != 0.0f || l.width != 1.0f || l.width_jitter != 0.0f)
                    file << " " << l.clump << " " << l.clump_size << " " << l.clump_seed << " " << l.clump_scale
                         << " " << l.lean << " " << l.width << " " << l.width_jitter;
                if (shaped)   // 0.9.19: the crown's shape, after the growth numbers
                    file << " " << l.branch_spread << " " << l.branch_droop << " " << l.crown_start;
                if (leafy) file << " " << l.leafiness;
                file << "|" << l.name << "|"
                     << l.model_path << "|" << mask_file;
                if (!l.material_path.empty() || !l.bark_material_path.empty())
                    file << "|" << l.material_path;   // 0.9.4: only when set
                if (!l.bark_material_path.empty()) file << "|" << l.bark_material_path;   // 0.9.20
                file << "\n";
            }
        }

        // Holes (caves) — sidecar of res*res bytes, only when any set.
        if (tc->AnyHoles()) {
            const auto& H2 = tc->Holes();
            data.write(terrain + ".holes", {{H2.data(), H2.size()}});
            file << "TERRAIN_HOLES=" << terrain << ".holes\n";
        }

        // Settled water (W4.6): the current a Settle water run found --
        // sidecar of an int32 res, then res*res (x, z) floats (NaN: none).
        if (tc->HasSettledFlow()) {
            const int32_t res = tc->SettledFlowRes();
            const auto& F = tc->SettledFlow();
            data.write(terrain + ".flow", {{&res, sizeof(res)}, {F.data(), F.size() * sizeof(glm::vec2)}});
            file << "TERRAIN_FLOW=" << terrain << ".flow\n";
        }

        // Integrated water.
        if (tc->IsWaterEnabled()) {
            const auto& wd = tc->GetWaterDeepColor();
            const auto& ws = tc->GetWaterShallowColor();
            file << "TERRAIN_WATER=" << (tc->IsWaterPhysical() ? 1 : 0)
                 << "," << tc->GetWaterLevel() << "\n";
            file << "TERRAIN_WATER_DEEP="    << wd.r << "," << wd.g << "," << wd.b << "\n";
            file << "TERRAIN_WATER_SHALLOW=" << ws.r << "," << ws.g << "," << ws.b << "\n";
            file << "TERRAIN_WATER_WAVES=" << tc->GetWaterWaveHeight() << ","
                 << tc->GetWaterWaveSpeed() << "," << tc->GetWaterWaveScale() << "\n";
            if (tc->IsWaterToHorizon()) file << "TERRAIN_WATER_HORIZON=1\n";
            file << "TERRAIN_WATER_LOOK=" << tc->GetWaterClarity() << ","
                 << tc->GetWaterReflectivity() << "\n";
        }
    }

    // Script component (Stage 12).
    if (auto sc = entity->GetComponent<schizo::scene::ScriptComponent>()) {
        file << "SCRIPT_PATH="    << sc->GetScriptPath() << "\n";
        file << "SCRIPT_ENABLED=" << (sc->IsEnabled() ? "1" : "0") << "\n";
        for (const auto& [k, v] : sc->Params())
            file << "SCRIPT_PARAM=" << k << "=" << v << "\n";
    }

    // Water component (terrain expansion).
    if (auto wc = entity->GetComponent<schizo::scene::WaterComponent>()) {
        file << "WATER_PHYSICAL=" << (wc->IsPhysical() ? "1" : "0") << "\n";
        const auto& sz = wc->GetSize();
        const auto& dc = wc->GetDeepColor();
        const auto& sc2 = wc->GetShallowColor();
        file << "WATER_SIZE="    << sz.x << "," << sz.y << "\n";
        file << "WATER_DEEP="    << dc.r << "," << dc.g << "," << dc.b << "\n";
        file << "WATER_SHALLOW=" << sc2.r << "," << sc2.g << "," << sc2.b << "\n";
        file << "WATER_WAVES="   << wc->GetWaveHeight() << "," << wc->GetWaveSpeed()
             << "," << wc->GetWaveScale() << "\n";
        file << "WATER_LOOK="    << wc->GetClarity() << "," << wc->GetReflectivity() << "\n";
        if (wc->GetPriority() != 0) file << "WATER_PRIORITY=" << wc->GetPriority() << "\n";
        if (wc->GetRiverBed() != 0) file << "WATER_BED=" << wc->GetRiverBed() << "\n";
        if (wc->HasSeed()) file << "WATER_SEED=" << wc->GetSeed().x << "," << wc->GetSeed().y << "\n";
        if (wc->HasMask()) {
            // nx,nz, then run lengths: water-free, water, water-free, ... row by row
            file << "WATER_MASK=" << wc->GetMaskNx() << "," << wc->GetMaskNz() << ",";
            const auto& m = wc->GetMask();
            uint8_t cur = 0;
            size_t  run = 0;
            bool    first = true;
            for (size_t i = 0; i <= m.size(); ++i) {
                const uint8_t v = i < m.size() ? (m[i] ? 1 : 0) : static_cast<uint8_t>(cur ^ 1u);
                if (v == cur) { ++run; continue; }
                file << (first ? "" : " ") << run;
                first = false;
                cur = v;
                run = 1;
            }
            file << "\n";
        }
        if (wc->IsRiver()) {
            // x,z,level,half-width per point, ';' between them
            file << "WATER_PATH=";
            for (size_t i = 0; i < wc->GetPath().size(); ++i) {
                const glm::vec4& q = wc->GetPath()[i];
                file << (i ? ";" : "") << q.x << "," << q.y << "," << q.z << "," << q.w;
            }
            file << "\n";
        }
    }

    // Fog volume (0.9.3): shape + size; colour + density; glow + soft edge.
    if (auto fv = entity->GetComponent<schizo::scene::FogVolumeComponent>()) {
        const auto& sz = fv->GetSize();
        const auto& c  = fv->GetColor();
        const auto& g  = fv->GetGlow();
        file << "FOG_VOLUME=" << static_cast<int>(fv->GetShape()) << "," << sz.x << "," << sz.y << "," << sz.z << "\n";
        file << "FOG_VOLUME_LOOK=" << c.r << "," << c.g << "," << c.b << "," << fv->GetDensity() << "\n";
        file << "FOG_VOLUME_GLOW=" << g.r << "," << g.g << "," << g.b << "," << fv->GetEdge() << "\n";
    }

    // Dry volume (W6.2): shape + size -- water stays out of it.
    if (auto dv = entity->GetComponent<schizo::scene::DryVolumeComponent>()) {
        const auto& sz = dv->GetSize();
        file << "DRY_VOLUME=" << static_cast<int>(dv->GetShape()) << "," << sz.x << "," << sz.y << "," << sz.z << "\n";
    }

    const auto* kept = entity->GetKeptText();
    if (kept)
        for (const std::string& line : kept->lines) file << line << "\n";
    if (subtree_ids && gameplay)
        for (const std::string& line : gameplay->components(*entity)) file << "COMPONENT=" << line << "\n";
    else if (subtree_ids && kept)
        for (const std::string& line : kept->components) file << "COMPONENT=" << line << "\n";

    file << "\n";
}

int SceneSerializer::FormatOf(const std::string& path) {
    std::ifstream file(schizo::scene::disk_path(path));
    if (!file) return 0;
    std::string line;
    // In the header, among the first lines.
    for (int n = 0; n < 50 && schizo::scene::read_line(file, line) && line.compare(0, 1, "[") != 0; ++n) {
        const size_t eq = line.find("_VERSION=");
        if (eq != std::string::npos && line.find('=') == eq + 8) return std::max(1, std::atoi(line.c_str() + eq + 9));
    }
    return 1;
}

std::string SceneSerializer::WhyNot(const std::string& path) {
    if (FormatOf(path) > kSceneFormat) return kNewerFormat;
    std::ifstream file(schizo::scene::disk_path(path));
    std::string line;
    while (std::getline(file, line))
        if (is_conflict(line)) return kConflict;
    return {};
}

bool SceneSerializer::SaveScene(const std::string& filepath,
                                const std::shared_ptr<schizo::scene::Scene>& scene) {
    if (!scene) {
        spdlog::error("Cannot save null scene");
        return false;
    }
    schizo::scene::SaveFiles files;
    std::string why;
    if (!WriteScene(files, filepath, scene, &why)) {
        spdlog::error("Scene not saved to {}: {}", filepath, why);
        return false;
    }
    if (!files.commit()) {
        spdlog::error("Scene not saved to {}: {}", filepath, files.error());
        return false;
    }
    spdlog::info("Scene saved successfully to: {}", filepath);
    return true;
}

bool SceneSerializer::WriteScene(schizo::scene::SaveFiles& files, const std::string& filepath,
                                 const std::shared_ptr<schizo::scene::Scene>& scene, std::string* why) {
    const std::string path = schizo::scene::to_utf8(filepath);
    if (FormatOf(path) > kSceneFormat) {
        if (why) *why = kNewerOnDisk;
        return false;
    }
    std::ofstream& file = files.open(path);
    gws::assets::exact_numbers(file);
    DataFiles data(files, path);

    try {
        file << "SCENE_VERSION=" << kSceneFormat << "\n";
        file << "SCENE_NAME=" << scene->GetName() << "\n";
        // Scene-bound environment (sky). Empty SKY_HDR = procedural sky.
        file << "SKY_HDR=" << scene->GetSkyHdr() << "\n";
        file << "SKY_INTENSITY=" << scene->GetSkyIntensity() << "\n";
        if (scene->GetSkyFixedExposure()) file << "SKY_FIXED_EXPOSURE=1\n";   // 0.9.20: only when on
        // The scene's air (0.9.4). Written only when it has fog or is not the default,
        // so a scene without one reads as before.
        {
            const schizo::scene::SceneAtmosphere& a = scene->GetAtmosphere();
            const schizo::scene::SceneAtmosphere d{};
            const bool same = !a.fog && a.density == d.density && a.height_base == d.height_base &&
                              a.height_falloff == d.height_falloff && a.range == d.range && a.colour == d.colour &&
                              a.ambient == d.ambient && a.sun_scatter == d.sun_scatter && a.anisotropy == d.anisotropy &&
                              a.back_scatter == d.back_scatter && a.local_lights == d.local_lights && a.wisps == d.wisps &&
                              a.wisp_size == d.wisp_size && a.wind == d.wind && a.foliage_wind == d.foliage_wind && a.tree_stiffness == d.tree_stiffness &&
                              a.gusts == d.gusts;
            if (!same) {
                file << "FOG=" << (a.fog ? 1 : 0) << "," << a.density << "," << a.height_base << "," << a.height_falloff
                     << "," << a.range << "\n";
                file << "FOG_COLOUR=" << a.colour.r << "," << a.colour.g << "," << a.colour.b << "\n";
                file << "FOG_AMBIENT=" << a.ambient.r << "," << a.ambient.g << "," << a.ambient.b << "\n";
                file << "FOG_LIGHT=" << a.sun_scatter << "," << a.anisotropy << "," << a.back_scatter << "," << a.local_lights
                     << "\n";
                file << "FOG_WISPS=" << a.wisps << "," << a.wisp_size << "," << a.wind.x << "," << a.wind.y << "," << a.wind.z
                     << "\n";
                file << "WIND=" << a.foliage_wind << "," << a.gusts << "," << a.tree_stiffness << "\n";   // 0.9.13 sway; 0.9.14 stiffness
            }
        }
        const schizo::scene::KeptText& kept = std::as_const(*scene).GetKeptText();
        for (const std::string& line : kept.lines) file << line << "\n";
        file << "ENTITY_COUNT=\n";
        file << "\n";

        for (const auto& entity : scene->GetEntities())
            if (entity) write_entity_block(file, entity, data, nullptr);
        for (size_t i = 0; i < kept.sections.size(); ++i) {
            if (i > 0 && kept.sections[i][0] == '[') file << "\n";
            file << kept.sections[i] << "\n";
        }
        return true;
    } catch (const std::exception& e) {
        spdlog::error("Exception while saving scene: {}", e.what());
        if (why) *why = e.what();
        return false;
    }
}

// Depth-first collection of a subtree, parents before children. The order
// matters on load only as far as the id map is concerned -- parents are
// resolved in a second pass either way -- but a file a person can read with
// the root at the top is worth the two lines it costs.
namespace {
void collect_subtree(const std::shared_ptr<schizo::scene::Entity>& e,
                     std::vector<std::shared_ptr<schizo::scene::Entity>>& out) {
    if (!e) return;
    out.push_back(e);
    for (const auto& c : e->GetChildren()) collect_subtree(c, out);
}
} // namespace

// The blocks of these objects with everything below them, parents before children.
// One that hangs below another of them comes with that one.
static std::size_t write_objects(std::ostream& file, DataFiles& data,
                                 const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects, ObjectGameplay* gameplay) {
    std::unordered_set<const schizo::scene::Entity*> chosen, done;
    for (const auto& e : objects) chosen.insert(e.get());
    std::vector<std::shared_ptr<schizo::scene::Entity>> all;
    for (const auto& e : objects) {
        if (!e || !done.insert(e.get()).second) continue;
        bool below = false;
        for (auto p = e->GetParent(); p && !below; p = p->GetParent()) below = chosen.count(p.get()) != 0;
        if (!below) collect_subtree(e, all);
    }

    // The id set the writer consults. Built BEFORE anything is written, so a
    // child whose parent is outside the subtree cannot smuggle in a dangling
    // PARENT_ID that would land it at the scene root on load with no warning.
    std::unordered_set<uint32_t> ids;
    ids.reserve(all.size());
    for (const auto& e : all) ids.insert(e->GetId());
    for (const auto& e : all) write_entity_block(file, e, data, &ids, gameplay);
    return all.size();
}

ObjectText SceneSerializer::WriteObjects(const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects, ObjectGameplay* gameplay) {
    ObjectText out;
    std::ostringstream text;
    gws::assets::exact_numbers(text);
    DataFiles data(out);
    text << "PREFAB_VERSION=" << kSceneFormat << "\n\n";
    if (write_objects(text, data, objects, gameplay) > 0) out.text = text.str();
    return out;
}

bool SceneSerializer::SavePrefab(const std::string& filepath,
                                 const std::shared_ptr<schizo::scene::Entity>& root, ObjectGameplay* gameplay, std::string* why) {
    if (!root) {
        spdlog::error("Cannot save a null entity as a prefab");
        return false;
    }

    schizo::scene::SaveFiles files;
    const std::string path = schizo::scene::to_utf8(filepath);
    if (FormatOf(path) > kSceneFormat) {
        if (why) *why = kNewerOnDisk;
        spdlog::error("Prefab not saved to {}: {}", filepath, kNewerOnDisk);
        return false;
    }
    std::ofstream& file = files.open(path);
    gws::assets::exact_numbers(file);
    DataFiles data(files, path);

    try {
        file << "PREFAB_NAME=" << root->GetName() << "\n";
        file << "PREFAB_VERSION=" << kSceneFormat << "\n";
        if (const auto* kept = root->GetKeptText())
            for (const std::string& line : kept->header) file << line << "\n";
        file << "ENTITY_COUNT=\n";
        file << "\n";
        const std::size_t count = write_objects(file, data, {root}, gameplay);
        if (!files.commit()) {
            if (why) *why = files.error();
            spdlog::error("Prefab not saved to {}: {}", filepath, files.error());
            return false;
        }
        spdlog::info("Prefab '{}' saved to {} ({} entities)", root->GetName(), filepath, count);
        return true;
    } catch (const std::exception& e) {
        spdlog::error("Exception while saving prefab: {}", e.what());
        if (why) *why = e.what();
        return false;
    }
}

// ============================================================================
// Load
// ============================================================================

namespace {

// Holds everything parsed for one entity until we can construct + wire it.
struct ParsedEntity {
    uint64_t saved_id = 0;        // 0 = the file has none for it
    uint64_t parent_id = 0;       // 0 = no parent
    std::vector<std::string> unknown;   // lines for a newer version
    std::vector<std::string> components;   // gameplay: "Name<tab>bytes"
    std::string name = "Entity";
    std::string tag;
    bool active = true;

    glm::vec3 local_pos{0.0f};
    glm::quat local_rot{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 local_scale{1.0f};

    std::string mesh_path;
    // Whole components rather than a field-per-field mirror: that mirror was
    // one of the four places a new field had to be added by hand, and it is the
    // one where forgetting produced no symptom at all.
    schizo::scene::ParticleEmitterComponent emitter;
    schizo::scene::NpcAgentComponent        npc;
    bool                                    has_emitter = false;
    bool                                    has_npc     = false;

    std::string skinned_path;
    int         skinned_clip  = 0;
    bool        skinned_play  = true;
    float       skinned_speed = 1.0f;
    bool        skinned_motion = false;
    glm::vec3   skinned_motion_v{0.0f, 1.0f, 0.15f};   // idle clip, move clip, threshold
    bool        skinned_gameplay = false;
    float       skinned_run = 3.2f;
    std::string skinned_clips, skinned_upper, skinned_attach_bone, skinned_graph;
    glm::vec3   skinned_attach_pos{0.0f}, skinned_attach_rot{0.0f};
    bool mesh_use_asset = false;

    bool has_transform_comp = false;

    bool has_mesh_renderer = false;
    int  mesh_renderer_type = 0;
    glm::vec4 mesh_renderer_color{1.0f};
    bool mesh_renderer_transparent = false;       // legacy key
    int  mesh_renderer_alpha_mode  = 0;            // 0=Opaque, 1=Cutout, 2=Blend
    bool mesh_renderer_has_alpha_mode = false;
    float mesh_renderer_alpha_cutoff = 0.5f;
    float mesh_renderer_metallic   = 0.05f;
    float mesh_renderer_roughness  = 0.7f;
    float mesh_renderer_occlusion  = 1.0f;
    glm::vec3 mesh_renderer_emissive{0.0f};
    float mesh_renderer_emissive_intensity = 1.0f;
    std::string mesh_renderer_albedo_tex;
    std::string mesh_renderer_material;              // .mat asset; wins over the inline fields
    bool mesh_renderer_override_asset_mat = false;
    uint32_t  mesh_renderer_matovr = 0;
    glm::vec2 mesh_renderer_uv_scale{1.0f, 1.0f};
    glm::vec2 mesh_renderer_uv_offset{0.0f, 0.0f};

    bool has_light = false;
    int  light_type = 0;
    bool light_enabled = true;
    glm::vec3 light_color{1.0f};
    bool light_has_color = false;
    float light_intensity = 1.0f;
    float light_temperature = 0.0f;
    float light_range = 10.0f;
    glm::vec2 light_spot_angles{15.0f, 30.0f};
    float light_spot_falloff = 1.0f;
    bool  light_cast_shadow = false;
    int   light_shadow_quality = 0;
    glm::vec2 light_shadow_bias{0.005f, 0.0f};
    float light_shadow_filter = 2.0f;
    glm::vec2 light_shadow_planes{0.1f, 100.0f};
    int   light_cascade_count = 1;
    float light_volumetric = 0.0f;
    glm::vec2 light_area_size{2.0f, 2.0f};
    bool      light_two_sided = false;
    std::string light_cookie;

    bool has_collider = false;
    int  collider_shape = 0;                       // Box
    glm::vec3 collider_half_extents{0.5f};
    float collider_radius = 0.5f;
    float collider_height = 1.0f;
    glm::vec3 collider_plane_normal{0.0f, 1.0f, 0.0f};
    glm::vec3 collider_offset{0.0f};
    bool collider_dynamic = false;
    float collider_mass = 1.0f;
    float collider_friction = 0.5f;
    float collider_bounce = 0.2f;
    bool collider_trigger = false;
    int  collider_layer = 0;
    uint32_t collider_mask = 0xFFFFFFFFu;

    bool      has_camera         = false;
    int       camera_projection  = 0;   // 0=Perspective, 1=Orthographic
    float     camera_fov         = 60.0f;
    float     camera_near        = 0.1f;
    float     camera_far         = 1000.0f;
    float     camera_ortho_size  = 5.0f;
    glm::vec4 camera_clear_color = glm::vec4(0.1f, 0.1f, 0.1f, 1.0f);

    bool        has_audio_src           = false;
    std::string audio_src_clip;
    float       audio_src_volume        = 1.0f;
    float       audio_src_pitch         = 1.0f;
    float       audio_src_radius        = 10.0f;
    bool        audio_src_loop          = false;
    bool        audio_src_spatial       = true;
    bool        audio_src_play_on_start = false;
    std::string audio_src_bus           = "Master";

    bool        has_audio_listener      = false;
    float       audio_listener_gain     = 1.0f;
    bool        audio_listener_active   = true;

    bool        has_terrain          = false;
    int         terrain_res          = 64;
    float       terrain_size         = 100.0f;
    float       terrain_height_scale = 1.0f;
    std::string terrain_heights_file;
    std::string terrain_layer[schizo::scene::kTerrainLayers];
    std::string terrain_layer_mat[schizo::scene::kTerrainLayers];
    float       terrain_tiling[schizo::scene::kTerrainLayers] = {16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f};
    // Defaults match TerrainComponent's, so a scene written before these keys
    // existed loads with exactly the surface it had.
    float       terrain_layer_metal[schizo::scene::kTerrainLayers]  = {};
    float       terrain_layer_rough[schizo::scene::kTerrainLayers]  = {0.95f, 0.95f, 0.95f, 0.95f, 0.95f, 0.95f, 0.95f, 0.95f};
    float       terrain_layer_nscale[schizo::scene::kTerrainLayers] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    schizo::scene::TerrainLayerRule terrain_rule[schizo::scene::kTerrainLayers];
    bool        terrain_triplanar = false;
    float       terrain_tri_sharp = 4.0f;
    float       terrain_variation = 1.0f;   // 0.9.4: scenes saved before it get it
    std::string terrain_splat_file;
    std::string terrain_splat2_file;   // layers 4-7 (0.9.23)
    std::vector<schizo::scene::TerrainStamp>  terrain_stamps;    // 0.9.24
    std::vector<schizo::scene::TerrainSpline> terrain_splines;
    std::string terrain_stack_file;
    std::string terrain_holes_file;
    std::string terrain_flow_file;   // W4.6
    std::vector<schizo::scene::Biome>        biomes;
    std::vector<std::string>                 biome_paints;
    bool                                     has_biomes = false;
    schizo::scene::MoistureSettings          biome_moisture;
    std::vector<schizo::scene::FoliageLayer> foliage;
    std::vector<std::string>                 foliage_masks;   // sidecar per layer, "" for none
    bool        terrain_water          = false;
    bool        terrain_water_physical = true;
    float       terrain_water_level    = 0.5f;
    glm::vec3   terrain_water_deep     = glm::vec3(0.02f, 0.12f, 0.18f);
    glm::vec3   terrain_water_shallow  = glm::vec3(0.10f, 0.45f, 0.50f);
    glm::vec3   terrain_water_waves    = glm::vec3(0.18f, 1.0f, 14.0f);
    glm::vec2   terrain_water_look     = glm::vec2(4.0f, 0.8f);
    bool        terrain_water_horizon  = false;   // W5.3

    bool        has_script     = false;
    std::string script_path;
    bool        script_enabled = true;
    std::vector<std::pair<std::string, std::string>> script_params;  // name -> value

    bool      has_water       = false;
    bool      water_physical  = true;
    glm::vec2 water_size      = glm::vec2(60.0f);
    glm::vec3 water_deep      = glm::vec3(0.02f, 0.12f, 0.18f);
    glm::vec3 water_shallow   = glm::vec3(0.10f, 0.45f, 0.50f);
    glm::vec3 water_waves     = glm::vec3(0.18f, 1.0f, 14.0f);   // height, speed, scale
    glm::vec2 water_look      = glm::vec2(4.0f, 0.8f);           // clarity, reflectivity
    int       water_priority  = 0;                               // 0.9.28
    int       water_bed       = 0;                               // W6.3: a river's bed shape
    bool      has_water_seed  = false;                           // 0.9.30: where a lake was filled from
    glm::vec2 water_seed      = glm::vec2(0.0f);
    std::vector<glm::vec4> water_path;                          // a river (x, z, level, half width)
    int water_mask_nx = 0, water_mask_nz = 0;                   // a lake's shape
    std::vector<uint8_t> water_mask;

    bool      has_fog_volume = false;                            // 0.9.3
    int       fog_shape      = 0;
    glm::vec3 fog_size       = glm::vec3(8.0f, 3.0f, 8.0f);
    glm::vec4 fog_look       = glm::vec4(1.0f, 1.0f, 1.0f, 0.15f);  // colour, density
    glm::vec4 fog_glow       = glm::vec4(0.0f, 0.0f, 0.0f, 0.3f);   // glow, edge

    bool      has_dry_volume = false;                            // W6.2
    int       dry_shape      = 0;
    glm::vec3 dry_size       = glm::vec3(4.0f, 2.0f, 8.0f);
};

// Helper: does `line` start with `key=`? If so, return the value portion.
bool starts_with(const std::string& line, const char* key, std::string& out_value) {
    size_t key_len = std::strlen(key);
    if (line.size() < key_len + 1) return false;
    if (line.compare(0, key_len, key) != 0) return false;
    if (line[key_len] != '=') return false;
    out_value = line.substr(key_len + 1);
    return true;
}

// Whole numbers. One that cannot be read is 0: it must not stop the whole scene
// from loading, as the exception of std::stoi did.
int      whole(const std::string& v) { return static_cast<int>(std::strtol(v.c_str(), nullptr, 10)); }
uint32_t bits(const std::string& v)  { return static_cast<uint32_t>(std::strtoull(v.c_str(), nullptr, 10)); }

// False when the line says nothing to this version: a newer one wrote it.
bool apply_line_to_entity(ParsedEntity& p, const std::string& line) {
    std::string v;
    if (starts_with(line, "NAME", v)) { p.name = v; return true; }
    if (starts_with(line, "ID", v))   { p.saved_id = read_permanent_id(v); return true; }
    if (starts_with(line, "ACTIVE", v)) { p.active = (v == "1"); return true; }
    if (starts_with(line, "TAG", v))    { p.tag = v; return true; }
    if (starts_with(line, "PARENT_ID", v)) { p.parent_id = read_permanent_id(v); return true; }

    if (starts_with(line, "TRANSFORM_POS", v)) {
        float x = 0, y = 0, z = 0;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.local_pos = {x, y, z};
        return true;
    }
    if (starts_with(line, "TRANSFORM_ROT", v)) {
        float x = 0, y = 0, z = 0, w = 1;
        std::sscanf(v.c_str(), "%f,%f,%f,%f", &x, &y, &z, &w);
        p.local_rot = glm::quat(w, x, y, z);  // glm::quat ctor is (w, x, y, z)
        return true;
    }
    if (starts_with(line, "TRANSFORM_SCALE", v)) {
        float x = 1, y = 1, z = 1;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.local_scale = {x, y, z};
        return true;
    }

    // Reflected components first: they own any line starting with their
    // prefix, and fall through when they do not recognise the key, so every
    // legacy parser below still gets its turn and old scenes keep loading.
    if (starts_with(line, "NPCAGENT_TARGET", v)) { p.npc.target_name = v; p.has_npc = true; return true; }
    if (starts_with(line, "NPCAGENT_ABILITY", v)) { p.npc.ability = v; p.has_npc = true; return true; }
    if (starts_with(line, "EMITTER_VFX_PATH", v)) { p.emitter.vfx_path = v; p.has_emitter = true; return true; }
    if (schizo::scene::apply_reflected_line(
            "EMITTER", line, &p.emitter,
            *gws::reflect::reflect<schizo::scene::ParticleEmitterComponent>())) {
        p.has_emitter = true; return true;
    }
    if (schizo::scene::apply_reflected_line(
            "NPCAGENT", line, &p.npc,
            *gws::reflect::reflect<schizo::scene::NpcAgentComponent>())) {
        p.has_npc = true; return true;
    }

    if (starts_with(line, "SKINNED_PATH", v))  { p.skinned_path = v; return true; }
    if (starts_with(line, "SKINNED_CLIP", v))  { p.skinned_clip = std::atoi(v.c_str()); return true; }
    if (starts_with(line, "SKINNED_PLAY", v))  { p.skinned_play = (v == "1"); return true; }
    if (starts_with(line, "SKINNED_SPEED", v)) { p.skinned_speed = static_cast<float>(std::atof(v.c_str())); return true; }
    if (starts_with(line, "SKINNED_MOTION", v)) {
        p.skinned_motion = true;
        std::sscanf(v.c_str(), "%f,%f,%f", &p.skinned_motion_v.x, &p.skinned_motion_v.y, &p.skinned_motion_v.z);
        return true;
    }
    if (starts_with(line, "SKINNED_GAMEPLAY", v)) { p.skinned_gameplay = true; p.skinned_run = static_cast<float>(std::atof(v.c_str())); return true; }
    if (starts_with(line, "SKINNED_CLIPS", v))    { p.skinned_clips = v; return true; }
    if (starts_with(line, "SKINNED_UPPER", v))    { p.skinned_upper = v; return true; }
    if (starts_with(line, "SKINNED_GRAPH", v))    { p.skinned_graph = v; return true; }
    if (starts_with(line, "SKINNED_ATTACH", v)) {
        const size_t a = v.find('|'), b = a == std::string::npos ? std::string::npos : v.find('|', a + 1);
        p.skinned_attach_bone = v.substr(0, a);
        if (a != std::string::npos)
            std::sscanf(v.c_str() + a + 1, "%f,%f,%f", &p.skinned_attach_pos.x, &p.skinned_attach_pos.y, &p.skinned_attach_pos.z);
        if (b != std::string::npos)
            std::sscanf(v.c_str() + b + 1, "%f,%f,%f", &p.skinned_attach_rot.x, &p.skinned_attach_rot.y, &p.skinned_attach_rot.z);
        return true;
    }
    if (starts_with(line, "MESH_PATH", v))      { p.mesh_path = v; return true; }
    if (starts_with(line, "MESH_USE_ASSET", v)) { p.mesh_use_asset = (v == "1"); return true; }

    if (starts_with(line, "HAS_TRANSFORM_COMP", v)) { p.has_transform_comp = (v == "1"); return true; }

    if (starts_with(line, "HAS_MESH_RENDERER", v))    { p.has_mesh_renderer = (v == "1"); return true; }
    if (starts_with(line, "MESH_RENDERER_TYPE", v))   { p.mesh_renderer_type = whole(v); return true; }
    if (starts_with(line, "MESH_RENDERER_COLOR", v)) {
        float r = 1, g = 1, b = 1, a = 1;
        std::sscanf(v.c_str(), "%f,%f,%f,%f", &r, &g, &b, &a);
        p.mesh_renderer_color = {r, g, b, a};
        return true;
    }
    if (starts_with(line, "MESH_RENDERER_ALPHA_MODE", v))   { p.mesh_renderer_alpha_mode = whole(v); p.mesh_renderer_has_alpha_mode = true; return true; }
    if (starts_with(line, "MESH_RENDERER_TRANSPARENT", v))  { p.mesh_renderer_transparent = (v == "1"); return true; }
    if (starts_with(line, "MESH_RENDERER_ALPHA_CUTOFF", v)) { read_float(v, p.mesh_renderer_alpha_cutoff); return true; }
    if (starts_with(line, "MESH_RENDERER_METALLIC", v))     { read_float(v, p.mesh_renderer_metallic); return true; }
    if (starts_with(line, "MESH_RENDERER_ROUGHNESS", v))    { read_float(v, p.mesh_renderer_roughness); return true; }
    if (starts_with(line, "MESH_RENDERER_OCCLUSION", v))    { read_float(v, p.mesh_renderer_occlusion); return true; }
    if (starts_with(line, "MESH_RENDERER_EMISSIVE", v)) {
        float r = 0, g = 0, b = 0;
        std::sscanf(v.c_str(), "%f,%f,%f", &r, &g, &b);
        p.mesh_renderer_emissive = {r, g, b};
        return true;
    }
    if (starts_with(line, "MESH_RENDERER_EMISSIVE_INTENSITY", v)) { read_float(v, p.mesh_renderer_emissive_intensity); return true; }
    if (starts_with(line, "MESH_RENDERER_ALBEDO_TEX", v)) { p.mesh_renderer_albedo_tex = v; return true; }
    // Checked before MESH_RENDERER_MATERIAL so the longer key wins the prefix
    // match — starts_with is a prefix test, and "MESH_RENDERER_MATERIAL" is a
    // prefix of "MESH_RENDERER_MATERIAL_OVERRIDE".
    if (starts_with(line, "MESH_RENDERER_MATERIAL_OVERRIDE", v)) { p.mesh_renderer_override_asset_mat = (v == "1"); return true; }
    // The two UV keys are tested before the bare MATOVR key they extend.
    if (starts_with(line, "MESH_RENDERER_MATOVR_UVS", v)) { std::sscanf(v.c_str(), "%f,%f", &p.mesh_renderer_uv_scale.x,  &p.mesh_renderer_uv_scale.y);  return true; }
    if (starts_with(line, "MESH_RENDERER_MATOVR_UVO", v)) { std::sscanf(v.c_str(), "%f,%f", &p.mesh_renderer_uv_offset.x, &p.mesh_renderer_uv_offset.y); return true; }
    if (starts_with(line, "MESH_RENDERER_MATOVR", v))     { p.mesh_renderer_matovr = bits(v); return true; }
    if (starts_with(line, "MESH_RENDERER_MATERIAL", v)) { p.mesh_renderer_material = v; return true; }

    if (starts_with(line, "LIGHT_TYPE", v))        { p.has_light = true; p.light_type = whole(v); return true; }
    if (starts_with(line, "LIGHT_ENABLED", v))     { p.light_enabled = (v == "1"); return true; }
    if (starts_with(line, "LIGHT_COLOR", v)) {
        float r = 1, g = 1, b = 1;
        std::sscanf(v.c_str(), "%f,%f,%f", &r, &g, &b);
        p.light_color = {r, g, b};
        p.light_has_color = true;
        return true;
    }
    if (starts_with(line, "LIGHT_INTENSITY", v))   { read_float(v, p.light_intensity); return true; }
    if (starts_with(line, "LIGHT_TEMPERATURE", v)) { read_float(v, p.light_temperature); return true; }
    if (starts_with(line, "LIGHT_RANGE", v))       { read_float(v, p.light_range); return true; }
    if (starts_with(line, "LIGHT_SPOT_INNER", v))  { read_float(v, p.light_spot_angles.x); return true; }
    if (starts_with(line, "LIGHT_SPOT_OUTER", v))  { read_float(v, p.light_spot_angles.y); return true; }
    if (starts_with(line, "LIGHT_SPOT_FALLOFF", v)) { read_float(v, p.light_spot_falloff); return true; }
    if (starts_with(line, "LIGHT_CAST_SHADOW", v))  { p.light_cast_shadow = (v == "1"); return true; }
    if (starts_with(line, "LIGHT_SHADOW_QUALITY", v)) { p.light_shadow_quality = whole(v); return true; }
    if (starts_with(line, "LIGHT_SHADOW_BIAS", v)) {
        float x = 0.005f, y = 0.0f;
        std::sscanf(v.c_str(), "%f,%f", &x, &y);
        p.light_shadow_bias = {x, y};
        return true;
    }
    if (starts_with(line, "LIGHT_SHADOW_FILTER", v)) { read_float(v, p.light_shadow_filter); return true; }
    if (starts_with(line, "LIGHT_SHADOW_PLANES", v)) {
        float x = 0.1f, y = 100.0f;
        std::sscanf(v.c_str(), "%f,%f", &x, &y);
        p.light_shadow_planes = {x, y};
        return true;
    }
    if (starts_with(line, "LIGHT_CASCADE_COUNT", v)) { p.light_cascade_count = whole(v); return true; }
    if (starts_with(line, "LIGHT_VOLUMETRIC", v))    { read_float(v, p.light_volumetric); return true; }
    if (starts_with(line, "LIGHT_AREA_SIZE", v)) {
        float x = 2.0f, y = 2.0f;
        std::sscanf(v.c_str(), "%f,%f", &x, &y);
        p.light_area_size = {x, y};
        return true;
    }
    if (starts_with(line, "LIGHT_TWO_SIDED", v))     { p.light_two_sided = (v == "1"); return true; }
    if (starts_with(line, "LIGHT_COOKIE", v))        { p.light_cookie = v; return true; }

    if (starts_with(line, "HAS_COLLIDER", v))         { p.has_collider = (v == "1"); return true; }
    if (starts_with(line, "COLLIDER_SHAPE", v))       { p.collider_shape = whole(v); return true; }
    if (starts_with(line, "COLLIDER_HALF_EXTENTS", v)) {
        float x = 0.5f, y = 0.5f, z = 0.5f;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.collider_half_extents = {x, y, z};
        return true;
    }
    if (starts_with(line, "COLLIDER_RADIUS", v))      { read_float(v, p.collider_radius); return true; }
    if (starts_with(line, "COLLIDER_HEIGHT", v))      { read_float(v, p.collider_height); return true; }
    if (starts_with(line, "COLLIDER_PLANE_NORMAL", v)) {
        float x = 0, y = 1, z = 0;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.collider_plane_normal = {x, y, z};
        return true;
    }
    if (starts_with(line, "COLLIDER_OFFSET", v)) {
        float x = 0, y = 0, z = 0;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.collider_offset = {x, y, z};
        return true;
    }
    if (starts_with(line, "COLLIDER_DYNAMIC", v)) { p.collider_dynamic = (v == "1"); return true; }
    if (starts_with(line, "COLLIDER_MASS", v))    { read_float(v, p.collider_mass); return true; }
    if (starts_with(line, "COLLIDER_FRICTION", v)) { read_float(v, p.collider_friction); return true; }
    if (starts_with(line, "COLLIDER_BOUNCE", v))  { read_float(v, p.collider_bounce); return true; }
    if (starts_with(line, "COLLIDER_TRIGGER", v)) { p.collider_trigger = (v == "1"); return true; }
    if (starts_with(line, "COLLIDER_LAYER", v))   { p.collider_layer = whole(v); return true; }
    if (starts_with(line, "COLLIDER_MASK", v))    {
        p.collider_mask = bits(v);
        return true;
    }

    if (starts_with(line, "HAS_CAMERA", v))         { p.has_camera = (v == "1"); return true; }
    if (starts_with(line, "CAMERA_PROJECTION", v))  { p.camera_projection = whole(v); return true; }
    if (starts_with(line, "CAMERA_FOV", v))         { read_float(v, p.camera_fov); return true; }
    if (starts_with(line, "CAMERA_NEAR", v))        { read_float(v, p.camera_near); return true; }
    if (starts_with(line, "CAMERA_FAR", v))         { read_float(v, p.camera_far); return true; }
    if (starts_with(line, "CAMERA_ORTHO_SIZE", v))  { read_float(v, p.camera_ortho_size); return true; }
    if (starts_with(line, "CAMERA_CLEAR_COLOR", v)) {
        float r = 0.1f, g = 0.1f, b = 0.1f, a = 1.0f;
        std::sscanf(v.c_str(), "%f,%f,%f,%f", &r, &g, &b, &a);
        p.camera_clear_color = {r, g, b, a};
        return true;
    }

    if (starts_with(line, "HAS_AUDIO_SRC", v))           { p.has_audio_src = (v == "1"); return true; }
    if (starts_with(line, "AUDIO_SRC_CLIP", v))          { p.audio_src_clip = v; return true; }
    if (starts_with(line, "AUDIO_SRC_VOLUME", v))        { read_float(v, p.audio_src_volume); return true; }
    if (starts_with(line, "AUDIO_SRC_PITCH", v))         { read_float(v, p.audio_src_pitch); return true; }
    if (starts_with(line, "AUDIO_SRC_RADIUS", v))        { read_float(v, p.audio_src_radius); return true; }
    if (starts_with(line, "AUDIO_SRC_LOOP", v))          { p.audio_src_loop = (v == "1"); return true; }
    if (starts_with(line, "AUDIO_SRC_SPATIAL", v))       { p.audio_src_spatial = (v == "1"); return true; }
    if (starts_with(line, "AUDIO_SRC_PLAY_ON_START", v)) { p.audio_src_play_on_start = (v == "1"); return true; }
    if (starts_with(line, "AUDIO_SRC_BUS", v))           { p.audio_src_bus = v; return true; }
    if (starts_with(line, "HAS_AUDIO_LISTENER", v))      { p.has_audio_listener = (v == "1"); return true; }
    if (starts_with(line, "AUDIO_LISTENER_GAIN", v))     { read_float(v, p.audio_listener_gain); return true; }
    if (starts_with(line, "AUDIO_LISTENER_ACTIVE", v))   { p.audio_listener_active = (v == "1"); return true; }

    if (starts_with(line, "TERRAIN_RES", v))          { p.has_terrain = true; p.terrain_res = whole(v); return true; }
    if (starts_with(line, "TERRAIN_SIZE", v))         { read_float(v, p.terrain_size); return true; }
    if (starts_with(line, "TERRAIN_HEIGHT_SCALE", v)) { read_float(v, p.terrain_height_scale); return true; }
    if (starts_with(line, "TERRAIN_HEIGHTS", v))      { p.terrain_heights_file = v; return true; }
    for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
        const std::string lk = "TERRAIN_LAYER"    + std::to_string(i);
        const std::string mk = "TERRAIN_LAYERMAT" + std::to_string(i);
        const std::string tk = "TERRAIN_TILING"   + std::to_string(i);
        // LAYERMAT is tested BEFORE LAYER. starts_with is a prefix test and
        // "TERRAIN_LAYER" is a prefix of "TERRAIN_LAYERMAT", so the shorter key
        // would otherwise swallow the longer one and store "MAT0=path" as an
        // albedo texture path — a scene that loads without error and renders
        // the wrong thing.
        // Ordered specific-before-general as a matter of habit, NOT because a
        // collision is possible here: starts_with requires '=' immediately
        // after the key, and the index digit already differs from the letter
        // ("TERRAIN_LAYER0" vs "TERRAIN_LAYERMETAL0" diverge at position 13).
        // Checked by deliberately reversing the order -- sceneio_check still
        // passed -- so this ordering is defensive, not load-bearing. Said
        // plainly because the comment above LAYERMAT reads as though the
        // collision were real, and repeating a claim is how it becomes folklore.
        const std::string ek = "TERRAIN_LAYERMETAL"  + std::to_string(i);
        const std::string rk = "TERRAIN_LAYERROUGH"  + std::to_string(i);
        const std::string nk = "TERRAIN_LAYERNSCALE" + std::to_string(i);
        const std::string uk = "TERRAIN_RULE" + std::to_string(i);
        if (starts_with(line, uk.c_str(), v)) {
            schizo::scene::TerrainLayerRule& lr = p.terrain_rule[i];
            std::istringstream rs(v);
            lr.enabled = static_cast<bool>(rs >> lr.min_height >> lr.max_height >> lr.height_blend >> lr.min_slope >>
                                           lr.max_slope >> lr.slope_blend >> lr.noise >> lr.noise_scale >> lr.weight);
            return true;
        }
        if (starts_with(line, mk.c_str(), v)) { p.terrain_layer_mat[i] = v; return true; }
        if (starts_with(line, ek.c_str(), v)) { read_float(v, p.terrain_layer_metal[i]); return true; }
        if (starts_with(line, rk.c_str(), v)) { read_float(v, p.terrain_layer_rough[i]); return true; }
        if (starts_with(line, nk.c_str(), v)) { read_float(v, p.terrain_layer_nscale[i]); return true; }
        if (starts_with(line, lk.c_str(), v)) { p.terrain_layer[i]  = v; return true; }
        if (starts_with(line, tk.c_str(), v)) { read_float(v, p.terrain_tiling[i]); return true; }
    }
    if (starts_with(line, "TERRAIN_TRIPLANAR", v))     { p.terrain_triplanar = (v == "1"); return true; }
    if (starts_with(line, "TERRAIN_TRISHARP", v))      { read_float(v, p.terrain_tri_sharp); return true; }
    if (starts_with(line, "TERRAIN_VARIATION", v))     { read_float(v, p.terrain_variation); return true; }
    if (starts_with(line, "TERRAIN_SPLAT2", v))       { p.terrain_splat2_file = v; return true; }
    if (starts_with(line, "TERRAIN_STAMP", v)) {
        schizo::scene::TerrainStamp st;
        if (!schizo::scene::stamp_from_line(v, st)) return false;
        p.terrain_stamps.push_back(std::move(st));
        return true;
    }
    if (starts_with(line, "TERRAIN_SPLINE", v)) {
        schizo::scene::TerrainSpline sp;
        if (!schizo::scene::spline_from_line(v, sp)) return false;
        p.terrain_splines.push_back(std::move(sp));
        return true;
    }
    if (starts_with(line, "TERRAIN_STACK", v))        { p.terrain_stack_file = v; return true; }
    if (starts_with(line, "TERRAIN_SPLAT", v))        { p.terrain_splat_file = v; return true; }
    if (starts_with(line, "TERRAIN_HOLES", v))        { p.terrain_holes_file = v; return true; }
    if (starts_with(line, "TERRAIN_FLOW", v))         { p.terrain_flow_file = v; return true; }
    if (starts_with(line, "BIOME_MOISTURE", v)) {
        std::istringstream ms(v);
        auto& m = p.biome_moisture;
        ms >> m.reach >> m.noise >> m.noise_scale >> m.seed;
        p.has_biomes = true;
        return true;
    }
    if (starts_with(line, "BIOME", v)) {
        schizo::scene::Biome b;
        const size_t bar = v.find('|');
        std::istringstream ns(v.substr(0, bar));
        int atm = 0;
        size_t nf = 0;
        ns >> b.color.r >> b.color.g >> b.color.b >> b.min_height >> b.max_height >> b.height_blend >> b.min_moisture >> b.max_moisture >>
            b.moisture_blend >> b.weight >> b.ground_layer >> atm >> b.ambient_scale >> b.fog_scale >> b.fog_color.r >> b.fog_color.g >>
            b.fog_color.b >> nf;
        if (!ns || nf > 64) return false;
        b.foliage.resize(nf);
        for (float& f : b.foliage) ns >> f;
        if (!ns) return false;
        b.atmosphere = atm != 0;
        std::vector<std::string> str;
        for (size_t at = bar; at != std::string::npos;) {
            const size_t next = v.find('|', at + 1);
            str.push_back(v.substr(at + 1, next == std::string::npos ? std::string::npos : next - at - 1));
            at = next;
        }
        if (!str.empty()) b.name = str[0];
        p.biomes.push_back(std::move(b));
        p.biome_paints.push_back(str.size() > 1 ? str[1] : std::string());
        p.has_biomes = true;
        return true;
    }
    if (starts_with(line, "FOLIAGE_LAYER", v)) {
        schizo::scene::FoliageLayer l;
        schizo::scene::TerrainLayerRule& r = l.rule;
        const size_t bar = v.find('|');
        std::istringstream ns(v.substr(0, bar));
        int kind = 0, align = 0, en = 0, shadow = 1;
        ns >> kind >> l.density >> l.min_scale >> l.max_scale >> l.size >> align >> l.sink >> en >> r.min_height >>
            r.max_height >> r.height_blend >> r.min_slope >> r.max_slope >> r.slope_blend >> r.noise >> r.noise_scale >>
            r.weight >> l.on_texture_layer >> l.min_texture_weight >> l.draw_distance >> l.seed >> shadow >> l.color_a.r >>
            l.color_a.g >> l.color_a.b >> l.color_b.r >> l.color_b.g >> l.color_b.b;
        if (!ns) return false;   // a line this version cannot read: skip it rather than grow a wrong forest
        int solid = -1;
        if (ns >> solid) l.solid = std::clamp(solid, -1, 1);   // written since 0.8.44; before: by kind
        {   // 0.9.18: growth pattern and shape (absent: the even, upright spread)
            float clump = 0.0f, clump_size = 40.0f, clump_scale = 0.5f, lean = 0.0f, width = 1.0f, width_jitter = 0.0f;
            uint32_t clump_seed = 0;
            if (ns >> clump >> clump_size >> clump_seed >> clump_scale >> lean >> width >> width_jitter) {
                l.clump = std::clamp(clump, -1.0f, 1.0f);
                l.clump_size = std::max(1.0f, clump_size);
                l.clump_seed = clump_seed;
                l.clump_scale = std::clamp(clump_scale, 0.0f, 1.0f);
                l.lean = std::clamp(lean, 0.0f, 60.0f);
                l.width = std::clamp(width, 0.2f, 5.0f);
                l.width_jitter = std::clamp(width_jitter, 0.0f, 0.9f);
                float spread = 1.0f, droop = 0.0f, crown = 1.0f;   // 0.9.19: the crown's shape
                if (ns >> spread >> droop >> crown) {
                    l.branch_spread = std::clamp(spread, 0.2f, 2.0f);
                    l.branch_droop = std::clamp(droop, 0.0f, 1.0f);
                    l.crown_start = std::clamp(crown, 0.3f, 2.5f);
                    float leafiness = 1.0f;
                    if (ns >> leafiness) l.leafiness = std::clamp(leafiness, 0.5f, 2.0f);
                }
            }
        }
        l.kind = static_cast<schizo::scene::FoliageKind>(std::clamp(kind, 0, schizo::scene::kFoliageKindCount - 1));
        l.align_to_slope = align != 0;
        r.enabled = en != 0;
        l.casts_shadow = shadow != 0;
        std::vector<std::string> str;
        for (size_t at = bar; at != std::string::npos;) {
            const size_t next = v.find('|', at + 1);
            str.push_back(v.substr(at + 1, next == std::string::npos ? std::string::npos : next - at - 1));
            at = next;
        }
        if (str.size() > 0) l.name = str[0];
        if (str.size() > 1) l.model_path = str[1];
        if (str.size() > 3) l.material_path = str[3];
        if (str.size() > 4) l.bark_material_path = str[4];   // 0.9.20
        p.foliage.push_back(std::move(l));
        p.foliage_masks.push_back(str.size() > 2 ? str[2] : std::string());
        return true;
    }
    if (starts_with(line, "TERRAIN_WATER_DEEP", v))    { std::sscanf(v.c_str(), "%f,%f,%f", &p.terrain_water_deep.r, &p.terrain_water_deep.g, &p.terrain_water_deep.b); return true; }
    if (starts_with(line, "TERRAIN_WATER_SHALLOW", v)) { std::sscanf(v.c_str(), "%f,%f,%f", &p.terrain_water_shallow.r, &p.terrain_water_shallow.g, &p.terrain_water_shallow.b); return true; }
    if (starts_with(line, "TERRAIN_WATER_WAVES", v))   { std::sscanf(v.c_str(), "%f,%f,%f", &p.terrain_water_waves.x, &p.terrain_water_waves.y, &p.terrain_water_waves.z); return true; }
    if (starts_with(line, "TERRAIN_WATER_HORIZON", v)) { p.terrain_water_horizon = v == "1"; return true; }
    if (starts_with(line, "TERRAIN_WATER_LOOK", v))    { std::sscanf(v.c_str(), "%f,%f", &p.terrain_water_look.x, &p.terrain_water_look.y); return true; }
    if (starts_with(line, "TERRAIN_WATER", v)) {
        int phys = 1; float lvl = 0.5f;
        std::sscanf(v.c_str(), "%d,%f", &phys, &lvl);
        p.terrain_water = true; p.terrain_water_physical = phys != 0; p.terrain_water_level = lvl;
        return true;
    }

    if (starts_with(line, "COMPONENT", v) && v.find('\t') != std::string::npos) { p.components.push_back(v); return true; }

    if (starts_with(line, "SCRIPT_PARAM", v)) {   // name=value (before SCRIPT_PATH so the prefix wins)
        auto eq = v.find('=');
        if (eq != std::string::npos) p.script_params.emplace_back(v.substr(0, eq), v.substr(eq + 1));
        return true;
    }
    if (starts_with(line, "SCRIPT_PATH", v))          { p.has_script = true; p.script_path = v; return true; }
    if (starts_with(line, "SCRIPT_ENABLED", v))       { p.script_enabled = (v == "1"); return true; }

    if (starts_with(line, "WATER_PHYSICAL", v)) { p.water_physical = (v == "1"); return true; }
    if (starts_with(line, "WATER_SIZE", v))    { p.has_water = true; std::sscanf(v.c_str(), "%f,%f", &p.water_size.x, &p.water_size.y); return true; }
    if (starts_with(line, "WATER_DEEP", v))    { std::sscanf(v.c_str(), "%f,%f,%f", &p.water_deep.r, &p.water_deep.g, &p.water_deep.b); return true; }
    if (starts_with(line, "WATER_SHALLOW", v)) { std::sscanf(v.c_str(), "%f,%f,%f", &p.water_shallow.r, &p.water_shallow.g, &p.water_shallow.b); return true; }
    if (starts_with(line, "WATER_WAVES", v))   { std::sscanf(v.c_str(), "%f,%f,%f", &p.water_waves.x, &p.water_waves.y, &p.water_waves.z); return true; }
    if (starts_with(line, "WATER_PRIORITY", v)) { p.water_priority = std::atoi(v.c_str()); return true; }
    if (starts_with(line, "WATER_BED", v)) { p.water_bed = std::atoi(v.c_str()); return true; }
    if (starts_with(line, "WATER_SEED", v)) {
        p.has_water_seed = std::sscanf(v.c_str(), "%f,%f", &p.water_seed.x, &p.water_seed.y) == 2;
        return true;
    }
    if (starts_with(line, "WATER_LOOK", v))    { std::sscanf(v.c_str(), "%f,%f", &p.water_look.x, &p.water_look.y); return true; }
    if (starts_with(line, "WATER_MASK", v)) {
        p.water_mask.clear();
        int nx = 0, nz = 0, used = 0;
        if (std::sscanf(v.c_str(), "%d,%d,%n", &nx, &nz, &used) >= 2 && nx > 0 && nz > 0 && nx * nz <= 16 * 1024 * 1024) {
            std::istringstream runs(v.substr(static_cast<size_t>(used)));
            const size_t total = static_cast<size_t>(nx) * nz;
            size_t  r = 0;
            uint8_t cur = 0;
            while (runs >> r && p.water_mask.size() < total) {
                p.water_mask.insert(p.water_mask.end(), std::min(r, total - p.water_mask.size()), cur);
                cur ^= 1u;
            }
            if (p.water_mask.size() == total) { p.water_mask_nx = nx; p.water_mask_nz = nz; return true; }
            p.water_mask.clear();
        }
        return false;
    }
    if (starts_with(line, "WATER_PATH", v)) {
        p.water_path.clear();
        size_t at = 0;
        while (at < v.size()) {
            const size_t end = v.find(';', at);
            const std::string pt = v.substr(at, end == std::string::npos ? std::string::npos : end - at);
            glm::vec4 q(0.0f);
            if (std::sscanf(pt.c_str(), "%f,%f,%f,%f", &q.x, &q.y, &q.z, &q.w) == 4) p.water_path.push_back(q);
            if (end == std::string::npos) break;
            at = end + 1;
        }
        return true;
    }

    if (starts_with(line, "FOG_VOLUME", v)) {
        p.has_fog_volume = true;
        std::sscanf(v.c_str(), "%d,%f,%f,%f", &p.fog_shape, &p.fog_size.x, &p.fog_size.y, &p.fog_size.z);
        return true;
    }
    if (starts_with(line, "FOG_VOLUME_LOOK", v)) { std::sscanf(v.c_str(), "%f,%f,%f,%f", &p.fog_look.x, &p.fog_look.y, &p.fog_look.z, &p.fog_look.w); return true; }
    if (starts_with(line, "DRY_VOLUME", v)) {
        p.has_dry_volume = true;
        std::sscanf(v.c_str(), "%d,%f,%f,%f", &p.dry_shape, &p.dry_size.x, &p.dry_size.y, &p.dry_size.z);
        return true;
    }
    if (starts_with(line, "FOG_VOLUME_GLOW", v)) { std::sscanf(v.c_str(), "%f,%f,%f,%f", &p.fog_glow.x, &p.fog_glow.y, &p.fog_glow.z, &p.fog_glow.w); return true; }

    return false;
}

std::shared_ptr<schizo::scene::Entity> construct_entity(const ParsedEntity& p, const DataSource& data) {
    using namespace schizo::scene;

    auto e = std::make_shared<Entity>(p.name);
    e->SetTag(p.tag);
    e->SetActive(p.active);

    if (auto t = e->GetTransform()) {
        t->SetLocalPosition(p.local_pos);
        t->SetLocalRotation(p.local_rot);
        t->SetLocalScale(p.local_scale);
    }

    if (auto mc = e->GetMeshComponent(); !p.mesh_path.empty() && mc) {
        mc->mesh_path       = p.mesh_path;
        mc->use_asset_mesh  = p.mesh_use_asset;
    }

    if (p.has_emitter)
        if (auto* pec = e->GetParticleEmitterComponent()) *pec = p.emitter;
    if (p.has_npc)
        if (auto* nac = e->GetNpcAgentComponent()) *nac = p.npc;

    if (auto smc = e->GetSkinnedMeshComponent(); !p.skinned_path.empty() && smc) {
        smc->gltf_path  = p.skinned_path;
        smc->clip_index = p.skinned_clip;
        smc->playing    = p.skinned_play;
        smc->speed      = p.skinned_speed;
        smc->drive_from_motion = p.skinned_motion;
        if (p.skinned_motion) {
            smc->idle_clip      = static_cast<int>(p.skinned_motion_v.x);
            smc->move_clip      = static_cast<int>(p.skinned_motion_v.y);
            smc->move_threshold = p.skinned_motion_v.z;
        }
        smc->drive_from_gameplay = p.skinned_gameplay;
        smc->run_speed   = p.skinned_run;
        smc->clips       = p.skinned_clips;
        smc->upper_body  = p.skinned_upper;
        smc->graph       = p.skinned_graph;
        smc->attach_bone = p.skinned_attach_bone;
        smc->attach_pos  = p.skinned_attach_pos;
        smc->attach_rot  = p.skinned_attach_rot;
    }

    if (p.has_transform_comp) {
        e->AddComponent<TransformComponent>();
    }

    if (p.has_mesh_renderer) {
        auto mr = e->AddComponent<MeshRendererComponent>(
            static_cast<MeshType>(p.mesh_renderer_type),
            p.mesh_renderer_color);
        if (mr) {
            // Prefer the new MESH_RENDERER_ALPHA_MODE key if present; fall
            // back to the legacy transparent bool so old saves still work.
            if (p.mesh_renderer_has_alpha_mode &&
                p.mesh_renderer_alpha_mode >= 0 &&
                p.mesh_renderer_alpha_mode <= 2) {
                mr->SetAlphaMode(static_cast<AlphaMode>(p.mesh_renderer_alpha_mode));
            } else {
                mr->SetTransparent(p.mesh_renderer_transparent);
            }
            mr->SetAlphaCutoff(p.mesh_renderer_alpha_cutoff);
            mr->SetMetallic(p.mesh_renderer_metallic);
            mr->SetRoughness(p.mesh_renderer_roughness);
            mr->SetOcclusion(p.mesh_renderer_occlusion);
            mr->SetEmissive(p.mesh_renderer_emissive);
            mr->SetEmissiveIntensity(p.mesh_renderer_emissive_intensity);
            mr->SetAlbedoTexturePath(p.mesh_renderer_albedo_tex);
            mr->SetMaterialPath(p.mesh_renderer_material);
            mr->SetOverrideAssetMaterial(p.mesh_renderer_override_asset_mat);
            mr->SetMaterialOverrides(p.mesh_renderer_matovr);
            mr->SetUvScale(p.mesh_renderer_uv_scale);
            mr->SetUvOffset(p.mesh_renderer_uv_offset);
        }
    }

    // Bounds-check the saved light type against the enum range to avoid
    // constructing a LightComponent with garbage that would UB downstream.
    if (p.has_light && p.light_type >= 0 &&
        p.light_type < static_cast<int>(LightType::MAX_TYPES)) {
        auto lc = e->AddComponent<LightComponent>(
            static_cast<LightType>(p.light_type), "Light");
        if (lc) {
            lc->SetEnabled(p.light_enabled);
            // First the temperature: it works a colour out, and the lamp's own one is to stay.
            lc->SetTemperature(p.light_temperature);
            if (p.light_has_color) lc->SetColor(p.light_color);
            lc->SetIntensity(p.light_intensity);
            lc->SetRange(p.light_range);
            lc->SetSpotAngles(p.light_spot_angles.x, p.light_spot_angles.y);
            lc->SetSpotFalloff(p.light_spot_falloff);
            lc->SetCastShadow(p.light_cast_shadow);
            lc->SetShadowQuality(static_cast<ShadowQuality>(p.light_shadow_quality));
            lc->SetShadowBias(p.light_shadow_bias.x, p.light_shadow_bias.y);
            lc->SetShadowFilterRadius(p.light_shadow_filter);
            lc->SetShadowPlanes(p.light_shadow_planes.x, p.light_shadow_planes.y);
            lc->SetCascadeCount(static_cast<uint32_t>(std::max(1, p.light_cascade_count)));
            lc->SetVolumetricIntensity(p.light_volumetric);
            lc->SetAreaSize(p.light_area_size);
            lc->SetTwoSided(p.light_two_sided);
            lc->SetCookiePath(p.light_cookie);
        }
    }

    if (p.has_collider &&
        p.collider_shape >= 0 &&
        p.collider_shape < static_cast<int>(ColliderShape::MAX_SHAPES))
    {
        auto col = e->AddComponent<ColliderComponent>(
            static_cast<ColliderShape>(p.collider_shape));
        if (col) {
            col->SetHalfExtents(p.collider_half_extents);
            col->SetRadius(p.collider_radius);
            col->SetHeight(p.collider_height);
            col->SetPlaneNormal(p.collider_plane_normal);
            col->SetOffset(p.collider_offset);
            col->SetDynamic(p.collider_dynamic);
            col->SetMass(p.collider_mass);
            col->SetFriction(p.collider_friction);
            col->SetBounce(p.collider_bounce);
            col->SetTrigger(p.collider_trigger);
            col->SetLayer(static_cast<uint8_t>(p.collider_layer));
            col->SetMask(p.collider_mask);
        }
    }

    if (p.has_camera) {
        auto cam = e->AddComponent<CameraComponent>();
        if (cam) {
            cam->SetProjection(p.camera_projection == 1
                                   ? CameraProjection::Orthographic
                                   : CameraProjection::Perspective);
            cam->SetFOV(p.camera_fov);
            cam->SetNearPlane(p.camera_near);
            cam->SetFarPlane(p.camera_far);
            cam->SetOrthographicSize(p.camera_ortho_size);
            cam->SetClearColor(p.camera_clear_color);
        }
    }

    if (p.has_audio_src) {
        auto as = e->AddComponent<AudioSourceComponent>();
        if (as) {
            as->SetClipPath(p.audio_src_clip);   // also derives the clip GUID
            as->SetVolume(p.audio_src_volume);
            as->SetPitch(p.audio_src_pitch);
            as->SetRadius(p.audio_src_radius);
            as->SetLooping(p.audio_src_loop);
            as->SetSpatial(p.audio_src_spatial);
            as->SetPlayOnStart(p.audio_src_play_on_start);
            as->SetBus(p.audio_src_bus);
        }
    }

    if (p.has_biomes) {
        auto bc = e->AddComponent<schizo::scene::BiomeComponent>();
        bc->SetMoisture(p.biome_moisture);
        auto& bs = bc->MutableBiomes();
        for (size_t bi = 0; bi < p.biomes.size(); ++bi) {
            schizo::scene::Biome b = p.biomes[bi];
            if (bi < p.biome_paints.size() && !p.biome_paints[bi].empty()) {
                const auto pb = data.open(p.biome_paints[bi]);
                std::vector<uint8_t> px(static_cast<size_t>(schizo::scene::kBiomeRes) * schizo::scene::kBiomeRes);
                if (pb && pb->read(reinterpret_cast<char*>(px.data()), static_cast<std::streamsize>(px.size()))) b.paint = std::move(px);
            }
            bs.push_back(std::move(b));
        }
    }

    if (!p.foliage.empty()) {
        auto fc = e->AddComponent<schizo::scene::FoliageComponent>();
        auto& layers = fc->MutableLayers();
        for (size_t li = 0; li < p.foliage.size(); ++li) {
            schizo::scene::FoliageLayer l = p.foliage[li];
            if (li < p.foliage_masks.size() && !p.foliage_masks[li].empty()) {
                const auto mb = data.open(p.foliage_masks[li]);
                std::vector<uint8_t> m(static_cast<size_t>(schizo::scene::kFoliageMaskRes) * schizo::scene::kFoliageMaskRes);
                if (mb && mb->read(reinterpret_cast<char*>(m.data()), static_cast<std::streamsize>(m.size()))) l.mask = std::move(m);
            }
            layers.push_back(std::move(l));
        }
    }

    if (p.has_audio_listener) {
        auto al = e->AddComponent<AudioListenerComponent>();
        if (al) {
            al->SetMasterGain(p.audio_listener_gain);
            al->SetActive(p.audio_listener_active);
        }
    }

    if (p.has_terrain) {
        auto tc = e->AddComponent<TerrainComponent>(p.terrain_res, p.terrain_size);
        if (tc) {
            tc->SetHeightScale(p.terrain_height_scale);
            if (!p.terrain_heights_file.empty()) {
                if (const auto hb = data.open(p.terrain_heights_file)) {
                    auto& H = tc->MutableHeights();
                    hb->read(reinterpret_cast<char*>(H.data()),
                            static_cast<std::streamsize>(H.size() * sizeof(float)));
                    tc->MarkDirty();
                } else {
                    spdlog::warn("Terrain '{}' is flat: its file {}{} is missing", p.name, data.dir, p.terrain_heights_file);
                }
            }
            // Splat layers + tiling + the painted splatmap.
            tc->SetTriplanar(p.terrain_triplanar);
            tc->SetTriplanarSharpness(p.terrain_tri_sharp);
            tc->SetTilingVariation(p.terrain_variation);
            for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
                tc->SetLayerPath(i, p.terrain_layer[i]);
                tc->SetLayerMaterial(i, p.terrain_layer_mat[i]);
                tc->SetTiling(i, p.terrain_tiling[i]);
                tc->SetLayerMetallic(i,    p.terrain_layer_metal[i]);
                tc->SetLayerRoughness(i,   p.terrain_layer_rough[i]);
                tc->SetLayerNormalScale(i, p.terrain_layer_nscale[i]);
                tc->SetLayerRule(i, p.terrain_rule[i]);
            }
            // Holes (caves).
            if (!p.terrain_holes_file.empty()) {
                if (const auto ob = data.open(p.terrain_holes_file)) {
                    auto& H2 = tc->MutableHoles();
                    ob->read(reinterpret_cast<char*>(H2.data()),
                            static_cast<std::streamsize>(H2.size()));
                    tc->MarkDirty();
                }
            }
            if (!p.terrain_flow_file.empty()) {   // settled water (W4.6)
                const auto fb = data.open(p.terrain_flow_file);
                int32_t res = 0;
                if (fb && fb->read(reinterpret_cast<char*>(&res), sizeof(res)) && res > 0 && res <= 4096) {
                    std::vector<glm::vec2> F(static_cast<size_t>(res) * res);
                    if (fb->read(reinterpret_cast<char*>(F.data()), static_cast<std::streamsize>(F.size() * sizeof(glm::vec2))))
                        tc->SetSettledFlow(res, std::move(F));
                }
            }
            // Integrated water.
            if (p.terrain_water) {
                tc->SetWaterEnabled(true);
                tc->SetWaterPhysical(p.terrain_water_physical);
                tc->SetWaterLevel(p.terrain_water_level);
                tc->SetWaterDeepColor(p.terrain_water_deep);
                tc->SetWaterShallowColor(p.terrain_water_shallow);
                tc->SetWaterWaveHeight(p.terrain_water_waves.x);
                tc->SetWaterWaveSpeed(p.terrain_water_waves.y);
                tc->SetWaterWaveScale(p.terrain_water_waves.z);
                tc->SetWaterClarity(p.terrain_water_look.x);
                tc->SetWaterReflectivity(p.terrain_water_look.y);
                tc->SetWaterToHorizon(p.terrain_water_horizon);
            }
            if (!p.terrain_splat_file.empty()) {
                if (const auto sb = data.open(p.terrain_splat_file)) {
                    int sres = 0;
                    *sb >> sres;
                    sb->get(); // consume the newline after the header
                    if (sres > 0) {
                        tc->ResizeSplat(sres);
                        std::vector<uint8_t> S(static_cast<size_t>(sres) * sres * 4, 0);
                        sb->read(reinterpret_cast<char*>(S.data()), static_cast<std::streamsize>(S.size()));
                        tc->SetSplatRGBA(0, S);
                        if (!p.terrain_splat2_file.empty()) {
                            const auto sb2 = data.open(p.terrain_splat2_file);
                            int r2 = 0;
                            if (sb2 && (*sb2 >> r2) && r2 == sres) {
                                sb2->get();
                                std::vector<uint8_t> S2(S.size(), 0);
                                sb2->read(reinterpret_cast<char*>(S2.data()), static_cast<std::streamsize>(S2.size()));
                                tc->SetSplatRGBA(4, S2);
                            }
                        }
                    }
                }
            }
            // Stamps and splines (0.9.24). The saved heights already hold them;
            // the sidecar gives back the ground beneath so they stay editable.
            if (!p.terrain_stamps.empty() || !p.terrain_splines.empty()) {
                tc->MutableStamps()  = p.terrain_stamps;
                tc->MutableSplines() = p.terrain_splines;
                bool based = false;
                if (!p.terrain_stack_file.empty()) {
                    if (const auto kb = data.open(p.terrain_stack_file)) {
                        const std::string bytes((std::istreambuf_iterator<char>(*kb)), std::istreambuf_iterator<char>());
                        based = schizo::scene::load_stack_sidecar(*tc, bytes);
                    }
                }
                // No sidecar: estimate the ground beneath. Taking the saved
                // heights as both base and "stamps applied twice" makes the next
                // rebuild subtract one application: exact for added shapes;
                // flattened ground stays flat (it is lost, not doubled).
                if (!based) {
                    tc->StackBaseHeights() = tc->Heights();
                    std::vector<float> twice = tc->Heights();
                    schizo::scene::apply_terrain_stack(*tc, twice);
                    tc->StackLastHeights() = std::move(twice);
                    tc->MarkStackDirty();
                }
            }
        }
    }

    if (p.has_script) {
        if (auto sc = e->AddComponent<ScriptComponent>(p.script_path)) {
            sc->SetEnabled(p.script_enabled);
            for (const auto& [k, val] : p.script_params) sc->SetParam(k, val);
        }
    }

    if (p.has_water) {
        if (auto wc = e->AddComponent<WaterComponent>()) {
            wc->SetPhysical(p.water_physical);
            wc->SetSize(p.water_size);
            wc->SetDeepColor(p.water_deep);
            wc->SetShallowColor(p.water_shallow);
            wc->SetWaveHeight(p.water_waves.x);
            wc->SetWaveSpeed(p.water_waves.y);
            wc->SetWaveScale(p.water_waves.z);
            wc->SetClarity(p.water_look.x);
            wc->SetReflectivity(p.water_look.y);
            wc->SetPriority(p.water_priority);
            wc->SetRiverBed(p.water_bed);
            if (p.has_water_seed) wc->SetSeed(p.water_seed);
            if (p.water_path.size() >= 2) wc->SetPath(p.water_path);
            if (p.water_mask_nx > 0) wc->SetMask(p.water_mask_nx, p.water_mask_nz, p.water_mask);
        }
    }

    if (p.has_fog_volume) {
        if (auto fv = e->AddComponent<FogVolumeComponent>()) {
            fv->SetShape(p.fog_shape == 1 ? FogVolumeComponent::Shape::Sphere : FogVolumeComponent::Shape::Box);
            fv->SetSize(p.fog_size);
            fv->SetColor(glm::vec3(p.fog_look));
            fv->SetDensity(p.fog_look.w);
            fv->SetGlow(glm::vec3(p.fog_glow));
            fv->SetEdge(p.fog_glow.w);
        }
    }

    if (p.has_dry_volume) {
        if (auto dv = e->AddComponent<DryVolumeComponent>()) {
            dv->SetShape(p.dry_shape == 1 ? DryVolumeComponent::Shape::Ellipsoid : DryVolumeComponent::Shape::Box);
            dv->SetSize(p.dry_size);
        }
    }

    return e;
}

// ---- a file as a whole ----

// What a scene or a prefab file says, before anything is made of it. A prefab
// has the form of a scene, only a shorter header, so both are read here.
struct ParsedFile {
    int version = 1;                     // files up to 0.9.48 do not say
    const char* problem = nullptr;       // why nothing can be made of it
    std::string scene_name = "Loaded_Scene";
    std::string sky_hdr;
    float sky_intensity = 1.0f;
    bool  sky_fixed_exposure = false;
    schizo::scene::SceneAtmosphere atmosphere;
    std::vector<ParsedEntity> objects;
    std::vector<std::string> unknown;    // lines of the header for a newer version
    std::vector<std::string> sections;   // and whole blocks: [SOMETHING] and what follows
};

bool apply_line_to_header(ParsedFile& f, const std::string& line) {
    std::string v;
    if (starts_with(line, "SCENE_VERSION", v) || starts_with(line, "PREFAB_VERSION", v)) { f.version = std::max(1, whole(v)); return true; }
    if (starts_with(line, "ENTITY_COUNT", v) || starts_with(line, "PREFAB_NAME", v)) return true;
    schizo::scene::SceneAtmosphere& a = f.atmosphere;
    if (starts_with(line, "SCENE_NAME", v))         { f.scene_name = v; return true; }
    if (starts_with(line, "SKY_HDR", v))            { f.sky_hdr = v; return true; }
    if (starts_with(line, "SKY_INTENSITY", v))      { read_float(v, f.sky_intensity); return true; }
    if (starts_with(line, "SKY_FIXED_EXPOSURE", v)) { f.sky_fixed_exposure = std::atoi(v.c_str()) != 0; return true; }
    // The scene's air (0.9.4).
    if (starts_with(line, "FOG", v)) {
        int on = 0;
        std::sscanf(v.c_str(), "%d,%f,%f,%f,%f", &on, &a.density, &a.height_base, &a.height_falloff, &a.range);
        a.fog = on != 0;
        return true;
    }
    if (starts_with(line, "FOG_COLOUR", v))  { std::sscanf(v.c_str(), "%f,%f,%f", &a.colour.r, &a.colour.g, &a.colour.b); return true; }
    if (starts_with(line, "FOG_AMBIENT", v)) { std::sscanf(v.c_str(), "%f,%f,%f", &a.ambient.r, &a.ambient.g, &a.ambient.b); return true; }
    if (starts_with(line, "FOG_LIGHT", v)) {
        std::sscanf(v.c_str(), "%f,%f,%f,%f", &a.sun_scatter, &a.anisotropy, &a.back_scatter, &a.local_lights);
        return true;
    }
    if (starts_with(line, "FOG_WISPS", v)) {
        std::sscanf(v.c_str(), "%f,%f,%f,%f,%f", &a.wisps, &a.wisp_size, &a.wind.x, &a.wind.y, &a.wind.z);
        return true;
    }
    if (starts_with(line, "WIND", v)) { std::sscanf(v.c_str(), "%f,%f,%f", &a.foliage_wind, &a.gusts, &a.tree_stiffness); return true; }
    return false;
}

// Up to 0.9.49 "Save as Prefab" in the Inspector wrote files of another kind, also with
// the ending .prefab: "PREFAB Guard", then only the gameplay components. They stood for
// a new cube that has them (EntityFactory::CreateCube).
ParsedEntity component_prefab(const std::string& name) {
    ParsedEntity cube;
    cube.name = name;
    cube.has_mesh_renderer = true;
    cube.mesh_renderer_color = {0.5f, 0.8f, 1.0f, 1.0f};
    cube.has_collider = true;
    return cube;
}

// The header first, then a block for each object. Read from any stream: a file,
// or text in memory.
ParsedFile parse(std::istream& in) {
    ParsedFile f;
    std::string line;
    bool section = false;    // in a block that is no object
    bool only_components = false;
    while (schizo::scene::read_line(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (is_conflict(line)) { f.problem = kConflict; return f; }
        if (only_components) {
            if (line.find('\t') != std::string::npos) f.objects.back().components.push_back(line);
            continue;
        }
        if (f.objects.empty() && line.compare(0, 7, "PREFAB ") == 0) {
            f.objects.push_back(component_prefab(line.substr(7)));
            only_components = true;
            continue;
        }
        if (line.compare(0, 8, "[ENTITY_") == 0) { f.objects.emplace_back(); section = false; continue; }
        if (line[0] == '[') section = true;
        if (section) { f.sections.push_back(line); continue; }
        if (f.objects.empty()) {
            if (!apply_line_to_header(f, line)) f.unknown.push_back(line);
            if (f.version > SceneSerializer::kSceneFormat) { f.problem = kNewerFormat; return f; }
        } else if (ParsedEntity& p = f.objects.back(); !apply_line_to_entity(p, line)) {
            p.unknown.push_back(line);
        }
    }
    // In an older file these are only the leftovers of things long gone.
    if (f.version < 2) {
        f.unknown.clear();
        f.sections.clear();
        for (ParsedEntity& p : f.objects) p.unknown.clear();
    }
    return f;
}

// The objects of a file, in its order and hanging on each other as it says. `data`
// is where the ground of its terrains lies.
//
// `keep_ids`: they are the file's own objects and have its IDs, where a placed
// prefab is a copy. An object without an ID, or with that of another one, gets
// one made from its place in the file: the same every time the file is read.
std::vector<std::shared_ptr<schizo::scene::Entity>> build(const ParsedFile& f, const DataSource& data, bool keep_ids) {
    std::unordered_map<uint64_t, size_t> by_id;              // the first one with that ID
    std::vector<std::pair<uint64_t, size_t>> again;          // the others: somebody copied a block in the file
    std::vector<std::shared_ptr<schizo::scene::Entity>> made;
    made.reserve(f.objects.size());
    for (size_t i = 0; i < f.objects.size(); ++i) {
        const ParsedEntity& p = f.objects[i];
        made.push_back(construct_entity(p, data));
        const bool first = p.saved_id != 0 && by_id.try_emplace(p.saved_id, i).second;
        if (p.saved_id != 0 && !first) {
            again.emplace_back(p.saved_id, i);
            spdlog::warn("'{}' has the same ID as '{}'. It gets one of its own", p.name, f.objects[by_id[p.saved_id]].name);
        }
        if (keep_ids) made[i]->SetPermanentId(first ? p.saved_id : schizo::scene::permanent_id_from(p.saved_id, i));
        if (!p.unknown.empty()) made[i]->KeepText().lines = p.unknown;
    }
    // A parent may come later in the file than its child, so the links are last.
    for (size_t i = 0; i < made.size(); ++i) {
        const ParsedEntity& p = f.objects[i];
        if (p.parent_id == 0) continue;
        const auto parent = by_id.find(p.parent_id);
        if (parent == by_id.end()) {
            spdlog::warn("Entity '{}' refers to unknown parent_id {} -- left without a parent", p.name, permanent_id_text(p.parent_id));
            continue;
        }
        size_t at = parent->second;
        for (const auto& [id, copy] : again)                 // a parent and its child, copied together
            if (id == p.parent_id && copy < i) at = copy;
        made[i]->SetParent(made[at]);
    }
    // Up to 0.9.48, switching an object off switched off all that hangs below it as
    // well, and switching it on all of it on. So in such a file, what is below one
    // that is off is off because of that one.
    if (f.version < 2)
        for (const auto& e : made)
            if (e->GetParent() && !e->GetParent()->IsActiveInHierarchy()) e->SetActive(true);
    return made;
}

// The gameplay components in the blocks, for the objects that were made of them, once
// or several times, and are in the scene by now. Without a bridge they stay with the
// objects as text, and it takes them when it loads the scene's gameplay file.
void give_components(const ParsedFile& f, const std::vector<SceneSerializer::Objects>& made, ObjectGameplay* gameplay, bool copies) {
    std::vector<ObjectGameplay::Components> all;
    for (const auto& objects : made)
        for (size_t i = 0; i < objects.size(); ++i)
            if (!f.objects[i].components.empty()) all.push_back({objects[i], f.objects[i].components});
    if (all.empty()) return;
    if (gameplay) gameplay->give(all, copies);
    else for (auto& c : all) c.object->KeepText().components = std::move(c.lines);
}

} // namespace

std::shared_ptr<schizo::scene::Scene> SceneSerializer::LoadScene(const std::string& filepath, std::string* why) {
    const auto no = [&](const char* reason) {
        spdlog::error("Scene {} not opened: {}", filepath, reason);
        if (why) *why = reason;
        return nullptr;
    };
    std::ifstream file(schizo::scene::disk_path(filepath));
    if (!file.is_open()) return no("the file cannot be read");

    try {
        ParsedFile f = parse(file);
        file.close();
        if (f.problem) return no(f.problem);

        auto scene = std::make_shared<schizo::scene::Scene>(f.scene_name);
        scene->SetSkyHdr(f.sky_hdr);
        scene->SetSkyIntensity(f.sky_intensity);
        scene->SetSkyFixedExposure(f.sky_fixed_exposure);
        scene->SetAtmosphere(f.atmosphere);
        scene->GetKeptText().lines = std::move(f.unknown);
        scene->GetKeptText().sections = std::move(f.sections);
        const auto objects = build(f, {dir_of(schizo::scene::to_utf8(filepath))}, /*keep_ids=*/true);
        for (const auto& e : objects) scene->AddEntity(e);
        give_components(f, {objects}, nullptr, /*copies=*/false);

        scene->Initialize();
        spdlog::info("Scene loaded successfully from: {} ({} entities)", filepath, f.objects.size());
        return scene;
    } catch (const std::exception& e) {
        return no(e.what());
    }
}

// The objects of a prefab file, added to `scene`. `itself`: to be edited and saved
// back, not a copy of it.
static std::shared_ptr<schizo::scene::Entity> read_prefab(
    const std::string& filepath, const std::shared_ptr<schizo::scene::Scene>& scene, ObjectGameplay* gameplay,
    std::vector<std::shared_ptr<schizo::scene::Entity>>* instance, bool itself, std::string* why) {
    const auto no = [&](const char* reason) {
        spdlog::error("Prefab {} not opened: {}", filepath, reason);
        if (why) *why = reason;
        return nullptr;
    };
    if (!scene) return no("there is no scene to put it into");
    std::ifstream file(schizo::scene::disk_path(filepath));
    if (!file.is_open()) return no("the file cannot be read");

    try {
        // A scene dropped in here is placed like a prefab: its objects as a group
        // of roots, of which the first is returned.
        ParsedFile f = parse(file);
        file.close();
        if (f.problem) return no(f.problem);
        if (f.objects.empty()) return no("there is no object in it");

        // In a copy, the file's IDs only link its objects to each other: each of them
        // gets its own when the scene is saved, so a prefab can be placed twice.
        const auto entities = build(f, {dir_of(schizo::scene::to_utf8(filepath))}, /*keep_ids=*/itself);

        // The first without a parent in the file is the prefab's root: the writer
        // puts parents before their children.
        const auto is_root = [](const auto& e) { return !e->GetParent(); };
        const auto first = std::find_if(entities.begin(), entities.end(), is_root);
        const auto root = first != entities.end() ? *first : entities.front();
        if (instance) {
            // Runtime ownership and placement require one rooted subtree in file order.
            if (root != entities.front() || std::any_of(entities.begin() + 1, entities.end(), is_root))
                return no("it has several objects on top, and only one can be placed as a whole");
            *instance = entities;
        }
        if (itself && !f.unknown.empty()) root->KeepText().header = std::move(f.unknown);
        for (const auto& e : entities) scene->AddEntity(e);
        give_components(f, {entities}, gameplay, /*copies=*/!itself);
        spdlog::info("Prefab '{}' {} ({} entities)", filepath, itself ? "opened" : "instantiated", entities.size());
        return root;
    } catch (const std::exception& e) {
        return no(e.what());
    }
}

std::shared_ptr<schizo::scene::Entity> SceneSerializer::LoadPrefab(
    const std::string& filepath, const std::shared_ptr<schizo::scene::Scene>& scene, ObjectGameplay* gameplay,
    std::vector<std::shared_ptr<schizo::scene::Entity>>* instance, std::string* why) {
    return read_prefab(filepath, scene, gameplay, instance, /*itself=*/false, why);
}

std::shared_ptr<schizo::scene::Entity> SceneSerializer::OpenPrefab(
    const std::string& filepath, const std::shared_ptr<schizo::scene::Scene>& scene, ObjectGameplay* gameplay, std::string* why) {
    return read_prefab(filepath, scene, gameplay, nullptr, /*itself=*/true, why);
}

std::vector<SceneSerializer::Objects> SceneSerializer::ReadObjects(
    const ObjectText& text, size_t times, ObjectGameplay* gameplay, const std::function<void(std::vector<Objects>&)>& add) {
    std::vector<Objects> copies;
    if (text.empty() || times == 0) return copies;
    try {
        std::istringstream in(text.text);
        const ParsedFile f = parse(in);
        if (f.problem) {
            spdlog::error("Objects not copied: {}", f.problem);
            return copies;
        }
        const DataSource data{{}, &text.data};
        for (size_t i = 0; i < times; ++i) copies.push_back(build(f, data, /*keep_ids=*/false));
        add(copies);
        give_components(f, copies, gameplay, /*copies=*/true);
    } catch (const std::exception& e) {
        spdlog::error("Objects not copied: {}", e.what());
        copies.clear();
    }
    return copies;
}

} // namespace schizo::editor
