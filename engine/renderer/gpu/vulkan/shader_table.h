#pragma once

// ============================================================
// Every shader the engine ships, and the GLSL it is built from
// ============================================================
//
// The renderer runs SPIR-V baked into the binary (the *_spirv.h arrays, made from
// the GLSL in tools/). This is the one list that ties each array to its source
// file and the defines it was compiled with:
//
//   tools/regen_spirv.py rewrites the arrays whose source has changed
//   shadersource_check   compiles each source and compares it to its array
//                        (the source a human edits must be what runs)
//   shader hot reload    compiles a source that changed while the editor runs
//                        and swaps the result in for its array
//
// GWS_SHADER_TABLE(X) calls X(file, flags, words, bytes) once a shader: flags
// are glslangValidator's beyond `-V --target-env vulkan1.2` (defines, or a
// target of its own: the cloud shaders were built for Vulkan 1.0). Each
// user expands it in its own file: the arrays are `static`, one copy a file.
// A new *_spirv.h array belongs here, or neither check nor reload knows it.

#include <cstdint>

#include "ao_techniques_spirv.h"
#include "auto_exposure_spirv.h"
#include "caustics_spirv.h"
#include "cloud_spirv.h"
#include "ddgi_spirv.h"
#include "debug_lines_spirv.h"
#include "lens_spirv.h"
#include "motion_spirv.h"
#include "bc6h_encode_spirv.h"
#include "equirect_to_cubemap_spirv.h"
#include "foliage_voxel_spirv.h"
#include "froxel_fog_spirv.h"
#include "gbuffer_scene_gpu_instances_spirv.h"
#include "gbuffer_scene_instanced_spirv.h"
#include "gbuffer_scene_spirv.h"
#include "gbuffer_terrain_spirv.h"
#include "gpu_instances_cull_spirv.h"
#include "hzb_downsample_spirv.h"
#include "ibl_brdf_lut_spirv.h"
#include "ibl_irradiance_spirv.h"
#include "ibl_prefilter_env_spirv.h"
#include "light_cells_spirv.h"
#include "lighting_pass_nort_spirv.h"
#include "lighting_pass_rt_novote_spirv.h"
#include "lighting_pass_spirv.h"
#include "particle_spirv.h"
#include "post_proc_bloom_chain_spirv.h"
#include "post_proc_colorfx_spirv.h"
#include "post_proc_fxaa_spirv.h"
#include "post_proc_tonemap_spirv.h"
#include "shadow_caster_instances_spirv.h"
#include "shadow_caster_spirv.h"
#include "skinning_spirv.h"
#include "ssao_blur_spirv.h"
#include "ssao_rt_spirv.h"
#include "ssao_spirv.h"
#include "sun_rays_seek_spirv.h"
#include "sun_rays_spirv.h"
#include "ssr_spirv.h"
#include "transmission_back_spirv.h"
#include "transparent_composite_spirv.h"
#include "transparent_pass_spirv.h"
#include "upscale_spirv.h"
#include "volumetric_light_spirv.h"
#include "vxao_spirv.h"
#include "water_fft_spirv.h"
#include "water_spirv.h"

#define GWS_SHADER_ROW(X, file, defines, arr) X(file, defines, arr, arr##_size)

#define GWS_SHADER_TABLE(X)                                                                                  \
    GWS_SHADER_ROW(X, "gbuffer_scene.vert", "", kGBufferSceneVertSpv)                                         \
    GWS_SHADER_ROW(X, "gbuffer_scene.frag", "", kGBufferSceneFragSpv)                                         \
    GWS_SHADER_ROW(X, "gbuffer_scene_instanced.vert", "", kGBufferSceneInstancedVertSpv)                      \
    GWS_SHADER_ROW(X, "gbuffer_scene_instanced.vert", "-DGWS_GPU_INSTANCES", kGBufferSceneGpuInstancesVertSpv) \
    GWS_SHADER_ROW(X, "gbuffer_terrain.vert", "", kGBufferTerrainVertSpv)                                     \
    GWS_SHADER_ROW(X, "gbuffer_terrain.frag", "", kGBufferTerrainFragSpv)                                     \
    GWS_SHADER_ROW(X, "gpu_instances_cull.comp", "", kGpuInstancesCullCompSpv)                                \
    GWS_SHADER_ROW(X, "shadow_caster_instances.vert", "", kShadowCasterInstancesVertSpv)                      \
    GWS_SHADER_ROW(X, "shadow_caster.vert", "", kShadowCasterVertSpv)                                         \
    GWS_SHADER_ROW(X, "shadow_caster.vert", "-DGWS_SHAPE", kShadowShapeVertSpv)                               \
    GWS_SHADER_ROW(X, "shadow_caster.frag", "", kShadowCasterFragSpv)                                         \
    GWS_SHADER_ROW(X, "foliage_voxel.vert", "", kFoliageVoxelVertSpv)                                         \
    GWS_SHADER_ROW(X, "foliage_voxel.frag", "", kFoliageVoxelFragSpv)                                         \
    GWS_SHADER_ROW(X, "foliage_voxel.vert", "-DGWS_VOXEL_SHADOW", kFoliageVoxelShadowVertSpv)                 \
    GWS_SHADER_ROW(X, "foliage_voxel.frag", "-DGWS_VOXEL_SHADOW", kFoliageVoxelShadowFragSpv)                 \
    GWS_SHADER_ROW(X, "lighting_pass.vert", "", kLightingPassVertSpv)                                         \
    GWS_SHADER_ROW(X, "lighting_pass.frag", "-DGWS_RAY_QUERY -DGWS_SUBGROUP_VOTE", kLightingPassFragSpv)      \
    GWS_SHADER_ROW(X, "lighting_pass.frag", "-DGWS_RAY_QUERY", kLightingPassFragRtNoVoteSpv)                  \
    GWS_SHADER_ROW(X, "lighting_pass.frag", "", kLightingPassFragNoRtSpv)                                     \
    GWS_SHADER_ROW(X, "transparent_pass.vert", "", kTransparentVertSpv)                                       \
    GWS_SHADER_ROW(X, "transparent_pass.frag", "", kTransparentFragSpv)                                       \
    GWS_SHADER_ROW(X, "transmission_back.frag", "", kTransmissionBackFragSpv)                                 \
    GWS_SHADER_ROW(X, "transparent_composite.vert", "", kTransparentCompositeVertSpv)                         \
    GWS_SHADER_ROW(X, "transparent_composite.frag", "", kTransparentCompositeFragSpv)                         \
    GWS_SHADER_ROW(X, "caustic_caster.frag", "", kCausticCasterFragSpv)                                       \
    GWS_SHADER_ROW(X, "caustic_back.frag", "", kCausticBackFragSpv)                                           \
    GWS_SHADER_ROW(X, "caustic_splat.vert", "", kCausticSplatVertSpv)                                         \
    GWS_SHADER_ROW(X, "caustic_splat.frag", "", kCausticSplatFragSpv)                                         \
    GWS_SHADER_ROW(X, "caustic_photons.comp", "", kCausticPhotonsCompSpv)                                     \
    GWS_SHADER_ROW(X, "caustic_splat_args.comp", "", kCausticSplatArgsCompSpv)                                \
    GWS_SHADER_ROW(X, "water.vert", "", kWaterVertSpv)                                                        \
    GWS_SHADER_ROW(X, "water.frag", "", kWaterFragSpv)                                                        \
    GWS_SHADER_ROW(X, "water.frag", "-DWATER_DEPTH_ONLY", kWaterDepthFragSpv)                                 \
    GWS_SHADER_ROW(X, "water_river.vert", "", kWaterRiverVertSpv)                                             \
    GWS_SHADER_ROW(X, "water_caustic.frag", "", kWaterCausticFragSpv)                                         \
    GWS_SHADER_ROW(X, "water_wet.vert", "", kWaterWetVertSpv)                                                 \
    GWS_SHADER_ROW(X, "water_wet.frag", "", kWaterWetFragSpv)                                                 \
    GWS_SHADER_ROW(X, "water_under.frag", "", kWaterUnderFragSpv)                                             \
    GWS_SHADER_ROW(X, "water_fft_spectrum.comp", "", kWaterFftSpectrumSpv)                                    \
    GWS_SHADER_ROW(X, "water_fft_ifft.comp", "", kWaterFftIfftSpv)                                            \
    GWS_SHADER_ROW(X, "water_fft_final.comp", "", kWaterFftFinalSpv)                                          \
    GWS_SHADER_ROW(X, "volumetric_light.comp", "", kVolLightComputeSpv)                                       \
    GWS_SHADER_ROW(X, "volumetric_composite.vert", "", kVolCompositeVertSpv)                                  \
    GWS_SHADER_ROW(X, "volumetric_composite.frag", "", kVolCompositeFragSpv)                                  \
    GWS_SHADER_ROW(X, "light_cells.comp", "", kLightCellsSpv)                                                 \
    GWS_SHADER_ROW(X, "froxel_scatter.comp", "", kFroxelScatterSpv)                                           \
    GWS_SHADER_ROW(X, "froxel_integrate.comp", "", kFroxelIntegrateSpv)                                       \
    GWS_SHADER_ROW(X, "froxel_composite.vert", "", kFroxelCompositeVertSpv)                                   \
    GWS_SHADER_ROW(X, "froxel_composite.frag", "", kFroxelCompositeFragSpv)                                   \
    GWS_SHADER_ROW(X, "cloud_noise.comp", "--target-env vulkan1.0", kCloudNoiseSpv)                                                 \
    GWS_SHADER_ROW(X, "cloud_raymarch.comp", "--target-env vulkan1.0", kCloudRaymarchSpv)                                           \
    GWS_SHADER_ROW(X, "cloud_resolve.comp", "--target-env vulkan1.0", kCloudResolveSpv)                                             \
    GWS_SHADER_ROW(X, "cloud_shadow.comp", "--target-env vulkan1.0", kCloudShadowSpv)                                               \
    GWS_SHADER_ROW(X, "cloud_sky.comp", "--target-env vulkan1.0", kCloudSkySpv)                                                     \
    GWS_SHADER_ROW(X, "cloud_composite.vert", "", kCloudCompositeVertSpv)                                     \
    GWS_SHADER_ROW(X, "cloud_composite.frag", "--target-env vulkan1.0", kCloudCompositeFragSpv)                                     \
    GWS_SHADER_ROW(X, "ddgi_trace.comp", "", kDdgiTraceSpv)                                                   \
    GWS_SHADER_ROW(X, "ddgi_composite.vert", "", kDdgiCompositeVertSpv)                                       \
    GWS_SHADER_ROW(X, "ddgi_composite.frag", "", kDdgiCompositeFragSpv)                                       \
    GWS_SHADER_ROW(X, "ssao.comp", "", kSsaoSpv)                                                              \
    GWS_SHADER_ROW(X, "ssao_blur.comp", "", kSsaoBlurSpv)                                                     \
    GWS_SHADER_ROW(X, "ssao_rt.comp", "", kSsaoRtSpv)                                                         \
    GWS_SHADER_ROW(X, "sun_rays_seek.comp", "", kSunRaysSeekSpv)                                              \
    GWS_SHADER_ROW(X, "sun_rays.comp", "", kSunRaysSpv)                                                       \
    GWS_SHADER_ROW(X, "hbao.comp", "", kHbaoSpv)                                                              \
    GWS_SHADER_ROW(X, "hdao.comp", "", kHdaoSpv)                                                              \
    GWS_SHADER_ROW(X, "gtao.comp", "", kGtaoSpv)                                                              \
    GWS_SHADER_ROW(X, "voxelize.vert", "", kVoxelizeVertSpv)                                                  \
    GWS_SHADER_ROW(X, "voxelize.frag", "", kVoxelizeFragSpv)                                                  \
    GWS_SHADER_ROW(X, "vxao.comp", "", kVxaoSpv)                                                              \
    GWS_SHADER_ROW(X, "ssr.comp", "", kSsrComputeSpv)                                                         \
    GWS_SHADER_ROW(X, "ssr_rt.comp", "", kSsrRtComputeSpv)                                                    \
    GWS_SHADER_ROW(X, "ssr_composite.vert", "", kSsrCompositeVertSpv)                                         \
    GWS_SHADER_ROW(X, "ssr_composite.frag", "", kSsrCompositeFragSpv)                                         \
    GWS_SHADER_ROW(X, "hzb_downsample.comp", "", kHzbDownsampleSpv)                                           \
    GWS_SHADER_ROW(X, "skinning.comp", "", kSkinningSpv)                                                      \
    GWS_SHADER_ROW(X, "particle.vert", "", kParticleVertSpv)                                                  \
    GWS_SHADER_ROW(X, "particle.frag", "", kParticleFragSpv)                                                  \
    GWS_SHADER_ROW(X, "debug_lines.vert", "", kDebugLinesVertSpv)                                             \
    GWS_SHADER_ROW(X, "debug_lines.frag", "", kDebugLinesFragSpv)                                             \
    GWS_SHADER_ROW(X, "motion.vert", "", kMotionVertSpv)                                                      \
    GWS_SHADER_ROW(X, "motion_camera.frag", "", kMotionCameraFragSpv)                                         \
    GWS_SHADER_ROW(X, "motion_object.frag", "", kMotionObjectFragSpv)                                         \
    GWS_SHADER_ROW(X, "motion_view.frag", "", kMotionViewFragSpv)                                             \
    GWS_SHADER_ROW(X, "motion_skinned.vert", "", kMotionSkinnedVertSpv)                                       \
    GWS_SHADER_ROW(X, "motion_skinned.vert", "-DGWS_RIGID", kMotionObjectVertSpv)                             \
    GWS_SHADER_ROW(X, "motion_object.frag", "-DGWS_SKINNED", kMotionSkinnedFragSpv)                           \
    GWS_SHADER_ROW(X, "upscale_prepare_inputs.comp", "", kUpscalePrepareInputsSpv)                            \
    GWS_SHADER_ROW(X, "upscale_luma_pyramid.comp", "", kUpscaleLumaPyramidSpv)                                \
    GWS_SHADER_ROW(X, "upscale_shading_change_pyramid.comp", "", kUpscaleShadingChangePyramidSpv)             \
    GWS_SHADER_ROW(X, "upscale_shading_change.comp", "", kUpscaleShadingChangeSpv)                            \
    GWS_SHADER_ROW(X, "upscale_prepare_reactivity.comp", "", kUpscalePrepareReactivitySpv)                    \
    GWS_SHADER_ROW(X, "upscale_luma_instability.comp", "", kUpscaleLumaInstabilitySpv)                        \
    GWS_SHADER_ROW(X, "upscale_accumulate.comp", "", kUpscaleAccumulateSpv)                                   \
    GWS_SHADER_ROW(X, "upscale_rcas.comp", "", kUpscaleRcasSpv)                                               \
    GWS_SHADER_ROW(X, "lens_focus.comp", "", kLensFocusSpv)                                                   \
    GWS_SHADER_ROW(X, "lens_spread.comp", "", kLensSpreadSpv)                                                 \
    GWS_SHADER_ROW(X, "lens_tiles.comp", "", kLensSpreadTilesSpv)                                             \
    GWS_SHADER_ROW(X, "lens_around.comp", "", kLensSpreadAroundSpv)                                           \
    GWS_SHADER_ROW(X, "lens_blur.comp", "", kLensBlurSpv)                                                     \
    GWS_SHADER_ROW(X, "lens_mix.comp", "", kLensMixSpv)                                                       \
    GWS_SHADER_ROW(X, "lens_tiles.comp", "-DGWS_MOVE", kLensMoveTilesSpv)                                     \
    GWS_SHADER_ROW(X, "lens_around.comp", "-DGWS_MOVE", kLensMoveAroundSpv)                                   \
    GWS_SHADER_ROW(X, "lens_move.comp", "", kLensMoveSpv)                                                     \
    GWS_SHADER_ROW(X, "auto_exposure.comp", "", kAutoExposureSpv)                                             \
    GWS_SHADER_ROW(X, "post_proc_tonemap.vert", "", kTonemapVertSpv)                                          \
    GWS_SHADER_ROW(X, "post_proc_tonemap.frag", "", kTonemapFragSpv)                                          \
    GWS_SHADER_ROW(X, "post_proc_bloom.frag", "", kBloomFragSpv)                                              \
    GWS_SHADER_ROW(X, "post_proc_bloom_down.frag", "", kBloomDownFragSpv)                                     \
    GWS_SHADER_ROW(X, "post_proc_bloom_up.frag", "", kBloomUpFragSpv)                                         \
    GWS_SHADER_ROW(X, "post_proc_taa.frag", "", kTaaFragSpv)                                                  \
    GWS_SHADER_ROW(X, "post_proc_colorfx.frag", "", kColorFxFragSpv)                                          \
    GWS_SHADER_ROW(X, "post_proc_fxaa.frag", "", kFxaaFragSpv)                                                \
    GWS_SHADER_ROW(X, "equirect_to_cubemap.comp", "", kEquirectToCubemapSpv)                                  \
    GWS_SHADER_ROW(X, "bc6h_encode.comp", "", kBc6hEncodeSpv)                                                 \
    GWS_SHADER_ROW(X, "ibl_brdf_lut.comp", "", kIblBrdfLutSpv)                                                \
    GWS_SHADER_ROW(X, "ibl_irradiance.comp", "", kIblIrradianceSpv)                                           \
    GWS_SHADER_ROW(X, "ibl_prefilter_env.comp", "", kIblPrefilterEnvSpv)
