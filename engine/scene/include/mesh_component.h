#pragma once

#include <string>

namespace schizo::scene {

/**
 * @struct MeshComponent
 * @brief Component that references a mesh asset for rendering
 */
struct MeshComponent {
    /**
     * @brief Path to the mesh asset (relative to assets/models)
     */
    std::string mesh_path;
    
    /**
     * @brief Whether to use the asset mesh or fallback to default cube
     */
    bool use_asset_mesh = false;
    
    MeshComponent() = default;
    explicit MeshComponent(const std::string& path) 
        : mesh_path(path), use_asset_mesh(!path.empty()) {}
    
    /**
     * @brief Set mesh from path
     */
    void SetMesh(const std::string& path) {
        mesh_path = path;
        use_asset_mesh = !path.empty();
    }
};

} // namespace schizo::scene
