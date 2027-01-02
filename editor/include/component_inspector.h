#pragma once

// Generic, reflection-driven inspector for an entity's authorable ECS components
// (F2). Lives in its own translation unit so main.cpp needs no EnTT / ECS include.

#include "edit_coalescer.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "reflection/reflection.h"

namespace schizo::scene { class Entity; }

namespace schizo::editor {

class EcsSceneBridge;

// The Inspector's "Gameplay Components" for `object`: lists its authorable ECS
// components (Health, Movement, Inventory, …), edits their fields, and offers
// Add / Remove. Returns true if anything changed this frame.
//
// `playing`: while editing, what only a running game can finish (Test attack, Use,
// Send event) is greyed out and says why.
//
// `coalescer` and `on_edit` are optional. When supplied, an edit is reported
// once per gesture (see edit_coalescer.h), with the state of ALL the object's
// gameplay components before and after it: one click can change several -- Equip
// takes an item from the Inventory, adds it to the Equipment and its bonuses to
// the Attributes -- and undone one at a time the item would exist twice.
bool draw_ecs_component_inspector(EcsSceneBridge& bridge, const schizo::scene::Entity& object, bool playing,
                                  EditCoalescer* coalescer = nullptr,
                                  const std::function<void(const CoalescedEdit&)>& on_edit = {});

// For the undo step: cuts a reported edit down to the components that differ,
// so undoing it leaves the object's others alone, and names what happened
// ("Edit Health", "Add Movement", "Remove Weapon", "Edit Inventory, Equipment").
std::string keep_changed_components(CoalescedEdit& edit);

/// All the gameplay components of an object that has some, as the bytes that such a change
/// (CoalescedEdit) is made of.
std::vector<uint8_t> component_state(EcsSceneBridge& bridge, const schizo::scene::Entity& object);

/// The state of another object, `its`, after the same change: of each component that was edited
/// the fields that are different, and it loses or gets what was removed or added. `all` is false
/// when something could not be: a list (attributes, items) is taken over as a whole, and only by
/// an object whose list was the same before.
std::vector<uint8_t> component_state_for_another(const CoalescedEdit& made, const std::vector<uint8_t>& its, bool& all);

/// The same of what a file says ("Name<tab>its bytes in hex"), as this version writes it.
std::vector<uint8_t> component_state(const std::vector<std::string>& lines);

/// What of an object's components (`its`) is not as a prefab's file has it: "*Health#max" for a
/// field, "*Inventory" for a component that is a list, "+*Health" for one that only the object
/// has, "-*Health" for one that only the file has. Its Save Id is always its own.
std::vector<std::string> own_components(const std::vector<uint8_t>& file, const std::vector<uint8_t>& its);
/// The components that change when the object takes over what the file says, except for `own`.
std::vector<uint8_t> components_to_follow(const std::vector<uint8_t>& file, const std::vector<uint8_t>& its, const std::vector<std::string>& own);

// Puts the components in `state` (a reported edit's before or after) back on
// `object`: those it names as absent are removed. Where they are is looked up
// now, not when the edit was made: its ECS entity is another one after a delete
// and its undo. False when the object is deleted or its scene no longer open.
// Lives here because main.cpp includes no ECS headers.
bool apply_component_state(EcsSceneBridge& bridge, const schizo::scene::Entity& object,
                           const std::vector<uint8_t>& state);

// Draw a floating, interactable inventory window for every ECS entity that has an
// Inventory AND the tag "ui.inventory_open" (a "UI intent" tag a gameplay script
// toggles via add_tag/remove_tag). Reuses the G4 inventory ops (use/equip/drop/
// unequip). Call once per frame. This is how a script "opens the inventory GUI":
// scripts can't draw ImGui, so the script sets the intent and the engine renders.
/// Draw every reflected field of `obj` with a type-appropriate widget.
/// Returns true if anything was edited.
///
/// The same drawer the ECS inspector uses, exposed so the OOP scene components
/// can share it. That matters more than saving code: it means a field added to
/// a reflected component appears in the inspector AND in the save file with no
/// UI or serializer edit, so the two cannot drift apart -- a component you can
/// configure but not save is worse than one you cannot configure.
bool draw_reflected_fields(void* obj, const gws::reflect::TypeInfo& ti);

void draw_inventory_ui(EcsSceneBridge& bridge, bool playing);

// G11 · gameplay UI. Draws, for entities tagged with the matching "ui.*" intent
// (a script toggles them via add_tag/remove_tag), a HUD overlay (health/stamina/
// sanity/ammo/awareness + a quest tracker) and the character-sheet and quest-
// journal windows — plus the inventory window above. Call once per frame; scripts
// can't draw ImGui, so they set the intent tags and the engine renders.
//   ui.hud            -> HUD overlay              ui.inventory_open -> inventory
//   ui.character_open -> character/stats sheet    ui.quest_open     -> quest journal
// The HUD goes at (hud_x, hud_y): the game view's top-left corner, inset.
void draw_gameplay_ui(EcsSceneBridge& bridge, bool playing, float hud_x = 14.0f, float hud_y = 14.0f);

}  // namespace schizo::editor
