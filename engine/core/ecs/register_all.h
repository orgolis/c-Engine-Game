#pragma once
// ============================================================================
// register_all_components() — the ONE place that knows which gameplay modules
// contribute authorable components.
//
// Why this exists: the list used to be duplicated. The editor's EcsSceneBridge
// constructor had one copy and tools/gameplay_check had another, so a new
// module had to be registered twice and could silently be missing from one of
// them. Adding a docs generator (issue #10) would have made a third copy, and a
// generated reference that quietly omits a module is worse than no reference.
//
// Adding a module is now one line here, and the editor, the checks and the
// generated documentation all pick it up together.
//
// Registration is idempotent — register_authorable() replaces an entry with the
// same name — so calling this more than once is harmless.
// ============================================================================
#include "components.h"
#include "authorable_components.h"

#include "gameplay_map.h"
#include "gameplay_dialogue.h"
#include "gameplay_attributes.h"
#include "gameplay_tags.h"
#include "gameplay_triggers.h"
#include "gameplay_contacts.h"
#include "gameplay_camera_areas.h"
#include "gameplay_joints.h"
#include "gameplay_movers.h"
#include "gameplay_hit_parts.h"
#include "gameplay_state_machine.h"
#include "gameplay_combat.h"
#include "gameplay_progression.h"
#include "gameplay_skills.h"
#include "gameplay_inventory.h"
#include "gameplay_economy.h"
#include "gameplay_interaction.h"
#include "gameplay_quests.h"
#include "gameplay_social.h"
#include "gameplay_npc.h"
#include "gameplay_savegame.h"
#include "gameplay_weapons.h"
#include "gameplay_movement.h"
#include "gameplay_camera.h"
#include "gameplay_ability_cast.h"
#include "gameplay_melee.h"
#include "gameplay_perks.h"
#include "gameplay_life.h"
#include "gameplay_vehicles.h"
#include "gameplay_building.h"
#include "gameplay_survival.h"
#include "gameplay_stealth.h"

namespace schizo::ecs {

// Register the core component set plus every gameplay module's authorable
// components. Order is presentation order in the inspector and the generated
// docs; it carries no dependency meaning.
inline void register_all_components() {
    register_core_components();
    register_attribute_component();      // G0  AttributeSet
    register_tags_component();           // G0  Gameplay Tags
    register_trigger_components();       // G0  Trigger Volume / Trigger Actor
    register_contact_component();        // G0  Contact Events
    register_mover_component();          // Mover: doors, lifts, levers
    register_joint_component();          // Joint: hinges, sliders, springs
    register_camera_area_component();    // Camera Area: another camera takes over
    register_state_machine_component();  // G1  State Machine
    register_combat_component();         // G2  Combat Actor
    register_hit_parts_component();      // Hit Parts: head, body, arms, legs
    register_progression_components();   // G3  Derived Stats / Regeneration / Progression
    register_skill_components();         // G3  Skill Tree / Unlocked Skills
    register_inventory_components();     // G4  Inventory / Equipment
    register_economy_components();       // G5  Vendor / Harvest Node
    register_quest_component();          // G6  Quest Log
    register_interaction_components();   // G7  Interactable / Pickup
    register_npc_components();           // G8  Faction / Aggro / Spawner
    register_persistence_components();   // G9  Save Id / World Flags
    register_weapon_components();        // G12 Weapon
    register_movement_components();      // Movement, Move Animation (C4)
    register_camera_components();        // Camera Rig (C4)
    register_ability_cast_components();  // Ability Bar (C5)
    register_melee_components();         // Melee Fighter (0.9.1)
    register_perk_components();          // Perks (0.8.68)
    register_loadout_components();       // Weapon Loadout (the guns carried)
    register_life_components();          // Mortal (D0)
    register_map_components();
    register_vehicle_components();       // G13 Vehicle / Race Progress
    register_dialogue_components();
    register_building_components();      // G14 Building / Extractor / Machine / Generator / Conveyor
    register_social_components();        // G10 Guild Member
    register_survival_components();      // G15 Needs / Sanity / Flashlight / Light Source / Fear Source
    register_stealth_components();       // G16 Vision Cone / Awareness / Stealth / Hearing
}

} // namespace schizo::ecs
