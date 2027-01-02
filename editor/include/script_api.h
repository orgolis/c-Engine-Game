#pragma once

// ============================================================
// ScriptApi — the engine surface exposed to user scripts (Stage 12)
// ============================================================
//
// One plain-C function table shared by EVERY script backend (Python / C++ /
// C#): backends marshal their language's calls onto these entries, so adding
// an engine capability here makes it available to all three languages at once.
// Deliberately C-ABI-friendly (opaque ctx pointer + POD args) because the C++
// backend hands this exact struct to user-compiled DLLs and the C# backend
// marshals it across P/Invoke.
//
// Entities are addressed by their scene id (uint32_t, 0 = invalid). All
// positions/rotations are world-space; rotations are Euler degrees (XYZ).
// Physics entries are live only during Play mode and no-op otherwise.

#include <cstdint>

namespace schizo::editor {

struct ScriptApi {
    void*  ctx  = nullptr;   // editor-side context (opaque to scripts)
    float  dt   = 0.0f;      // seconds since last frame (filled every frame)
    double time = 0.0;       // seconds since play started

    // ---- logging ----
    void (*log)(void* ctx, const char* msg) = nullptr;

    // ---- entities / transforms ----
    uint32_t (*find_entity)(void* ctx, const char* name) = nullptr;   // 0 if absent
    bool (*get_position)(void* ctx, uint32_t e, float out[3]) = nullptr;
    void (*set_position)(void* ctx, uint32_t e, const float p[3]) = nullptr;
    bool (*get_rotation_euler)(void* ctx, uint32_t e, float out_deg[3]) = nullptr;
    void (*set_rotation_euler)(void* ctx, uint32_t e, const float deg[3]) = nullptr;
    bool (*get_scale)(void* ctx, uint32_t e, float out[3]) = nullptr;
    void (*set_scale)(void* ctx, uint32_t e, const float s[3]) = nullptr;

    // ---- input ----
    bool (*key_down)(void* ctx, int glfw_key) = nullptr;
    bool (*mouse_down)(void* ctx, int button) = nullptr;      // 0=L 1=R 2=M
    void (*mouse_delta)(void* ctx, float out[2]) = nullptr;   // px this frame

    // ---- spawn / destroy ----
    // shape: 0=cube 1=sphere. dynamic!=0 also adds a dynamic collider (and a
    // live physics body when spawned during Play).
    uint32_t (*spawn_primitive)(void* ctx, int shape, const float pos[3],
                                float size, const float rgba[4], int dynamic) = nullptr;
    void (*destroy_entity)(void* ctx, uint32_t e) = nullptr;

    // ---- physics (Play mode) ----
    void (*set_velocity)(void* ctx, uint32_t e, const float v[3]) = nullptr;
    void (*add_impulse)(void* ctx, uint32_t e, const float i[3]) = nullptr;
    bool (*raycast)(void* ctx, const float origin[3], const float dir[3],
                    float max_dist, float out_pos[3], uint32_t* out_entity) = nullptr;

    // ---- rendering ----
    void (*set_color)(void* ctx, uint32_t e, const float rgba[4]) = nullptr;
    void (*set_emissive)(void* ctx, uint32_t e, const float rgb[3], float intensity) = nullptr;

    // ---- audio ----
    void (*audio_play)(void* ctx, uint32_t e) = nullptr;   // start entity's AudioSource
    void (*audio_stop)(void* ctx, uint32_t e) = nullptr;

    // ---- gameplay (G0–G4) ----
    // Operate on the entity's ECS gameplay components (via the editor's ECS
    // bridge). Entities are the same scene ids used above. Attribute/tag/item
    // names are strings a game defines. No-ops if the entity has no matching
    // component. (Appended at the end so the ABI prefix stays stable.)
    float (*get_attribute)(void* ctx, uint32_t e, const char* name) = nullptr;
    void  (*set_attribute)(void* ctx, uint32_t e, const char* name, float value) = nullptr;
    void  (*adjust_attribute)(void* ctx, uint32_t e, const char* name, float delta) = nullptr;
    bool  (*has_tag)(void* ctx, uint32_t e, const char* tag) = nullptr;
    void  (*add_tag)(void* ctx, uint32_t e, const char* tag) = nullptr;
    void  (*remove_tag)(void* ctx, uint32_t e, const char* tag) = nullptr;
    float (*apply_damage)(void* ctx, uint32_t e, float amount, const char* type) = nullptr;  // -> dealt
    void  (*apply_heal)(void* ctx, uint32_t e, const char* attribute, float amount) = nullptr;
    bool  (*activate_ability)(void* ctx, uint32_t e, int index, uint32_t target) = nullptr;
    void  (*grant_xp)(void* ctx, uint32_t e, float amount) = nullptr;
    int   (*get_level)(void* ctx, uint32_t e) = nullptr;
    bool  (*unlock_skill)(void* ctx, uint32_t e, const char* node_id) = nullptr;
    bool  (*send_state_event)(void* ctx, uint32_t e, const char* event) = nullptr;
    bool  (*in_state)(void* ctx, uint32_t e, const char* state) = nullptr;
    int   (*add_item)(void* ctx, uint32_t e, const char* def_id, int qty) = nullptr;  // -> leftover
    int   (*item_count)(void* ctx, uint32_t e, const char* def_id) = nullptr;
    bool  (*equip_item)(void* ctx, uint32_t e, const char* def_id) = nullptr;
    bool  (*use_item)(void* ctx, uint32_t e, const char* def_id) = nullptr;
    // G7: interact with the nearest interactable in range of entity `e`.
    bool  (*interact)(void* ctx, uint32_t e) = nullptr;
    // G12: fire / reload entity `e`'s Weapon (aims along its Transform forward).
    bool  (*fire_weapon)(void* ctx, uint32_t e) = nullptr;
    bool  (*reload_weapon)(void* ctx, uint32_t e) = nullptr;
    // G13: drive entity `e`'s Vehicle one step (throttle/steer in [-1,1]).
    void  (*drive)(void* ctx, uint32_t e, float throttle, float steer, int brake, int boost) = nullptr;
    // G15: toggle entity `e`'s Flashlight; returns the new on-state.
    bool  (*toggle_flashlight)(void* ctx, uint32_t e) = nullptr;

    // ---- script public parameters (Stage 12 script fields) ----
    // Read the value the Inspector authored for entity `e`'s ScriptComponent
    // parameter `name` (declared in the script via `@param`). Returns `def` when
    // the entity has no override / no ScriptComponent. get_param_string fills
    // `out` (NUL-terminated, capped at out_size) and returns the length written.
    float (*get_param_float)(void* ctx, uint32_t e, const char* name, float def) = nullptr;
    int   (*get_param_int)(void* ctx, uint32_t e, const char* name, int def) = nullptr;
    bool  (*get_param_bool)(void* ctx, uint32_t e, const char* name, int def) = nullptr;
    int   (*get_param_string)(void* ctx, uint32_t e, const char* name,
                              char* out, int out_size, const char* def) = nullptr;

    // ---- world flags + events (bridge to the scene logic graph, G9/G0) ----
    // Flags are a shared key->int store: the visual logic graph's Set/Clear/
    // Toggle/On-Flag nodes and scripts see the same values. emit_event publishes
    // a gameplay event that drives On Event logic nodes, triggers, and quests.
    int  (*get_flag)(void* ctx, const char* key) = nullptr;
    void (*set_flag)(void* ctx, const char* key, int value) = nullptr;
    void (*emit_event)(void* ctx, const char* name) = nullptr;

    // ---- spatial helpers (operate on entity Transforms) ----
    float (*distance)(void* ctx, uint32_t a, uint32_t b) = nullptr;             // world-space
    void  (*translate)(void* ctx, uint32_t e, const float delta[3]) = nullptr;  // move by delta
    bool  (*get_forward)(void* ctx, uint32_t e, float out[3]) = nullptr;        // -Z forward, world

    // ---- editor extensions (Phase 4.8) ----
    // Filled only for EDITOR scripts -- the ones loaded from the project's
    // editor_scripts/ folder, which run in edit mode with no entity. A gameplay
    // script sees these as null and cannot reach into the editor.
    //
    // Appended at the very end, like the gameplay block above, so the ABI prefix
    // the C++ backend hands to user-compiled DLLs stays byte-identical.
    //
    // register_command takes a TOKEN, not a callback: this table crosses a C ABI
    // into three languages, and a function pointer back into a Python VM or a
    // .NET assembly is not something all three can express. The token is the
    // name of a no-argument entry point in the script itself, which every
    // backend already knows how to look up -- pocketpy by module global, the C++
    // DLL by GetProcAddress, C# by method name.
    void (*register_command)(void* ctx, const char* title, const char* category,
                             const char* token) = nullptr;
    /// Run any editor command by its exact title -- built-in or another
    /// extension's. This is the half that makes the palette a real automation
    /// surface rather than a menu: a script can drive anything the editor does.
    bool (*run_command)(void* ctx, const char* title) = nullptr;

    uint32_t (*selected_entity)(void* ctx) = nullptr;              // 0 when nothing is selected
    void     (*select_entity)(void* ctx, uint32_t e) = nullptr;
    int      (*entity_count)(void* ctx) = nullptr;
    uint32_t (*entity_at)(void* ctx, int index) = nullptr;         // 0 when out of range
    int      (*entity_name)(void* ctx, uint32_t e, char* out, int out_size) = nullptr;
    /// Show a message on the editor's status line -- an extension needs a way to
    /// report what it did that is not the log file.
    void (*set_status)(void* ctx, const char* msg) = nullptr;

    // ---- gameplay event feed (added v0.8.17; new entries go at the end) ----
    // Gameplay events published since the previous frame (trigger enter/exit,
    // damage, pickups, anything on the bus). Lets a script REACT to an event
    // instead of polling flags. Index 0 .. event_count()-1; entity ids are
    // scene ids, 0 when the event names none.
    int  (*event_count)(void* ctx) = nullptr;
    bool (*event_get)(void* ctx, int index, char* name_out, int name_size,
                      uint32_t* instigator, uint32_t* target, float* value,
                      char* param_out, int param_size) = nullptr;

    // ---- biomes (added v0.8.29; new entries go at the end) ----
    // The biome entity `e` stands in: the terrain under it with a Biome
    // component, the biome with the most weight there. Writes its name and
    // returns its index, or -1 (name "") where there is none. `weight`, when
    // given, is how much of that biome is there (0..1).
    int  (*biome_at)(void* ctx, uint32_t e, char* name_out, int name_size, float* weight) = nullptr;

    // ---- saving in Play (added v0.8.36; new entries go at the end) ----
    // Save the game to a named slot (saves/<slot>.sav: the player's place and
    // every entity with a SaveId), or load one. False outside Play or when
    // the file cannot be written / read.
    bool (*save_game)(void* ctx, const char* slot) = nullptr;
    bool (*load_game)(void* ctx, const char* slot) = nullptr;

    // ---- messages in the game view (added v0.8.38; new entries go at the end) ----
    // Text shown across the game view for `seconds` (the newest replaces the last).
    void (*show_message)(void* ctx, const char* text, float seconds) = nullptr;

    // ---- the project's UI documents (added v0.8.39; new entries go at the end) ----
    // Show / hide a .ui file over the game; set a widget's text; whether one
    // is shown. A button click arrives as the gameplay event "ui.click" with
    // the button's id as its param (logic scripts: On UI Button).
    bool (*ui_show)(void* ctx, const char* path) = nullptr;
    void (*ui_hide)(void* ctx, const char* path) = nullptr;
    bool (*ui_set_text)(void* ctx, const char* path, const char* id, const char* text) = nullptr;
    bool (*ui_shown)(void* ctx, const char* path) = nullptr;
    // The game stands still (scripts and UI go on); leave Play / the game.
    void (*set_game_paused)(void* ctx, bool paused) = nullptr;
    void (*quit_game)(void* ctx) = nullptr;

    // ---- controls and settings (added v0.8.40; new entries go at the end) ----
    // An action of the player's controls is held (move_forward, fire,
    // ability_1, or a project's own from input.cfg).
    bool (*action_down)(void* ctx, const char* action) = nullptr;
    // The next key or mouse button pressed becomes the action's (Esc
    // cancels); the gameplay event "input.rebound" follows with the action.
    void (*rebind_action)(void* ctx, const char* action) = nullptr;
    void (*reset_controls)(void* ctx) = nullptr;
    // The key's name for an action ("Space", "Mouse Left"). Returns its length.
    int  (*key_for_action)(void* ctx, const char* action, char* out, int out_size) = nullptr;
    // Settings by name (quality, ambient_occlusion, shadow_quality, fov,
    // mouse_sensitivity, invert_y, ...): set; read; step to the next choice.
    bool (*set_setting)(void* ctx, const char* name, const char* value) = nullptr;
    int  (*get_setting)(void* ctx, const char* name, char* out, int out_size) = nullptr;
    int  (*next_setting)(void* ctx, const char* name, char* out, int out_size) = nullptr;

    // ---- skill trees and inventory screens (added v0.8.41; new entries go at the end) ----
    // Give an entity a skill tree from the project's data (skill blocks).
    bool (*set_skill_tree)(void* ctx, uint32_t e, const char* tree) = nullptr;
    void (*add_skill_points)(void* ctx, uint32_t e, int points) = nullptr;
    // 2 learned, 1 can be learned now, 0 not yet.
    int  (*skill_state)(void* ctx, uint32_t e, const char* skill) = nullptr;
    int  (*skill_points)(void* ctx, uint32_t e) = nullptr;
    // The selected cell of a slots grid in a shown UI document (-1 none).
    int  (*ui_selected)(void* ctx, const char* path, const char* id) = nullptr;
    // What is in an entity's inventory at `index`: its item id, name, count.
    bool (*item_in_slot)(void* ctx, uint32_t e, int index, char* id_out, int id_size, char* name_out, int name_size,
                         int* count) = nullptr;

    // ---- guns carried and gear worn (added v0.8.42; new entries go at the end) ----
    bool (*give_weapon)(void* ctx, uint32_t e, const char* weapon) = nullptr;
    bool (*select_weapon)(void* ctx, uint32_t e, int index) = nullptr;
    // The gun in hand: its place among those carried (-1 none) and its id.
    int  (*current_weapon)(void* ctx, uint32_t e, char* id_out, int id_size) = nullptr;
    // Take off what is in a gear slot, into the bag.
    bool (*unequip_item)(void* ctx, uint32_t e, const char* slot) = nullptr;
    // What is worn in a gear slot: item id and name.
    bool (*equipped_item)(void* ctx, uint32_t e, const char* slot, char* id_out, int id_size, char* name_out,
                          int name_size) = nullptr;

    // ---- weapon slots (added v0.8.43; new entries go at the end) ----
    // The gun at a place (from 0) into the bag.
    bool (*stow_weapon)(void* ctx, uint32_t e, int index) = nullptr;
    // A gun from the bag into a weapon slot (-1: the first empty one, else the gun in hand's).
    bool (*equip_weapon)(void* ctx, uint32_t e, const char* weapon, int slot) = nullptr;
    // How many guns can be carried (0: any number).
    void (*set_weapon_slots)(void* ctx, uint32_t e, int count) = nullptr;
    // The gun at a place: its id and name (false: an empty slot).
    bool (*weapon_in_slot)(void* ctx, uint32_t e, int index, char* id_out, int id_size, char* name_out,
                           int name_size) = nullptr;

    // ---- ability slots (added v0.8.51; new entries go at the end) ----
    // A known ability (its place in the known list, from 0) into a bar slot (from 0).
    bool (*equip_ability)(void* ctx, uint32_t e, int known_index, int slot) = nullptr;

    // Script-controlled characters and animated effect attachment points.
    // Explicitly takes over automatic locomotion/gameplay clip selection.
    bool (*play_animation)(void* ctx, uint32_t e, const char* clip, bool loop,
                           float speed, float blend, bool restart) = nullptr;
    bool (*bone_position)(void* ctx, uint32_t e, const char* bone, float out[3]) = nullptr;
    // Project-defined VFX and transient encounter presentation (0.8.53).
    bool (*spawn_effect)(void* ctx, const char* effect, const float pos[3], const float dir[3], float scale, float reach) = nullptr;
    void (*set_environment)(void* ctx, float darkness, float whiteout) = nullptr;
    bool (*set_bone_rotation)(void* ctx, uint32_t e, const char* bone, const float degrees[3]) = nullptr;
    uint32_t (*spawn_mesh)(void* ctx, const char* path, const float pos[3], float scale) = nullptr;
    bool (*set_damage_receiver)(void* ctx, uint32_t part, uint32_t owner, float multiplier) = nullptr;
    // 0.8.57: a point of a skinned model (its own space, as modelled) carried by
    // a bone as it is posed now, in the world (an attachment point, the middle
    // of a hit region, the tip of a jaw). Query engine.animation_events first.
    bool (*bone_point)(void* ctx, uint32_t e, const char* bone, const float model_point[3], float out[3]) = nullptr;
    // 0.8.61: a skinned character's animation graph. Query engine.animation_graph first.
    // A one-shot clip over its layers on a slot ("upper", "full", or its graph's own):
    // it comes in over blend_in and goes at its end over blend_out (no graph: the
    // whole body plays it).
    bool (*play_montage)(void* ctx, uint32_t e, const char* clip, const char* slot, float rate, float blend_in, float blend_out) = nullptr;
    bool (*stop_montage)(void* ctx, uint32_t e, const char* slot, float blend_out) = nullptr;
    // A parameter of its graph by name (a bool: 0 or 1; a trigger fires when value > 0).
    bool (*set_anim_param)(void* ctx, uint32_t e, const char* name, float value) = nullptr;
    // The state a layer of its graph is in (its name into out); -1 without a graph.
    int (*anim_state)(void* ctx, uint32_t e, int layer, char* out, int out_size) = nullptr;
    // 0.8.68: statuses (gameplay_status.h) and perks (gameplay_perks.h) by id; an
    // ability by its id into a bar slot ("" empties it: 0.8.69), and the ability in
    // a slot. Query engine.statuses_perks first.
    int  (*apply_status)(void* ctx, uint32_t e, const char* status, int stacks, uint32_t by) = nullptr;
    int  (*status_stacks)(void* ctx, uint32_t e, const char* status) = nullptr;
    bool (*clear_status)(void* ctx, uint32_t e, const char* status) = nullptr;
    bool (*add_perk)(void* ctx, uint32_t e, const char* perk) = nullptr;
    bool (*remove_perk)(void* ctx, uint32_t e, const char* perk) = nullptr;
    bool (*has_perk)(void* ctx, uint32_t e, const char* perk) = nullptr;
    bool (*equip_ability_id)(void* ctx, uint32_t e, const char* ability, int slot) = nullptr;
    int  (*ability_in_slot)(void* ctx, uint32_t e, int slot, char* out, int out_size) = nullptr;
    // 0.8.70: an explosion anywhere -- damage to everyone within the radius (all of
    // it at the centre, a quarter at the edge, as `by`'s), things thrown at `force`
    // m/s, people near its centre knocked down, the camera shaken, `effect` shown
    // ("": the built-in explosion); returns how many it hurt. And a camera shake
    // (0..1, added to what shakes it now). Query engine.explosions first.
    int  (*explode)(void* ctx, const float pos[3], float radius, float damage, float force, const char* effect, uint32_t by) = nullptr;
    void (*shake_camera)(void* ctx, float strength) = nullptr;
    bool (*use_item_at)(void* ctx, uint32_t e, int index) = nullptr;
    // Gameplay script support for spatial events, owned ability hits and tracked shields.
    bool (*event_segment)(void* ctx, int event, float start[3], float end[3]) = nullptr;
    unsigned (*combat_owner)(void* ctx, unsigned target) = nullptr;
    int (*nearby_combatants)(void* ctx, unsigned caster, const float center[3], float radius, bool allies, unsigned* out, int capacity) = nullptr;
    float (*apply_ability_hit)(void* ctx, unsigned caster, unsigned target, const char* ability, float scale) = nullptr;
    void (*report_shot_paths)(void* ctx, bool enabled) = nullptr;
    float (*status_shield)(void* ctx, unsigned bearer, const char* status) = nullptr;
    int (*status_info)(void*,unsigned,const char*,unsigned*,float*) = nullptr;
    void (*edit_status)(void*,unsigned,const char*,int,float,float) = nullptr;
    float (*attribute_max)(void*,unsigned,const char*) = nullptr;
    void (*recharge_energy)(void*,unsigned,const char*,float) = nullptr;
    float (*held_weapon_value)(void*,unsigned,const char*) = nullptr;
    void (*modify_weapon_rating)(void*,unsigned,const char*,int,float) = nullptr;
    void (*damage_poise)(void*,unsigned,unsigned,float) = nullptr;
    bool (*ability_label)(void*,const char*,const char*) = nullptr;
    unsigned (*camera_target)(void*,unsigned,float) = nullptr;
    void (*viewer_effect)(void*,unsigned,const char*,const float*,const float*,float,float) = nullptr;
    int (*event_prior_status)(void*,int,const char*) = nullptr;
    int (*gear_action)(void*,unsigned,const char*,int,const char*,char*,int) = nullptr;
    // Is the actor mid-attack? Writes the move id and {damage, poise}; returns 1 if so.
    int (*melee_attack)(void*,unsigned,char*,int,float*) = nullptr;
    // Recolour a shown UI element: a label's or button's text, a panel's fill (rgba 0..1).
    bool (*ui_set_color)(void* ctx, const char* path, const char* id, const float rgba[4]) = nullptr;
    // Wind for foliage (0.9.13); a negative strength hands it back to the scene.
    void (*set_wind)(void* ctx, float x, float z, float strength, float gusts) = nullptr;
    // Bend grass away from a point within radius m, for seconds.
    void (*foliage_push)(void* ctx, const float pos[3], float radius, float seconds) = nullptr;
    // A prefab of the project placed in the running game (0.9.55; engine.spawn_prefab), turned by
    // `yaw` degrees; its first object, 0 when it cannot be read.
    uint32_t (*spawn_prefab)(void* ctx, const char* prefab, const float pos[3], float yaw) = nullptr;
    // The game goes on in another scene of the project (0.9.55; engine.open_scene), with the player's
    // gameplay components and the world flags; they appear at the object named `beside`, if one is given.
    bool (*open_scene)(void* ctx, const char* scene, const char* beside) = nullptr;
    // From now on (or no longer) the entity's collider reports what it touches (0.9.55; engine.contacts),
    // as the events contact.begin and contact.end about it: instigator the other object, value the speed
    // in m/s, event_segment the place and one metre along the normal.
    bool (*watch_contacts)(void* ctx, uint32_t e, bool on) = nullptr;
    // On a large map colliders far from the player come while the game runs: are all of them
    // there within radius m of a point (at any height)? Until then raycast goes through what
    // is missing. Always true once everything is there. (A script asks engine.place_ready first.)
    bool (*place_ready)(void* ctx, const float pos[3], float radius) = nullptr;

    // ---- any setting of a component, by name (engine.properties) ----
    // "Light.Intensity", "Health.current": what it is (1 number, 2 yes/no, 3 vector, 4 colour, 5 text),
    // 0 when the object has none. set_property: a text in `text`, anything else in `value`.
    int  (*get_property)(void* ctx, uint32_t e, const char* property, float out[4], char* text, int text_size) = nullptr;
    bool (*set_property)(void* ctx, uint32_t e, const char* property, const float value[4], const char* text) = nullptr;

    // Quests, recipes, shops, money (0.9.63; engine.goods): the project's .quest, .recipe and .shop files by id.
    // Begins a quest; false: there is none, it is under way or done, or another has to be done before.
    bool (*start_quest)(void* ctx, uint32_t e, const char* quest) = nullptr;
    bool (*drop_quest)(void* ctx, uint32_t e, const char* quest) = nullptr;
    // 0 not begun, 1 under way, 2 done.
    int  (*quest_state)(void* ctx, uint32_t e, const char* quest) = nullptr;
    // False: something is missing, or there is no room for what it makes.
    bool (*craft_item)(void* ctx, uint32_t e, const char* recipe) = nullptr;
    // Buys so many of an item from an object with a Vendor (a count below 0 sells them to it).
    bool (*trade)(void* ctx, uint32_t e, uint32_t vendor, const char* item, int count) = nullptr;
    // Money is an attribute ("Gold", or another one). change_money: false when there is not enough to take.
    float (*money)(void* ctx, uint32_t e, const char* currency) = nullptr;
    bool (*change_money)(void* ctx, uint32_t e, float amount, const char* currency) = nullptr;
    // Opens the screen of a shop or a crafting station, as using it does (0: closes it).
    bool (*deal_with)(void* ctx, uint32_t e, uint32_t other) = nullptr;

    // Building (0.9.64; engine.building): the project's .building files by id. It is paid for from the bag of `e`, and
    // stands within its reach where there is room: the object, or 0. take_down gives back what it says and what lay in it.
    uint32_t (*build)(void* ctx, uint32_t e, const char* building, const float pos[3], float yaw) = nullptr;
    bool (*take_down)(void* ctx, uint32_t e, uint32_t building) = nullptr;

    // Vehicles and races (0.9.65; engine.vehicles). Vehicle 0: gets out. vehicle_speed is in m/s, backwards below 0; e may
    // be the vehicle or its driver. A race: gates are the objects with a Race Gate; no track: gives it up. race_state:
    // 0 none, 1 under way, 2 finished; lap from 1, gate the next one's number in the order, time in seconds (each may be null).
    bool (*enter_vehicle)(void* ctx, uint32_t e, uint32_t vehicle) = nullptr;
    float (*vehicle_speed)(void* ctx, uint32_t e) = nullptr;
    bool (*start_race)(void* ctx, uint32_t e, const char* track) = nullptr;
    int (*race_state)(void* ctx, uint32_t e, int* lap, int* gate, float* time, float* best_lap) = nullptr;

    // Factions (0.9.66; engine.factions). standing: 0 enemies, 1 neutral, 2 friends, by team, faction and reputation.
    // set_faction "": none. set_factions says what two factions are to each other until the game ends.
    int (*standing)(void* ctx, uint32_t e, uint32_t other) = nullptr;
    bool (*set_faction)(void* ctx, uint32_t e, const char* faction) = nullptr;
    bool (*set_factions)(void* ctx, const char* a, const char* b, int standing) = nullptr;
    float (*reputation)(void* ctx, uint32_t e, const char* faction) = nullptr;
    void (*change_reputation)(void* ctx, uint32_t e, const char* faction, float points) = nullptr;

    // Players among themselves (0.9.66; engine.social). Leaderboards: submit_score gives the place (0: not among them);
    // with e a player it counts for their name, else for the object's. get_score by place, from 1.
    int   (*submit_score)(void* ctx, const char* board, uint32_t e, float value) = nullptr;
    bool  (*get_score)(void* ctx, const char* board, int place, char* name, int size, float* value) = nullptr;
    // A line in the chat from the game; to 0: everybody.
    void  (*chat_message)(void* ctx, uint32_t to, const char* text) = nullptr;
    bool  (*player_name)(void* ctx, uint32_t e, char* out, int size) = nullptr;
    // What the player screen's buttons do: "party_invite", "guild_found", "say" ... `arg`: the other player's entity as a number, or a text.
    bool  (*social)(void* ctx, uint32_t e, const char* what, const char* arg) = nullptr;
    // What stands in a text field (or a label) of a shown UI document.
    bool  (*ui_text)(void* ctx, const char* path, const char* id, char* out, int size) = nullptr;

    // Dialogue (0.9.67; engine.dialogue): the project's .dialogue files by id. dialogue "": what `other` has to say (Talker).
    bool  (*start_talk)(void* ctx, uint32_t e, uint32_t other, const char* dialogue) = nullptr;
    void  (*end_talk)(void* ctx, uint32_t e) = nullptr;
    // Where a talk of `e` is: "farmer.hello", the dialogue and the line. False: they do not talk.
    bool  (*talk_line)(void* ctx, uint32_t e, char* out, int size) = nullptr;
    // The map and the notices (0.9.67; engine.map). icon: a picture of the project, "" a dot.
    bool  (*map_marker)(void* ctx, uint32_t e, const char* name, const char* icon, float r, float g, float b) = nullptr;
    void  (*map_unmark)(void* ctx, uint32_t e) = nullptr;
    void  (*show_notice)(void* ctx, const char* text, const char* icon) = nullptr;
    // What an agent does when (0.9.67; engine.behavior): a behavior of the project, "" the one every agent has.
    bool  (*agent_behave)(void* ctx, uint32_t e, const char* behavior) = nullptr;
    int   (*agent_step)(void* ctx, uint32_t e, char* out, int size) = nullptr;    // the step it is at
    // Cutscenes (0.9.68; engine.cutscene): a .seq file of the project, seen by everybody in an online game.
    bool  (*play_cutscene)(void* ctx, const char* path) = nullptr;
    void  (*skip_cutscene)(void* ctx) = nullptr;
    bool  (*cutscene_plays)(void* ctx) = nullptr;
    // Windows, menus, Inspector sections and importers of an editor extension (0.9.71; docs/systems/EXTENSIONS.md). Registered in
    // on_start; `token` names the function of the script that draws the window, runs the entry, or reads the file.
    void (*register_panel)(void* ctx, const char* title, const char* token) = nullptr;
    void (*register_menu)(void* ctx, const char* path, const char* token) = nullptr;    // "Level/Count lamps": an entry in the menu Extensions
    void (*register_section)(void* ctx, const char* component, const char* title, const char* token) = nullptr;    // "Light"; "" for every object
    void (*register_importer)(void* ctx, const char* endings, const char* token) = nullptr;    // ".csv .tsv": files dropped on the editor
    int (*import_source)(void* ctx, char* out, int size) = nullptr;    // the file that is being imported
    int (*read_file)(void* ctx, const char* path, char* out, int size) = nullptr;    // its length, -1: cannot be read. In the project, or the one that is imported
    bool (*write_file)(void* ctx, const char* path, const char* text, int length) = nullptr;    // in the project only
    void (*rename_entity)(void* ctx, uint32_t e, const char* name) = nullptr;
    // The parts of a window, in the order they are called; only in a function that draws. True: clicked, or changed.
    void (*panel_text)(void* ctx, const char* text, const char* style) = nullptr;    // "", "title", "quiet", "warning"
    bool (*panel_button)(void* ctx, const char* label) = nullptr;
    bool (*panel_checkbox)(void* ctx, const char* label, bool* value) = nullptr;
    bool (*panel_number)(void* ctx, const char* label, float* value, float lowest, float highest) = nullptr;    // both 0: any number
    bool (*panel_whole)(void* ctx, const char* label, int* value, int lowest, int highest) = nullptr;
    bool (*panel_input)(void* ctx, const char* label, char* text, int size) = nullptr;
    bool (*panel_color)(void* ctx, const char* label, float rgb[3]) = nullptr;
    bool (*panel_choice)(void* ctx, const char* label, int* index, const char* lines) = nullptr;    // one line of `lines` for each
    bool (*panel_list)(void* ctx, const char* label, int* index, const char* lines, int shown) = nullptr;    // so many lines high
    bool (*panel_fold)(void* ctx, const char* label) = nullptr;    // true while it is open
    void (*panel_same_line)(void* ctx) = nullptr;    // the next part beside the last one
    void (*panel_line)(void* ctx) = nullptr;
    void (*panel_hint)(void* ctx, const char* text) = nullptr;    // what the last part says when the mouse is on it

};

}  // namespace schizo::editor
