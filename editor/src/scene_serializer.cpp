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
#include <spdlog/spdlog.h>
#include <algorithm>
#include <unordered_set>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <glm/glm.hpp>
#include <cstdint>
#include <cctype>

namespace schizo::editor {

using gws::assets::read_float;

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
struct DataFiles {
    schizo::scene::SaveFiles& files;
    std::string dir;       // the scene's folder, with its slash
    std::string prefix;    // "north.scene."
    int grounds = 0;       // terrains written so far: the number in the name

    DataFiles(schizo::scene::SaveFiles& save, const std::string& scene_path)
        : files(save), dir(dir_of(scene_path)), prefix(scene_path.substr(dir.size()) + ".") {
        // '|' separates the fields of the lines these names are written into.
        for (char& c : prefix)
            if (c == '|' || std::iscntrl(static_cast<unsigned char>(c))) c = '_';
    }
    void write(const std::string& name, std::initializer_list<schizo::scene::SaveFiles::Bytes> parts) {
        files.write(dir + name, parts);
    }
};

}  // namespace

// Line-based key=value format. Each entity is its own [ENTITY_n] block.
// Keys added in this revision (saved-but-not-required-on-load — older files
// missing them just inherit defaults):
//   PARENT_ID, MESH_PATH, MESH_USE_ASSET,
//   HAS_MESH_RENDERER, MESH_RENDERER_TYPE, MESH_RENDERER_COLOR,
//   HAS_TRANSFORM_COMP
// LIGHT_* keys are now both written AND applied via setters on load.

// ============================================================================
// Save
// ============================================================================

// Write one entity as an [ENTITY_n] block. Extracted from SaveScene so that
// PREFABS use the identical writer -- a prefab is a scene file holding one
// subtree, and two writers would drift the moment a component gained a field.
//
// `subtree_ids`, when given, is the set of ids being written. PARENT_ID is
// emitted only for a parent INSIDE that set, which is what detaches a prefab's
// root from whatever it was parented to in the scene it came from. Passing
// nullptr writes the parent unconditionally, which is the scene-save case.
void write_entity_block(std::ofstream& file,
                       const std::shared_ptr<schizo::scene::Entity>& entity,
                       size_t i,
                       DataFiles& data,
                       const std::unordered_set<uint32_t>* subtree_ids) {
    file << "[ENTITY_" << i << "]\n";
    file << "NAME=" << entity->GetName() << "\n";
    file << "ID=" << entity->GetId() << "\n";
    file << "ACTIVE=" << (entity->IsActive() ? "1" : "0") << "\n";
    file << "TAG=" << entity->GetTag() << "\n";

    if (auto parent = entity->GetParent()) {
        if (!subtree_ids || subtree_ids->count(parent->GetId()))
            file << "PARENT_ID=" << parent->GetId() << "\n";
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
    // Written only when enabled, so a scene that uses neither
    // round-trips byte-identical and existing files do not churn.
    if (auto* pec = entity->GetParticleEmitterComponent(); pec && pec->enabled) {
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
    if (auto* nac = entity->GetNpcAgentComponent(); nac && nac->enabled) {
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
        // actually overridden, so scenes that use none do not churn.
        if (mr->GetMaterialOverrides() != 0u) {
            file << "MESH_RENDERER_MATOVR=" << mr->GetMaterialOverrides() << "\n";
            file << "MESH_RENDERER_MATOVR_UVS=" << mr->GetUvScale().x  << ","
                 << mr->GetUvScale().y  << "\n";
            file << "MESH_RENDERER_MATOVR_UVO=" << mr->GetUvOffset().x << ","
                 << mr->GetUvOffset().y << "\n";
        }
    }

    // LightComponent — full property emission (previous version emitted
    // these keys but the load path ignored them).
    if (auto light_comp = entity->GetComponent<schizo::scene::LightComponent>()) {
        file << "LIGHT_TYPE="        << static_cast<int>(light_comp->GetType()) << "\n";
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

    // ColliderComponent — authoring data for Phase 2 physics. Only
    // fields relevant to the chosen shape are written; the loader
    // ignores irrelevant ones for that shape.
    if (auto col = entity->GetComponent<schizo::scene::ColliderComponent>()) {
        file << "HAS_COLLIDER=1\n";
        file << "COLLIDER_SHAPE=" << static_cast<int>(col->GetShape()) << "\n";
        auto off = col->GetOffset();
        file << "COLLIDER_OFFSET=" << off.x << "," << off.y << "," << off.z << "\n";
        file << "COLLIDER_DYNAMIC=" << (col->IsDynamic() ? "1" : "0") << "\n";
        file << "COLLIDER_MASS=" << col->GetMass() << "\n";
        file << "COLLIDER_TRIGGER=" << (col->IsTrigger() ? "1" : "0") << "\n";
        file << "COLLIDER_LAYER=" << static_cast<int>(col->GetLayer()) << "\n";
        file << "COLLIDER_MASK=" << col->GetMask() << "\n";

        switch (col->GetShape()) {
            case schizo::scene::ColliderShape::Box: {
                auto he = col->GetHalfExtents();
                file << "COLLIDER_HALF_EXTENTS=" << he.x << "," << he.y << "," << he.z << "\n";
                break;
            }
            case schizo::scene::ColliderShape::Sphere:
                file << "COLLIDER_RADIUS=" << col->GetRadius() << "\n";
                break;
            case schizo::scene::ColliderShape::Capsule:
                file << "COLLIDER_RADIUS=" << col->GetRadius() << "\n";
                file << "COLLIDER_HEIGHT=" << col->GetHeight() << "\n";
                break;
            case schizo::scene::ColliderShape::Plane: {
                auto n = col->GetPlaneNormal();
                file << "COLLIDER_PLANE_NORMAL=" << n.x << "," << n.y << "," << n.z << "\n";
                break;
            }
            default: break;
        }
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

    file << "\n";
}

bool SceneSerializer::SaveScene(const std::string& filepath,
                                const std::shared_ptr<schizo::scene::Scene>& scene) {
    if (!scene) {
        spdlog::error("Cannot save null scene");
        return false;
    }
    schizo::scene::SaveFiles files;
    if (!WriteScene(files, filepath, scene)) return false;
    if (!files.commit()) {
        spdlog::error("Scene not saved to {}: {}", filepath, files.error());
        return false;
    }
    spdlog::info("Scene saved successfully to: {}", filepath);
    return true;
}

bool SceneSerializer::WriteScene(schizo::scene::SaveFiles& files, const std::string& filepath,
                                 const std::shared_ptr<schizo::scene::Scene>& scene) {
    const std::string path = schizo::scene::to_utf8(filepath);
    std::ofstream& file = files.open(path);
    gws::assets::exact_numbers(file);
    DataFiles data(files, path);

    try {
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
        file << "ENTITY_COUNT=" << scene->GetEntityCount() << "\n";
        file << "\n";

        const auto& entities = scene->GetEntities();
        for (size_t i = 0; i < entities.size(); ++i) {
            const auto& entity = entities[i];
            if (!entity) continue;

            write_entity_block(file, entity, i, data, nullptr);
        }
        return true;
    } catch (const std::exception& e) {
        spdlog::error("Exception while saving scene: {}", e.what());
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

bool SceneSerializer::SavePrefab(const std::string& filepath,
                                 const std::shared_ptr<schizo::scene::Entity>& root, std::string* why) {
    if (!root) {
        spdlog::error("Cannot save a null entity as a prefab");
        return false;
    }

    std::vector<std::shared_ptr<schizo::scene::Entity>> subtree;
    collect_subtree(root, subtree);

    // The id set the writer consults. Built BEFORE anything is written, so a
    // child whose parent is outside the subtree cannot smuggle in a dangling
    // PARENT_ID that would land it at the scene root on load with no warning.
    std::unordered_set<uint32_t> ids;
    ids.reserve(subtree.size());
    for (const auto& e : subtree) ids.insert(e->GetId());

    schizo::scene::SaveFiles files;
    const std::string path = schizo::scene::to_utf8(filepath);
    std::ofstream& file = files.open(path);
    gws::assets::exact_numbers(file);
    DataFiles data(files, path);

    try {
        file << "PREFAB_NAME=" << root->GetName() << "\n";
        file << "PREFAB_VERSION=1\n";
        file << "ENTITY_COUNT=" << subtree.size() << "\n";
        file << "\n";
        for (size_t i = 0; i < subtree.size(); ++i)
            write_entity_block(file, subtree[i], i, data, &ids);
        if (!files.commit()) {
            if (why) *why = files.error();
            spdlog::error("Prefab not saved to {}: {}", filepath, files.error());
            return false;
        }
        spdlog::info("Prefab '{}' saved to {} ({} entities)",
                     root->GetName(), filepath, subtree.size());
        return true;
    } catch (const std::exception& e) {
        spdlog::error("Exception while saving prefab: {}", e.what());
        return false;
    }
}

// ============================================================================
// Load
// ============================================================================

namespace {

// Holds everything parsed for one entity until we can construct + wire it.
struct ParsedEntity {
    uint32_t saved_id = 0;
    uint32_t parent_id = 0;       // 0 = no parent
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
    std::string                             npc_target;
    std::string                             npc_ability;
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
    std::string mesh_renderer_albedo_tex;
    std::string mesh_renderer_material;              // .mat asset; wins over the inline fields
    bool mesh_renderer_override_asset_mat = false;
    uint32_t  mesh_renderer_matovr = 0;
    glm::vec2 mesh_renderer_uv_scale{1.0f, 1.0f};
    glm::vec2 mesh_renderer_uv_offset{0.0f, 0.0f};

    bool has_light = false;
    int  light_type = 0;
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

void apply_line_to_entity(ParsedEntity& p, const std::string& line) {
    std::string v;
    if (starts_with(line, "NAME", v)) { p.name = v; return; }
    if (starts_with(line, "ID", v))   { p.saved_id = static_cast<uint32_t>(std::stoul(v)); return; }
    if (starts_with(line, "ACTIVE", v)) { p.active = (v == "1"); return; }
    if (starts_with(line, "TAG", v))    { p.tag = v; return; }
    if (starts_with(line, "PARENT_ID", v)) { p.parent_id = static_cast<uint32_t>(std::stoul(v)); return; }

    if (starts_with(line, "TRANSFORM_POS", v)) {
        float x = 0, y = 0, z = 0;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.local_pos = {x, y, z};
        return;
    }
    if (starts_with(line, "TRANSFORM_ROT", v)) {
        float x = 0, y = 0, z = 0, w = 1;
        std::sscanf(v.c_str(), "%f,%f,%f,%f", &x, &y, &z, &w);
        p.local_rot = glm::quat(w, x, y, z);  // glm::quat ctor is (w, x, y, z)
        return;
    }
    if (starts_with(line, "TRANSFORM_SCALE", v)) {
        float x = 1, y = 1, z = 1;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.local_scale = {x, y, z};
        return;
    }

    // Reflected components first: they own any line starting with their
    // prefix, and fall through when they do not recognise the key, so every
    // legacy parser below still gets its turn and old scenes keep loading.
    if (starts_with(line, "NPCAGENT_TARGET", v)) { p.npc_target = v; p.has_npc = true; return; }
    if (starts_with(line, "NPCAGENT_ABILITY", v)) { p.npc_ability = v; p.has_npc = true; return; }
    if (starts_with(line, "EMITTER_VFX_PATH", v)) { p.emitter.vfx_path = v; p.has_emitter = true; return; }
    if (schizo::scene::apply_reflected_line(
            "EMITTER", line, &p.emitter,
            *gws::reflect::reflect<schizo::scene::ParticleEmitterComponent>())) {
        p.has_emitter = true; return;
    }
    if (schizo::scene::apply_reflected_line(
            "NPCAGENT", line, &p.npc,
            *gws::reflect::reflect<schizo::scene::NpcAgentComponent>())) {
        p.has_npc = true; return;
    }

    if (starts_with(line, "SKINNED_PATH", v))  { p.skinned_path = v; return; }
    if (starts_with(line, "SKINNED_CLIP", v))  { p.skinned_clip = std::atoi(v.c_str()); return; }
    if (starts_with(line, "SKINNED_PLAY", v))  { p.skinned_play = (v == "1"); return; }
    if (starts_with(line, "SKINNED_SPEED", v)) { p.skinned_speed = static_cast<float>(std::atof(v.c_str())); return; }
    if (starts_with(line, "SKINNED_MOTION", v)) {
        p.skinned_motion = true;
        std::sscanf(v.c_str(), "%f,%f,%f", &p.skinned_motion_v.x, &p.skinned_motion_v.y, &p.skinned_motion_v.z);
        return;
    }
    if (starts_with(line, "SKINNED_GAMEPLAY", v)) { p.skinned_gameplay = true; p.skinned_run = static_cast<float>(std::atof(v.c_str())); return; }
    if (starts_with(line, "SKINNED_CLIPS", v))    { p.skinned_clips = v; return; }
    if (starts_with(line, "SKINNED_UPPER", v))    { p.skinned_upper = v; return; }
    if (starts_with(line, "SKINNED_GRAPH", v))    { p.skinned_graph = v; return; }
    if (starts_with(line, "SKINNED_ATTACH", v)) {
        const size_t a = v.find('|'), b = a == std::string::npos ? std::string::npos : v.find('|', a + 1);
        p.skinned_attach_bone = v.substr(0, a);
        if (a != std::string::npos)
            std::sscanf(v.c_str() + a + 1, "%f,%f,%f", &p.skinned_attach_pos.x, &p.skinned_attach_pos.y, &p.skinned_attach_pos.z);
        if (b != std::string::npos)
            std::sscanf(v.c_str() + b + 1, "%f,%f,%f", &p.skinned_attach_rot.x, &p.skinned_attach_rot.y, &p.skinned_attach_rot.z);
        return;
    }
    if (starts_with(line, "MESH_PATH", v))      { p.mesh_path = v; return; }
    if (starts_with(line, "MESH_USE_ASSET", v)) { p.mesh_use_asset = (v == "1"); return; }

    if (starts_with(line, "HAS_TRANSFORM_COMP", v)) { p.has_transform_comp = (v == "1"); return; }

    if (starts_with(line, "HAS_MESH_RENDERER", v))    { p.has_mesh_renderer = (v == "1"); return; }
    if (starts_with(line, "MESH_RENDERER_TYPE", v))   { p.mesh_renderer_type = std::stoi(v); return; }
    if (starts_with(line, "MESH_RENDERER_COLOR", v)) {
        float r = 1, g = 1, b = 1, a = 1;
        std::sscanf(v.c_str(), "%f,%f,%f,%f", &r, &g, &b, &a);
        p.mesh_renderer_color = {r, g, b, a};
        return;
    }
    if (starts_with(line, "MESH_RENDERER_ALPHA_MODE", v))   { p.mesh_renderer_alpha_mode = std::stoi(v); p.mesh_renderer_has_alpha_mode = true; return; }
    if (starts_with(line, "MESH_RENDERER_TRANSPARENT", v))  { p.mesh_renderer_transparent = (v == "1"); return; }
    if (starts_with(line, "MESH_RENDERER_ALPHA_CUTOFF", v)) { read_float(v, p.mesh_renderer_alpha_cutoff); return; }
    if (starts_with(line, "MESH_RENDERER_METALLIC", v))     { read_float(v, p.mesh_renderer_metallic); return; }
    if (starts_with(line, "MESH_RENDERER_ROUGHNESS", v))    { read_float(v, p.mesh_renderer_roughness); return; }
    if (starts_with(line, "MESH_RENDERER_OCCLUSION", v))    { read_float(v, p.mesh_renderer_occlusion); return; }
    if (starts_with(line, "MESH_RENDERER_EMISSIVE", v)) {
        float r = 0, g = 0, b = 0;
        std::sscanf(v.c_str(), "%f,%f,%f", &r, &g, &b);
        p.mesh_renderer_emissive = {r, g, b};
        return;
    }
    if (starts_with(line, "MESH_RENDERER_ALBEDO_TEX", v)) { p.mesh_renderer_albedo_tex = v; return; }
    // Checked before MESH_RENDERER_MATERIAL so the longer key wins the prefix
    // match — starts_with is a prefix test, and "MESH_RENDERER_MATERIAL" is a
    // prefix of "MESH_RENDERER_MATERIAL_OVERRIDE".
    if (starts_with(line, "MESH_RENDERER_MATERIAL_OVERRIDE", v)) { p.mesh_renderer_override_asset_mat = (v == "1"); return; }
    // The two UV keys are tested before the bare MATOVR key they extend.
    if (starts_with(line, "MESH_RENDERER_MATOVR_UVS", v)) { std::sscanf(v.c_str(), "%f,%f", &p.mesh_renderer_uv_scale.x,  &p.mesh_renderer_uv_scale.y);  return; }
    if (starts_with(line, "MESH_RENDERER_MATOVR_UVO", v)) { std::sscanf(v.c_str(), "%f,%f", &p.mesh_renderer_uv_offset.x, &p.mesh_renderer_uv_offset.y); return; }
    if (starts_with(line, "MESH_RENDERER_MATOVR", v))     { p.mesh_renderer_matovr = static_cast<uint32_t>(std::stoul(v)); return; }
    if (starts_with(line, "MESH_RENDERER_MATERIAL", v)) { p.mesh_renderer_material = v; return; }

    if (starts_with(line, "LIGHT_TYPE", v))        { p.has_light = true; p.light_type = std::stoi(v); return; }
    if (starts_with(line, "LIGHT_COLOR", v)) {
        float r = 1, g = 1, b = 1;
        std::sscanf(v.c_str(), "%f,%f,%f", &r, &g, &b);
        p.light_color = {r, g, b};
        p.light_has_color = true;
        return;
    }
    if (starts_with(line, "LIGHT_INTENSITY", v))   { read_float(v, p.light_intensity); return; }
    if (starts_with(line, "LIGHT_TEMPERATURE", v)) { read_float(v, p.light_temperature); return; }
    if (starts_with(line, "LIGHT_RANGE", v))       { read_float(v, p.light_range); return; }
    if (starts_with(line, "LIGHT_SPOT_INNER", v))  { read_float(v, p.light_spot_angles.x); return; }
    if (starts_with(line, "LIGHT_SPOT_OUTER", v))  { read_float(v, p.light_spot_angles.y); return; }
    if (starts_with(line, "LIGHT_SPOT_FALLOFF", v)) { read_float(v, p.light_spot_falloff); return; }
    if (starts_with(line, "LIGHT_CAST_SHADOW", v))  { p.light_cast_shadow = (v == "1"); return; }
    if (starts_with(line, "LIGHT_SHADOW_QUALITY", v)) { p.light_shadow_quality = std::stoi(v); return; }
    if (starts_with(line, "LIGHT_SHADOW_BIAS", v)) {
        float x = 0.005f, y = 0.0f;
        std::sscanf(v.c_str(), "%f,%f", &x, &y);
        p.light_shadow_bias = {x, y};
        return;
    }
    if (starts_with(line, "LIGHT_SHADOW_FILTER", v)) { read_float(v, p.light_shadow_filter); return; }
    if (starts_with(line, "LIGHT_SHADOW_PLANES", v)) {
        float x = 0.1f, y = 100.0f;
        std::sscanf(v.c_str(), "%f,%f", &x, &y);
        p.light_shadow_planes = {x, y};
        return;
    }
    if (starts_with(line, "LIGHT_CASCADE_COUNT", v)) { p.light_cascade_count = std::stoi(v); return; }
    if (starts_with(line, "LIGHT_VOLUMETRIC", v))    { read_float(v, p.light_volumetric); return; }
    if (starts_with(line, "LIGHT_AREA_SIZE", v)) {
        float x = 2.0f, y = 2.0f;
        std::sscanf(v.c_str(), "%f,%f", &x, &y);
        p.light_area_size = {x, y};
        return;
    }
    if (starts_with(line, "LIGHT_TWO_SIDED", v))     { p.light_two_sided = (v == "1"); return; }
    if (starts_with(line, "LIGHT_COOKIE", v))        { p.light_cookie = v; return; }

    if (starts_with(line, "HAS_COLLIDER", v))         { p.has_collider = (v == "1"); return; }
    if (starts_with(line, "COLLIDER_SHAPE", v))       { p.collider_shape = std::stoi(v); return; }
    if (starts_with(line, "COLLIDER_HALF_EXTENTS", v)) {
        float x = 0.5f, y = 0.5f, z = 0.5f;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.collider_half_extents = {x, y, z};
        return;
    }
    if (starts_with(line, "COLLIDER_RADIUS", v))      { read_float(v, p.collider_radius); return; }
    if (starts_with(line, "COLLIDER_HEIGHT", v))      { read_float(v, p.collider_height); return; }
    if (starts_with(line, "COLLIDER_PLANE_NORMAL", v)) {
        float x = 0, y = 1, z = 0;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.collider_plane_normal = {x, y, z};
        return;
    }
    if (starts_with(line, "COLLIDER_OFFSET", v)) {
        float x = 0, y = 0, z = 0;
        std::sscanf(v.c_str(), "%f,%f,%f", &x, &y, &z);
        p.collider_offset = {x, y, z};
        return;
    }
    if (starts_with(line, "COLLIDER_DYNAMIC", v)) { p.collider_dynamic = (v == "1"); return; }
    if (starts_with(line, "COLLIDER_MASS", v))    { read_float(v, p.collider_mass); return; }
    if (starts_with(line, "COLLIDER_TRIGGER", v)) { p.collider_trigger = (v == "1"); return; }
    if (starts_with(line, "COLLIDER_LAYER", v))   { p.collider_layer = std::stoi(v); return; }
    if (starts_with(line, "COLLIDER_MASK", v))    {
        p.collider_mask = static_cast<uint32_t>(std::stoul(v));
        return;
    }

    if (starts_with(line, "HAS_CAMERA", v))         { p.has_camera = (v == "1"); return; }
    if (starts_with(line, "CAMERA_PROJECTION", v))  { p.camera_projection = std::stoi(v); return; }
    if (starts_with(line, "CAMERA_FOV", v))         { read_float(v, p.camera_fov); return; }
    if (starts_with(line, "CAMERA_NEAR", v))        { read_float(v, p.camera_near); return; }
    if (starts_with(line, "CAMERA_FAR", v))         { read_float(v, p.camera_far); return; }
    if (starts_with(line, "CAMERA_ORTHO_SIZE", v))  { read_float(v, p.camera_ortho_size); return; }
    if (starts_with(line, "CAMERA_CLEAR_COLOR", v)) {
        float r = 0.1f, g = 0.1f, b = 0.1f, a = 1.0f;
        std::sscanf(v.c_str(), "%f,%f,%f,%f", &r, &g, &b, &a);
        p.camera_clear_color = {r, g, b, a};
        return;
    }

    if (starts_with(line, "HAS_AUDIO_SRC", v))           { p.has_audio_src = (v == "1"); return; }
    if (starts_with(line, "AUDIO_SRC_CLIP", v))          { p.audio_src_clip = v; return; }
    if (starts_with(line, "AUDIO_SRC_VOLUME", v))        { read_float(v, p.audio_src_volume); return; }
    if (starts_with(line, "AUDIO_SRC_PITCH", v))         { read_float(v, p.audio_src_pitch); return; }
    if (starts_with(line, "AUDIO_SRC_RADIUS", v))        { read_float(v, p.audio_src_radius); return; }
    if (starts_with(line, "AUDIO_SRC_LOOP", v))          { p.audio_src_loop = (v == "1"); return; }
    if (starts_with(line, "AUDIO_SRC_SPATIAL", v))       { p.audio_src_spatial = (v == "1"); return; }
    if (starts_with(line, "AUDIO_SRC_PLAY_ON_START", v)) { p.audio_src_play_on_start = (v == "1"); return; }
    if (starts_with(line, "AUDIO_SRC_BUS", v))           { p.audio_src_bus = v; return; }
    if (starts_with(line, "HAS_AUDIO_LISTENER", v))      { p.has_audio_listener = (v == "1"); return; }
    if (starts_with(line, "AUDIO_LISTENER_GAIN", v))     { read_float(v, p.audio_listener_gain); return; }
    if (starts_with(line, "AUDIO_LISTENER_ACTIVE", v))   { p.audio_listener_active = (v == "1"); return; }

    if (starts_with(line, "TERRAIN_RES", v))          { p.has_terrain = true; p.terrain_res = std::stoi(v); return; }
    if (starts_with(line, "TERRAIN_SIZE", v))         { read_float(v, p.terrain_size); return; }
    if (starts_with(line, "TERRAIN_HEIGHT_SCALE", v)) { read_float(v, p.terrain_height_scale); return; }
    if (starts_with(line, "TERRAIN_HEIGHTS", v))      { p.terrain_heights_file = v; return; }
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
            return;
        }
        if (starts_with(line, mk.c_str(), v)) { p.terrain_layer_mat[i] = v; return; }
        if (starts_with(line, ek.c_str(), v)) { read_float(v, p.terrain_layer_metal[i]); return; }
        if (starts_with(line, rk.c_str(), v)) { read_float(v, p.terrain_layer_rough[i]); return; }
        if (starts_with(line, nk.c_str(), v)) { read_float(v, p.terrain_layer_nscale[i]); return; }
        if (starts_with(line, lk.c_str(), v)) { p.terrain_layer[i]  = v; return; }
        if (starts_with(line, tk.c_str(), v)) { read_float(v, p.terrain_tiling[i]); return; }
    }
    if (starts_with(line, "TERRAIN_TRIPLANAR", v))     { p.terrain_triplanar = (v == "1"); return; }
    if (starts_with(line, "TERRAIN_TRISHARP", v))      { read_float(v, p.terrain_tri_sharp); return; }
    if (starts_with(line, "TERRAIN_VARIATION", v))     { read_float(v, p.terrain_variation); return; }
    if (starts_with(line, "TERRAIN_SPLAT2", v))       { p.terrain_splat2_file = v; return; }
    if (starts_with(line, "TERRAIN_STAMP", v)) {
        schizo::scene::TerrainStamp st;
        if (schizo::scene::stamp_from_line(v, st)) p.terrain_stamps.push_back(std::move(st));
        return;
    }
    if (starts_with(line, "TERRAIN_SPLINE", v)) {
        schizo::scene::TerrainSpline sp;
        if (schizo::scene::spline_from_line(v, sp)) p.terrain_splines.push_back(std::move(sp));
        return;
    }
    if (starts_with(line, "TERRAIN_STACK", v))        { p.terrain_stack_file = v; return; }
    if (starts_with(line, "TERRAIN_SPLAT", v))        { p.terrain_splat_file = v; return; }
    if (starts_with(line, "TERRAIN_HOLES", v))        { p.terrain_holes_file = v; return; }
    if (starts_with(line, "TERRAIN_FLOW", v))         { p.terrain_flow_file = v; return; }
    if (starts_with(line, "BIOME_MOISTURE", v)) {
        std::istringstream ms(v);
        auto& m = p.biome_moisture;
        ms >> m.reach >> m.noise >> m.noise_scale >> m.seed;
        p.has_biomes = true;
        return;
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
        if (!ns || nf > 64) return;
        b.foliage.resize(nf);
        for (float& f : b.foliage) ns >> f;
        if (!ns) return;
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
        return;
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
        if (!ns) return;   // a line this version cannot read: skip it rather than grow a wrong forest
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
        return;
    }
    if (starts_with(line, "TERRAIN_WATER_DEEP", v))    { std::sscanf(v.c_str(), "%f,%f,%f", &p.terrain_water_deep.r, &p.terrain_water_deep.g, &p.terrain_water_deep.b); return; }
    if (starts_with(line, "TERRAIN_WATER_SHALLOW", v)) { std::sscanf(v.c_str(), "%f,%f,%f", &p.terrain_water_shallow.r, &p.terrain_water_shallow.g, &p.terrain_water_shallow.b); return; }
    if (starts_with(line, "TERRAIN_WATER_WAVES", v))   { std::sscanf(v.c_str(), "%f,%f,%f", &p.terrain_water_waves.x, &p.terrain_water_waves.y, &p.terrain_water_waves.z); return; }
    if (starts_with(line, "TERRAIN_WATER_HORIZON", v)) { p.terrain_water_horizon = v == "1"; return; }
    if (starts_with(line, "TERRAIN_WATER_LOOK", v))    { std::sscanf(v.c_str(), "%f,%f", &p.terrain_water_look.x, &p.terrain_water_look.y); return; }
    if (starts_with(line, "TERRAIN_WATER", v)) {
        int phys = 1; float lvl = 0.5f;
        std::sscanf(v.c_str(), "%d,%f", &phys, &lvl);
        p.terrain_water = true; p.terrain_water_physical = phys != 0; p.terrain_water_level = lvl;
        return;
    }

    if (starts_with(line, "SCRIPT_PARAM", v)) {   // name=value (before SCRIPT_PATH so the prefix wins)
        auto eq = v.find('=');
        if (eq != std::string::npos) p.script_params.emplace_back(v.substr(0, eq), v.substr(eq + 1));
        return;
    }
    if (starts_with(line, "SCRIPT_PATH", v))          { p.has_script = true; p.script_path = v; return; }
    if (starts_with(line, "SCRIPT_ENABLED", v))       { p.script_enabled = (v == "1"); return; }

    if (starts_with(line, "WATER_PHYSICAL", v)) { p.water_physical = (v == "1"); return; }
    if (starts_with(line, "WATER_SIZE", v))    { p.has_water = true; std::sscanf(v.c_str(), "%f,%f", &p.water_size.x, &p.water_size.y); return; }
    if (starts_with(line, "WATER_DEEP", v))    { std::sscanf(v.c_str(), "%f,%f,%f", &p.water_deep.r, &p.water_deep.g, &p.water_deep.b); return; }
    if (starts_with(line, "WATER_SHALLOW", v)) { std::sscanf(v.c_str(), "%f,%f,%f", &p.water_shallow.r, &p.water_shallow.g, &p.water_shallow.b); return; }
    if (starts_with(line, "WATER_WAVES", v))   { std::sscanf(v.c_str(), "%f,%f,%f", &p.water_waves.x, &p.water_waves.y, &p.water_waves.z); return; }
    if (starts_with(line, "WATER_PRIORITY", v)) { p.water_priority = std::atoi(v.c_str()); return; }
    if (starts_with(line, "WATER_BED", v)) { p.water_bed = std::atoi(v.c_str()); return; }
    if (starts_with(line, "WATER_SEED", v)) {
        p.has_water_seed = std::sscanf(v.c_str(), "%f,%f", &p.water_seed.x, &p.water_seed.y) == 2;
        return;
    }
    if (starts_with(line, "WATER_LOOK", v))    { std::sscanf(v.c_str(), "%f,%f", &p.water_look.x, &p.water_look.y); return; }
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
            if (p.water_mask.size() == total) { p.water_mask_nx = nx; p.water_mask_nz = nz; }
            else p.water_mask.clear();
        }
        return;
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
        return;
    }

    if (starts_with(line, "FOG_VOLUME", v)) {
        p.has_fog_volume = true;
        std::sscanf(v.c_str(), "%d,%f,%f,%f", &p.fog_shape, &p.fog_size.x, &p.fog_size.y, &p.fog_size.z);
        return;
    }
    if (starts_with(line, "FOG_VOLUME_LOOK", v)) { std::sscanf(v.c_str(), "%f,%f,%f,%f", &p.fog_look.x, &p.fog_look.y, &p.fog_look.z, &p.fog_look.w); return; }
    if (starts_with(line, "DRY_VOLUME", v)) {
        p.has_dry_volume = true;
        std::sscanf(v.c_str(), "%d,%f,%f,%f", &p.dry_shape, &p.dry_size.x, &p.dry_size.y, &p.dry_size.z);
        return;
    }
    if (starts_with(line, "FOG_VOLUME_GLOW", v)) { std::sscanf(v.c_str(), "%f,%f,%f,%f", &p.fog_glow.x, &p.fog_glow.y, &p.fog_glow.z, &p.fog_glow.w); return; }

    // Unknown key — silently ignore for forward compatibility.
}

std::shared_ptr<schizo::scene::Entity> construct_entity(const ParsedEntity& p,
                                                       const std::string& scene_dir) {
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
        if (auto* nac = e->GetNpcAgentComponent()) {
            *nac = p.npc;
            if (!p.npc_target.empty()) nac->target_name = p.npc_target;
            nac->ability = p.npc_ability;
        }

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
                std::ifstream pb(schizo::scene::disk_path(scene_dir + p.biome_paints[bi]), std::ios::binary);
                std::vector<uint8_t> px(static_cast<size_t>(schizo::scene::kBiomeRes) * schizo::scene::kBiomeRes);
                if (pb && pb.read(reinterpret_cast<char*>(px.data()), static_cast<std::streamsize>(px.size()))) b.paint = std::move(px);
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
                std::ifstream mb(schizo::scene::disk_path(scene_dir + p.foliage_masks[li]), std::ios::binary);
                std::vector<uint8_t> m(static_cast<size_t>(schizo::scene::kFoliageMaskRes) * schizo::scene::kFoliageMaskRes);
                if (mb && mb.read(reinterpret_cast<char*>(m.data()), static_cast<std::streamsize>(m.size()))) l.mask = std::move(m);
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
                std::ifstream hb(schizo::scene::disk_path(scene_dir + p.terrain_heights_file), std::ios::binary);
                if (hb) {
                    auto& H = tc->MutableHeights();
                    hb.read(reinterpret_cast<char*>(H.data()),
                            static_cast<std::streamsize>(H.size() * sizeof(float)));
                    tc->MarkDirty();
                } else {
                    spdlog::warn("Terrain '{}' is flat: its file {}{} is missing", p.name, scene_dir, p.terrain_heights_file);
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
                std::ifstream ob(schizo::scene::disk_path(scene_dir + p.terrain_holes_file), std::ios::binary);
                if (ob) {
                    auto& H2 = tc->MutableHoles();
                    ob.read(reinterpret_cast<char*>(H2.data()),
                            static_cast<std::streamsize>(H2.size()));
                    tc->MarkDirty();
                }
            }
            if (!p.terrain_flow_file.empty()) {   // settled water (W4.6)
                std::ifstream fb(schizo::scene::disk_path(scene_dir + p.terrain_flow_file), std::ios::binary);
                int32_t res = 0;
                if (fb && fb.read(reinterpret_cast<char*>(&res), sizeof(res)) && res > 0 && res <= 4096) {
                    std::vector<glm::vec2> F(static_cast<size_t>(res) * res);
                    if (fb.read(reinterpret_cast<char*>(F.data()), static_cast<std::streamsize>(F.size() * sizeof(glm::vec2))))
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
                std::ifstream sb(schizo::scene::disk_path(scene_dir + p.terrain_splat_file), std::ios::binary);
                if (sb) {
                    int sres = 0;
                    sb >> sres;
                    sb.get(); // consume the newline after the header
                    if (sres > 0) {
                        tc->ResizeSplat(sres);
                        std::vector<uint8_t> S(static_cast<size_t>(sres) * sres * 4, 0);
                        sb.read(reinterpret_cast<char*>(S.data()), static_cast<std::streamsize>(S.size()));
                        tc->SetSplatRGBA(0, S);
                        if (!p.terrain_splat2_file.empty()) {
                            std::ifstream sb2(schizo::scene::disk_path(scene_dir + p.terrain_splat2_file), std::ios::binary);
                            int r2 = 0;
                            if (sb2 && (sb2 >> r2) && r2 == sres) {
                                sb2.get();
                                std::vector<uint8_t> S2(S.size(), 0);
                                sb2.read(reinterpret_cast<char*>(S2.data()), static_cast<std::streamsize>(S2.size()));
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
                    std::ifstream kb(schizo::scene::disk_path(scene_dir + p.terrain_stack_file), std::ios::binary);
                    if (kb) {
                        const std::string bytes((std::istreambuf_iterator<char>(kb)), std::istreambuf_iterator<char>());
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

} // namespace

std::shared_ptr<schizo::scene::Scene> SceneSerializer::LoadScene(const std::string& filepath) {
    std::ifstream file(schizo::scene::disk_path(filepath));
    if (!file.is_open()) {
        spdlog::error("Failed to open file for reading: {}", filepath);
        return nullptr;
    }

    try {
        std::string scene_name = "Loaded_Scene";
        std::string sky_hdr;
        float sky_intensity = 1.0f;
        bool  sky_fixed_exposure = false;
        schizo::scene::SceneAtmosphere atmosphere;
        std::string line;

        // Read the scene header (SCENE_NAME + scene-bound environment). Stop at
        // ENTITY_COUNT (the last header key) so we don't consume entity lines.
        while (schizo::scene::read_line(file, line)) {
            std::string v;
            if (starts_with(line, "SCENE_NAME", v))    { scene_name = v; continue; }
            if (starts_with(line, "SKY_HDR", v))        { sky_hdr = v; continue; }
            if (starts_with(line, "SKY_INTENSITY", v))  { read_float(v, sky_intensity); continue; }
            if (starts_with(line, "SKY_FIXED_EXPOSURE", v)) { sky_fixed_exposure = std::atoi(v.c_str()) != 0; continue; }
            // The scene's air (0.9.4).
            if (starts_with(line, "FOG", v)) {
                int on = 0;
                std::sscanf(v.c_str(), "%d,%f,%f,%f,%f", &on, &atmosphere.density, &atmosphere.height_base,
                            &atmosphere.height_falloff, &atmosphere.range);
                atmosphere.fog = on != 0;
                continue;
            }
            if (starts_with(line, "FOG_COLOUR", v)) {
                std::sscanf(v.c_str(), "%f,%f,%f", &atmosphere.colour.r, &atmosphere.colour.g, &atmosphere.colour.b);
                continue;
            }
            if (starts_with(line, "FOG_AMBIENT", v)) {
                std::sscanf(v.c_str(), "%f,%f,%f", &atmosphere.ambient.r, &atmosphere.ambient.g, &atmosphere.ambient.b);
                continue;
            }
            if (starts_with(line, "FOG_LIGHT", v)) {
                std::sscanf(v.c_str(), "%f,%f,%f,%f", &atmosphere.sun_scatter, &atmosphere.anisotropy,
                            &atmosphere.back_scatter, &atmosphere.local_lights);
                continue;
            }
            if (starts_with(line, "FOG_WISPS", v)) {
                std::sscanf(v.c_str(), "%f,%f,%f,%f,%f", &atmosphere.wisps, &atmosphere.wisp_size, &atmosphere.wind.x,
                            &atmosphere.wind.y, &atmosphere.wind.z);
                continue;
            }
            if (starts_with(line, "WIND", v)) {
                std::sscanf(v.c_str(), "%f,%f,%f", &atmosphere.foliage_wind, &atmosphere.gusts, &atmosphere.tree_stiffness);
                continue;
            }
            if (starts_with(line, "ENTITY_COUNT", v))   { break; }
        }

        auto scene = std::make_shared<schizo::scene::Scene>(scene_name);
        scene->SetSkyHdr(sky_hdr);
        scene->SetSkyIntensity(sky_intensity);
        scene->SetSkyFixedExposure(sky_fixed_exposure);
        scene->SetAtmosphere(atmosphere);

        // Pass 1: parse every entity block into a ParsedEntity. We can't wire
        // parent_id yet — parent entity may appear later in the file.
        std::vector<ParsedEntity> parsed;
        ParsedEntity current;
        bool in_entity = false;

        auto finish_current = [&]() {
            if (in_entity) parsed.push_back(current);
            current = ParsedEntity{};
            in_entity = false;
        };

        while (schizo::scene::read_line(file, line)) {
            if (line.empty() || line[0] == '#') continue;
            if (line.compare(0, 8, "[ENTITY_") == 0) {
                finish_current();
                in_entity = true;
                continue;
            }
            if (in_entity) apply_line_to_entity(current, line);
        }
        finish_current();
        file.close();

        // Pass 2a: build entities + register them in the saved-id map.
        std::unordered_map<uint32_t, std::shared_ptr<schizo::scene::Entity>> id_map;
        std::vector<std::shared_ptr<schizo::scene::Entity>> entities;
        entities.reserve(parsed.size());
        const std::string scene_dir = dir_of(schizo::scene::to_utf8(filepath));   // for terrain sidecar files
        for (const auto& p : parsed) {
            auto e = construct_entity(p, scene_dir);
            if (p.saved_id != 0) id_map[p.saved_id] = e;
            entities.push_back(e);
        }

        // Pass 2b: resolve parent references. Done after all entities exist
        // so the saved-id graph can be wired regardless of file order.
        for (size_t i = 0; i < parsed.size(); ++i) {
            uint32_t pid = parsed[i].parent_id;
            if (pid == 0) continue;
            auto it = id_map.find(pid);
            if (it == id_map.end()) {
                spdlog::warn("Entity '{}' refers to unknown parent_id {} — left at scene root",
                             parsed[i].name, pid);
                continue;
            }
            entities[i]->SetParent(it->second);
        }

        // Pass 3: register with the scene. Order doesn't affect hierarchy.
        for (auto& e : entities) scene->AddEntity(e);

        scene->Initialize();
        spdlog::info("Scene loaded successfully from: {} ({} entities)",
                     filepath, entities.size());
        return scene;
    } catch (const std::exception& e) {
        spdlog::error("Exception while loading scene: {}", e.what());
        return nullptr;
    }
}

std::shared_ptr<schizo::scene::Entity> SceneSerializer::LoadPrefab(
    const std::string& filepath,
    const std::shared_ptr<schizo::scene::Scene>& scene,
    std::vector<std::shared_ptr<schizo::scene::Entity>>* instance) {
    if (!scene) {
        spdlog::error("Cannot instantiate a prefab into a null scene");
        return nullptr;
    }
    std::ifstream file(schizo::scene::disk_path(filepath));
    if (!file.is_open()) {
        spdlog::error("Failed to open prefab: {}", filepath);
        return nullptr;
    }

    try {
        std::string line;
        // Skip the header. ENTITY_COUNT is its last key in both formats, so a
        // scene file dropped in here loads as a prefab rather than failing --
        // which is the useful behaviour: it instantiates the whole scene as a
        // group of roots, and the first is returned.
        while (schizo::scene::read_line(file, line)) {
            std::string v;
            if (starts_with(line, "ENTITY_COUNT", v)) break;
        }

        std::vector<ParsedEntity> parsed;
        ParsedEntity current;
        bool in_entity = false;
        auto finish_current = [&]() {
            if (in_entity) parsed.push_back(current);
            current = ParsedEntity{};
            in_entity = false;
        };
        while (schizo::scene::read_line(file, line)) {
            if (line.empty() || line[0] == '#') continue;
            if (line.compare(0, 8, "[ENTITY_") == 0) { finish_current(); in_entity = true; continue; }
            if (in_entity) apply_line_to_entity(current, line);
        }
        finish_current();
        file.close();

        if (parsed.empty()) {
            spdlog::warn("Prefab '{}' contains no entities", filepath);
            return nullptr;
        }

        const std::string prefab_dir = dir_of(schizo::scene::to_utf8(filepath));
        std::unordered_map<uint32_t, std::shared_ptr<schizo::scene::Entity>> id_map;
        std::vector<std::shared_ptr<schizo::scene::Entity>> entities;
        entities.reserve(parsed.size());
        for (const auto& p : parsed) {
            auto e = construct_entity(p, prefab_dir);
            // The saved id keys the parent map ONLY. The entity gets a fresh id
            // of its own, so instantiating one prefab twice does not produce two
            // entities claiming the same id.
            if (p.saved_id != 0) id_map[p.saved_id] = e;
            entities.push_back(e);
        }

        std::shared_ptr<schizo::scene::Entity> root;
        for (size_t i = 0; i < parsed.size(); ++i) {
            const uint32_t pid = parsed[i].parent_id;
            if (pid == 0) {
                // No parent inside the file: a root. The FIRST one is the
                // prefab's root, since the writer emits depth-first.
                if (!root) root = entities[i];
                continue;
            }
            auto it = id_map.find(pid);
            if (it == id_map.end()) {
                spdlog::warn("Prefab entity '{}' refers to unknown parent {} - left at the root",
                             parsed[i].name, pid);
                if (!root) root = entities[i];
                continue;
            }
            entities[i]->SetParent(it->second);
        }

        if (instance) {
            // Runtime ownership and placement require one rooted subtree in file order.
            if (root != entities.front() ||
                std::any_of(entities.begin() + 1, entities.end(), [](const auto& e) { return !e->GetParent(); }))
                return nullptr;
            *instance = entities;
        }
        for (auto& e : entities) scene->AddEntity(e);
        spdlog::info("Prefab '{}' instantiated ({} entities)", filepath, entities.size());
        return root ? root : entities.front();
    } catch (const std::exception& e) {
        spdlog::error("Exception while instantiating prefab: {}", e.what());
        return nullptr;
    }
}

} // namespace schizo::editor
