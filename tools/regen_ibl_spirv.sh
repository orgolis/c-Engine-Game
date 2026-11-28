#!/bin/sh
# Regenerate the DFG table's compute shader (ibl_brdf_lut.comp) into
# ibl_brdf_lut_spirv.h. It includes pbr_brdf.glsl -- the surface model every lit
# pass shares -- so a change to that file means running this AND
# regen_lighting_spirv.sh, regen_material_spirv.sh and regen_ssr_spirv.sh: the
# table and the lights must integrate the same lobes.
set -e
GV="${GLSLANG:-/c/VulkanSDK/1.4.357.0/Bin/glslangValidator.exe}"
cd "$(dirname "$0")"
"$GV" --target-env vulkan1.2 -S comp -o ibl_brdf_lut.comp.spv ibl_brdf_lut.comp
python spv_to_header.py ibl_brdf_lut.comp.spv kIblBrdfLutSpv ../engine/renderer/gpu/vulkan/ibl_brdf_lut_spirv.h
echo "ibl_brdf_lut_spirv.h regenerated"
