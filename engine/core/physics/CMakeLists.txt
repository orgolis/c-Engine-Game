cmake_minimum_required(VERSION 3.20)

# --- Jolt-backed rigid-body physics (Master Plan Stage 4) ---
# `schizo::physics::PhysicsWorld` wraps Jolt behind a Jolt-free engine API
# (jolt_physics.h). Linking `Jolt` PRIVATE propagates the Jolt include dirs + the
# ABI-defining compile definitions to this lib's sources.
add_library(gws_physics STATIC jolt_physics.cpp shape_cache.cpp)
target_include_directories(gws_physics PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(gws_physics PUBLIC glm gws_assets PRIVATE Jolt gws_profiler)
target_compile_features(gws_physics PUBLIC cxx_std_20)
