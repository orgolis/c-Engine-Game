# Phase 1: Core systems (memory, logging, etc.)
add_subdirectory(core)

# Shared OS/platform services used by the editor and engine-facing tools.
add_subdirectory(platform)

# Phase 2: Graphics & Rendering
add_subdirectory(window)
add_subdirectory(renderer)

# Phase 4: Scene Management
add_subdirectory(scene)

# What a program with a window links: the renderer and what it brings along.
add_library(engine INTERFACE)
target_include_directories(engine INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(engine INTERFACE gws_logging window renderer)
