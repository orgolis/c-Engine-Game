add_library(gws_asset_pipeline INTERFACE)

target_include_directories(gws_asset_pipeline
    INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)

# Cooked assets are serialized with the reflection-driven archive; the mesh
# cook uses meshoptimizer for cache/fetch optimisation + LOD generation;
# gws_compression provides per-asset LZ4/Zstd for the pak read/write path.
target_link_libraries(gws_asset_pipeline INTERFACE gws_serialization meshoptimizer gws_compression)

target_compile_features(gws_asset_pipeline INTERFACE cxx_std_20)

# The importers for OBJ, FBX and USD behind one call (model_import.h), for the
# editor, the cooker and the checks. fbx_import.cpp and usd_import.cpp are the only
# files that see ufbx and tinyusdz. (gltf_import.cpp is the cooker's alone: the
# renderer has a glTF loader of its own.)
add_library(gws_model_import STATIC model_import.cpp fbx_import.cpp usd_import.cpp)
target_link_libraries(gws_model_import PUBLIC gws_asset_pipeline PRIVATE ufbx tinyusdz_static)
# tinyusdz does not hand on its own include folder.
target_include_directories(gws_model_import PRIVATE ${CMAKE_SOURCE_DIR}/third_party/tinyusdz/src)
if(NOT MSVC)
    set_source_files_properties(usd_import.cpp PROPERTIES COMPILE_OPTIONS -fno-strict-aliasing)   # as tinyusdz itself (CMakeLists.txt above)
endif()
target_compile_features(gws_model_import PUBLIC cxx_std_20)
