#pragma once

// ============================================================================
// The tools for the terrain that is selected: the left mouse button shapes its ground,
// paints textures on it, or says where foliage and biomes grow. A ring on the ground shows
// where, and one press of the button is one undo step.
//
// What a brush does to a terrain is not here, but in terrain_brush.h, foliage.h and biome.h
// of the scene. The buttons over the viewport are in terrain_toolbar.h.
// ============================================================================

#include <glm/glm.hpp>
#include <imgui.h>

#include <cstddef>
#include <memory>
#include <string>

struct EditorState;                         // editor_state.h
namespace schizo::scene { class Entity; }

enum class TerrainTool : int { None, Sculpt, Paint, Water, Foliage, Biome };

/// The object that is selected, when it is a terrain.
std::shared_ptr<schizo::scene::Entity> SelectedTerrain(const EditorState& st);

/// The tool that the mouse has now. None while something else than a terrain is selected,
/// whatever is switched on: a click selects then.
TerrainTool ToolInHand(const EditorState& st);

/// The scene's picture in the viewport: where it is on the screen, and what it is seen with.
struct ViewportPicture {
    ImVec2    min, size;
    glm::mat4 view, projection;
};

/// Once a frame, while the mouse is over the picture and not on a button there.
void UseTerrainBrush(EditorState& st, const ViewportPicture& picture);

/// Call it before the mask of a foliage layer is changed by hand: what changes until the mouse
/// is let go is one undo step.
void EditFoliageMask(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& terrain, std::size_t layer, const std::string& what);
