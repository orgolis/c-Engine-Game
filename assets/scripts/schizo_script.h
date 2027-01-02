#pragma once

// ============================================================
// Project Schizo — native C++ script SDK (Stage 12)
// ============================================================
//
// Write a .cpp in the project's assets/scripts, implement one or both hooks,
// attach the file to an entity via Inspector -> Add Component -> Script. The
// editor compiles it with g++ into a DLL, loads it live, and recompiles +
// reloads whenever you save the file during Play. The project needs no copy of
// this header: the engine's own is found.
//
//   #include "schizo_script.h"
//   SCHIZO_SCRIPT void on_start(const SchizoScriptApi* api, unsigned entity) { ... }
//   SCHIZO_SCRIPT void on_update(const SchizoScriptApi* api, unsigned entity, float dt) { ... }
//
// What a saved game should keep of the script, both optional:
//
//   SCHIZO_SCRIPT int  on_save(const SchizoScriptApi* api, unsigned entity, char* out, int size) { return snprintf(out, size, "%d", coins); }
//   SCHIZO_SCRIPT void on_load(const SchizoScriptApi* api, unsigned entity, const char* text) { coins = atoi(text); }
//
// on_save says how long its text is, like snprintf, and is asked again when it was cut off.
// on_load comes after on_start. Do not keep entity ids: they are others after loading.
//
// The api table is the same surface Python scripts see. Entities are scene
// ids (0 = invalid); rotations are world-space Euler degrees. Physics entries
// only act during Play. NOTE: native scripts run in-process — a crash in your
// script crashes the editor. Keep your file-scope state simple: it is REPLACED
// on every hot reload (the DLL is swapped).
//
// This struct MUST stay binary-identical to editor/include/script_api.h —
// the editor build static_asserts the layouts against each other.

extern "C" {

typedef struct SchizoScriptApi {
    void*  ctx;
    float  dt;      // seconds since last frame
    double time;    // seconds since Play started

    void (*log)(void* ctx, const char* msg);

    unsigned (*find_entity)(void* ctx, const char* name);
    bool (*get_position)(void* ctx, unsigned e, float out[3]);
    void (*set_position)(void* ctx, unsigned e, const float p[3]);
    bool (*get_rotation_euler)(void* ctx, unsigned e, float out_deg[3]);
    void (*set_rotation_euler)(void* ctx, unsigned e, const float deg[3]);
    bool (*get_scale)(void* ctx, unsigned e, float out[3]);
    void (*set_scale)(void* ctx, unsigned e, const float s[3]);

    bool (*key_down)(void* ctx, int glfw_key);
    bool (*mouse_down)(void* ctx, int button);
    void (*mouse_delta)(void* ctx, float out[2]);

    unsigned (*spawn_primitive)(void* ctx, int shape, const float pos[3],
                                float size, const float rgba[4], int dynamic);
    void (*destroy_entity)(void* ctx, unsigned e);

    void (*set_velocity)(void* ctx, unsigned e, const float v[3]);
    void (*add_impulse)(void* ctx, unsigned e, const float i[3]);
    bool (*raycast)(void* ctx, const float origin[3], const float dir[3],
                    float max_dist, float out_pos[3], unsigned* out_entity);

    void (*set_color)(void* ctx, unsigned e, const float rgba[4]);
    void (*set_emissive)(void* ctx, unsigned e, const float rgb[3], float intensity);

    void (*audio_play)(void* ctx, unsigned e);
    void (*audio_stop)(void* ctx, unsigned e);

    /* ---- gameplay (G0-G4); appended at the end so the ABI prefix is stable ---- */
    float (*get_attribute)(void* ctx, unsigned e, const char* name);
    void  (*set_attribute)(void* ctx, unsigned e, const char* name, float value);
    void  (*adjust_attribute)(void* ctx, unsigned e, const char* name, float delta);
    bool  (*has_tag)(void* ctx, unsigned e, const char* tag);
    void  (*add_tag)(void* ctx, unsigned e, const char* tag);
    void  (*remove_tag)(void* ctx, unsigned e, const char* tag);
    float (*apply_damage)(void* ctx, unsigned e, float amount, const char* type);
    void  (*apply_heal)(void* ctx, unsigned e, const char* attribute, float amount);
    bool  (*activate_ability)(void* ctx, unsigned e, int index, unsigned target);
    void  (*grant_xp)(void* ctx, unsigned e, float amount);
    int   (*get_level)(void* ctx, unsigned e);
    bool  (*unlock_skill)(void* ctx, unsigned e, const char* node_id);
    bool  (*send_state_event)(void* ctx, unsigned e, const char* event);
    bool  (*in_state)(void* ctx, unsigned e, const char* state);
    int   (*add_item)(void* ctx, unsigned e, const char* def_id, int qty);
    int   (*item_count)(void* ctx, unsigned e, const char* def_id);
    bool  (*equip_item)(void* ctx, unsigned e, const char* def_id);
    bool  (*use_item)(void* ctx, unsigned e, const char* def_id);
    bool  (*interact)(void* ctx, unsigned e);   /* G7: use the nearest interactable in range */
    bool  (*fire_weapon)(void* ctx, unsigned e);   /* G12: fire the entity's Weapon */
    bool  (*reload_weapon)(void* ctx, unsigned e); /* G12: reload the entity's Weapon */
    void  (*drive)(void* ctx, unsigned e, float throttle, float steer, int brake, int boost); /* G13 */
    bool  (*toggle_flashlight)(void* ctx, unsigned e);   /* G15: toggle the entity's Flashlight */
    /* Script public parameters (Stage 12 script fields) — read a value the
       Inspector authored for this entity's @param, else the given default. */
    float (*get_param_float)(void* ctx, unsigned e, const char* name, float def);
    int   (*get_param_int)(void* ctx, unsigned e, const char* name, int def);
    bool  (*get_param_bool)(void* ctx, unsigned e, const char* name, int def);
    int   (*get_param_string)(void* ctx, unsigned e, const char* name,
                              char* out, int out_size, const char* def);
    /* world flags + events (shared with the scene logic graph) */
    int   (*get_flag)(void* ctx, const char* key);
    void  (*set_flag)(void* ctx, const char* key, int value);
    void  (*emit_event)(void* ctx, const char* name);
    /* spatial helpers */
    float (*distance)(void* ctx, unsigned a, unsigned b);
    void  (*translate)(void* ctx, unsigned e, const float delta[3]);
    bool  (*get_forward)(void* ctx, unsigned e, float out[3]);
    /* editor extensions (Phase 4.8) -- non-null ONLY for scripts loaded from
       the project's editor_scripts/ folder. A gameplay script sees null here.
       A command entry point is:
           SCHIZO_SCRIPT void my_command(const SchizoScriptApi* api) { ... }
       and is named to register_command as its token. */
    void (*register_command)(void* ctx, const char* title, const char* category,
                             const char* token);
    bool (*run_command)(void* ctx, const char* title);
    unsigned (*selected_entity)(void* ctx);
    void     (*select_entity)(void* ctx, unsigned e);
    int      (*entity_count)(void* ctx);
    unsigned (*entity_at)(void* ctx, int index);
    int      (*entity_name)(void* ctx, unsigned e, char* out, int out_size);
    void     (*set_status)(void* ctx, const char* msg);
    /* Gameplay events published since the previous frame (trigger enter/exit,
       damage, pickups ...). Entity ids are 0 when the event names none. */
    int      (*event_count)(void* ctx);
    bool     (*event_get)(void* ctx, int index, char* name_out, int name_size,
                          unsigned* instigator, unsigned* target, float* value,
                          char* param_out, int param_size);
    /* The biome an entity stands in (-1 and "" where none), and its weight. */
    int      (*biome_at)(void* ctx, unsigned e, char* name_out, int name_size, float* weight);
    /* Save the game to a slot (saves/<slot>.sav), or load one. Play only. */
    bool     (*save_game)(void* ctx, const char* slot);
    bool     (*load_game)(void* ctx, const char* slot);
    /* Text across the game view for some seconds. */
    void     (*show_message)(void* ctx, const char* text, float seconds);
    /* The project's UI documents (.ui files); a click is the gameplay event
       "ui.click" with the button's id. Pause the game; quit. */
    bool     (*ui_show)(void* ctx, const char* path);
    void     (*ui_hide)(void* ctx, const char* path);
    bool     (*ui_set_text)(void* ctx, const char* path, const char* id, const char* text);
    bool     (*ui_shown)(void* ctx, const char* path);
    void     (*set_game_paused)(void* ctx, bool paused);
    void     (*quit_game)(void* ctx);
    /* Controls by action (move_forward, fire, ability_1, ...) and settings by
       name (quality, fov, mouse_sensitivity, ...). */
    bool     (*action_down)(void* ctx, const char* action);
    void     (*rebind_action)(void* ctx, const char* action);
    void     (*reset_controls)(void* ctx);
    int      (*key_for_action)(void* ctx, const char* action, char* out, int out_size);
    bool     (*set_setting)(void* ctx, const char* name, const char* value);
    int      (*get_setting)(void* ctx, const char* name, char* out, int out_size);
    int      (*next_setting)(void* ctx, const char* name, char* out, int out_size);
    /* Skill trees from project data; inventory screens. */
    bool     (*set_skill_tree)(void* ctx, unsigned e, const char* tree);
    void     (*add_skill_points)(void* ctx, unsigned e, int points);
    int      (*skill_state)(void* ctx, unsigned e, const char* skill);
    int      (*skill_points)(void* ctx, unsigned e);
    int      (*ui_selected)(void* ctx, const char* path, const char* id);
    bool     (*item_in_slot)(void* ctx, unsigned e, int index, char* id_out, int id_size, char* name_out, int name_size,
                             int* count);
    /* Guns carried, gear worn. */
    bool     (*give_weapon)(void* ctx, unsigned e, const char* weapon);
    bool     (*select_weapon)(void* ctx, unsigned e, int index);
    int      (*current_weapon)(void* ctx, unsigned e, char* id_out, int id_size);
    bool     (*unequip_item)(void* ctx, unsigned e, const char* slot);
    bool     (*equipped_item)(void* ctx, unsigned e, const char* slot, char* id_out, int id_size, char* name_out,
                              int name_size);
    /* Weapon slots: a gun into the bag, out of it into a slot (-1: the first
       empty one), how many can be carried (0: any number), what is in one. */
    bool     (*stow_weapon)(void* ctx, unsigned e, int index);
    bool     (*equip_weapon)(void* ctx, unsigned e, const char* weapon, int slot);
    void     (*set_weapon_slots)(void* ctx, unsigned e, int count);
    bool     (*weapon_in_slot)(void* ctx, unsigned e, int index, char* id_out, int id_size, char* name_out,
                               int name_size);
    /* Ability slots: a known ability (its place in the known list) into a bar slot. */
    bool     (*equip_ability)(void* ctx, unsigned e, int known_index, int slot);
    /* Named skeletal clips and animated attachment points. Appended ABI entries. */
    bool     (*play_animation)(void* ctx, unsigned e, const char* clip, bool loop,
                               float speed, float blend, bool restart);
    bool     (*bone_position)(void* ctx, unsigned e, const char* bone, float out[3]);
    /* 0.8.53: named project VFX, frame-local environment, additive bone pose,
       and non-colliding visual meshes. Probe engine.encounter_api before use. */
    bool     (*spawn_effect)(void* ctx, const char* effect, const float pos[3], const float dir[3], float scale, float reach);
    void     (*set_environment)(void* ctx, float darkness, float whiteout);
    bool     (*set_bone_rotation)(void* ctx, unsigned e, const char* bone, const float degrees[3]);
    unsigned (*spawn_mesh)(void* ctx, const char* path, const float pos[3], float scale);
    /* 0.8.53: query engine.combat_api before accessing this appended field. */
    bool (*set_damage_receiver)(void* ctx, unsigned part, unsigned owner, float multiplier);
    /* 0.8.57 (query engine.animation_events): a point of a skinned model, in the
       model's own space as modelled, carried by `bone` as it is posed now, in the
       world. Clip events arrive as gameplay events "anim.<name>" (instigator: the
       entity; param: the clip). */
    bool (*bone_point)(void* ctx, unsigned e, const char* bone, const float model_point[3], float out[3]);
    /* 0.8.61 (query engine.animation_graph): a skinned character's animation graph.
       play_montage: a one-shot clip over its layers on a slot ("upper", "full", or
       its graph's own), in over blend_in, out at its end over blend_out (without a
       graph the whole body plays it). set_anim_param: a parameter by name (a bool 0
       or 1; a trigger fires when value > 0). anim_state: the state a layer is in
       (its name into out; -1 without a graph). */
    bool (*play_montage)(void* ctx, unsigned e, const char* clip, const char* slot, float rate, float blend_in, float blend_out);
    bool (*stop_montage)(void* ctx, unsigned e, const char* slot, float blend_out);
    bool (*set_anim_param)(void* ctx, unsigned e, const char* name, float value);
    int (*anim_state)(void* ctx, unsigned e, int layer, char* out, int out_size);
    /* 0.8.68 (query engine.statuses_perks): statuses (`status` blocks in .items):
       put stacks on (by: who put them on, 0 none; returns the stacks it has now),
       count, clear. Perks (`perk` blocks): give, take, ask. An ability by its id
       into a bar slot (from 0; known from then on; "" empties the slot -- 0.8.69),
       and the ability in a slot. */
    int  (*apply_status)(void* ctx, unsigned e, const char* status, int stacks, unsigned by);
    int  (*status_stacks)(void* ctx, unsigned e, const char* status);
    bool (*clear_status)(void* ctx, unsigned e, const char* status);
    bool (*add_perk)(void* ctx, unsigned e, const char* perk);
    bool (*remove_perk)(void* ctx, unsigned e, const char* perk);
    bool (*has_perk)(void* ctx, unsigned e, const char* perk);
    bool (*equip_ability_id)(void* ctx, unsigned e, const char* ability, int slot);
    int  (*ability_in_slot)(void* ctx, unsigned e, int slot, char* out, int out_size);
    /* 0.8.70 (query get_setting "engine.explosions" first): an explosion anywhere --
       damage to everyone within the radius (all of it at the centre, a quarter at the
       edge, as `by`'s: its kill), things thrown at `force` m/s at the centre, people
       near it knocked down, the camera shaken, `effect` shown ("": the built-in
       explosion); returns how many it hurt. A camera shake: 0..1, added to what
       shakes it now, settling by itself. */
    int  (*explode)(void* ctx, const float pos[3], float radius, float damage, float force, const char* effect, unsigned by);
    void (*shake_camera)(void* ctx, float strength);
    bool (*use_item_at)(void* ctx, unsigned e, int index);
    // Gameplay script support for spatial events, owned ability hits and tracked shields.
    bool (*event_segment)(void* ctx, int event, float start[3], float end[3]);
    unsigned (*combat_owner)(void* ctx, unsigned target);
    int (*nearby_combatants)(void* ctx, unsigned caster, const float center[3], float radius, bool allies, unsigned* out, int capacity);
    float (*apply_ability_hit)(void* ctx, unsigned caster, unsigned target, const char* ability, float scale);
    void (*report_shot_paths)(void* ctx, bool enabled);
    float (*status_shield)(void* ctx, unsigned bearer, const char* status);
    int (*status_info)(void*,unsigned,const char*,unsigned*,float*);
    void (*edit_status)(void*,unsigned,const char*,int,float,float);
    float (*attribute_max)(void*,unsigned,const char*);
    void (*recharge_energy)(void*,unsigned,const char*,float);
    float (*held_weapon_value)(void*,unsigned,const char*);
    void (*modify_weapon_rating)(void*,unsigned,const char*,int,float);
    void (*damage_poise)(void*,unsigned,unsigned,float);
    bool (*ability_label)(void*,const char*,const char*);
    unsigned (*camera_target)(void*,unsigned,float);
    void (*viewer_effect)(void*,unsigned,const char*,const float*,const float*,float,float);
    int (*event_prior_status)(void*,int,const char*);
    int (*gear_action)(void*,unsigned,const char*,int,const char*,char*,int);
    // Is the actor mid-attack? Writes the move id and {damage, poise}; returns 1 if so.
    int (*melee_attack)(void*,unsigned,char*,int,float*);
    // Recolour a shown UI element: a label's or button's text, a panel's fill (rgba 0..1).
    bool (*ui_set_color)(void* ctx, const char* path, const char* id, const float rgba[4]);
    // Wind for foliage (0.9.13): blowing toward (x, z), strength 0 still .. 3 a storm, gusts 0 .. 2.
    // A negative strength hands the wind back to the scene's atmosphere.
    void (*set_wind)(void* ctx, float x, float z, float strength, float gusts);
    // Bend grass away from a point (an explosion, a landing ship) within radius m, for seconds.
    void (*foliage_push)(void* ctx, const float pos[3], float radius, float seconds);
    // A prefab of the project ("assets/prefabs/crate.prefab") placed in the running game (0.9.55; query
    // engine.spawn_prefab first), turned by yaw degrees: with its scripts, its gameplay components and
    // its bodies. Its first object, 0 when it cannot be read. destroy_entity takes it away; Stop too.
    unsigned (*spawn_prefab)(void* ctx, const char* prefab, const float pos[3], float yaw);
    // The game goes on in another scene of the project, "level2" or "scenes/level2.scene" (0.9.55; query
    // engine.open_scene first). The player's health, inventory, quests ... and the world flags come along;
    // everything else is as the new scene says. beside: the object there at which the player appears
    // ("" where the scene has them). 0 without such a scene, and in an online game.
    bool     (*open_scene)(void* ctx, const char* scene, const char* beside);
    // From now on (or no longer) the entity's collider reports what it touches (0.9.55; query
    // engine.contacts first), as the events "contact.begin" and "contact.end" with it as their target:
    // instigator the other object (0 for one without gameplay), value how fast they came together in m/s;
    // event_segment gives the place and, one metre further, the direction away from the other thing.
    bool     (*watch_contacts)(void* ctx, unsigned e, bool on);
    // Are all colliders there within radius m of a point (at any height)? On a large map the far ones come while the game runs, and raycast goes through those that are missing. Query engine.place_ready first.
    bool (*place_ready)(void* ctx, const float pos[3], float radius);
    // Any setting of one of the entity's components by its name, "Light.Intensity" or "Health.current"
    // (0.9.55; query engine.properties first; the list is in the Inspector of the Get Property node).
    // Returns what it is: 1 a number, 2 yes or no (both in out[0]), 3 a vector, 4 a colour (rgba), 5 a
    // text (in text, at most text_size with its end); 0 when the entity has no such setting.
    int      (*get_property)(void* ctx, unsigned e, const char* property, float out[4], char* text, int text_size);
    // Sets one: a text through text, everything else through value (null for the one that is not meant).
    // Stop brings back what the scene says, as after everything a script does.
    bool     (*set_property)(void* ctx, unsigned e, const char* property, const float value[4], const char* text);

    // Quests, recipes, shops, money (0.9.63; engine.goods): the project's .quest, .recipe and .shop files by id.
    // Begins a quest; false: there is none, it is under way or done, or another has to be done before.
    bool (*start_quest)(void* ctx, unsigned e, const char* quest);
    bool (*drop_quest)(void* ctx, unsigned e, const char* quest);
    // 0 not begun, 1 under way, 2 done.
    int  (*quest_state)(void* ctx, unsigned e, const char* quest);
    // False: something is missing, or there is no room for what it makes.
    bool (*craft_item)(void* ctx, unsigned e, const char* recipe);
    // Buys so many of an item from an object with a Vendor (a count below 0 sells them to it).
    bool (*trade)(void* ctx, unsigned e, unsigned vendor, const char* item, int count);
    // Money is an attribute ("Gold", or another one). change_money: false when there is not enough to take.
    float (*money)(void* ctx, unsigned e, const char* currency);
    bool (*change_money)(void* ctx, unsigned e, float amount, const char* currency);
    // Opens the screen of a shop or a crafting station, as using it does (0: closes it).
    bool (*deal_with)(void* ctx, unsigned e, unsigned other);

    // Building (0.9.64; engine.building): the project's .building files by id. It is paid for from the bag of `e`, and
    // stands within its reach where there is room: the object, or 0. take_down gives back what it says and what lay in it.
    unsigned (*build)(void* ctx, unsigned e, const char* building, const float pos[3], float yaw);
    bool (*take_down)(void* ctx, unsigned e, unsigned building);

    // Vehicles and races (0.9.65; engine.vehicles). Vehicle 0: gets out. vehicle_speed is in m/s, backwards below 0; e may
    // be the vehicle or its driver. A race: gates are the objects with a Race Gate; no track: gives it up. race_state:
    // 0 none, 1 under way, 2 finished; lap from 1, gate the next one's number in the order, time in seconds (each may be null).
    bool (*enter_vehicle)(void* ctx, unsigned e, unsigned vehicle);
    float (*vehicle_speed)(void* ctx, unsigned e);
    bool (*start_race)(void* ctx, unsigned e, const char* track);
    int (*race_state)(void* ctx, unsigned e, int* lap, int* gate, float* time, float* best_lap);

    // Factions (0.9.66; engine.factions). standing: 0 enemies, 1 neutral, 2 friends, by team, faction and reputation.
    // set_faction "": none. set_factions says what two factions are to each other until the game ends.
    int (*standing)(void* ctx, unsigned e, unsigned other);
    bool (*set_faction)(void* ctx, unsigned e, const char* faction);
    bool (*set_factions)(void* ctx, const char* a, const char* b, int standing);
    float (*reputation)(void* ctx, unsigned e, const char* faction);
    void (*change_reputation)(void* ctx, unsigned e, const char* faction, float points);

    // Players among themselves (0.9.66; engine.social). Leaderboards: submit_score gives the place (0: not among them);
    // with e a player it counts for their name, else for the object's. get_score by place, from 1.
    int   (*submit_score)(void* ctx, const char* board, unsigned e, float value);
    bool  (*get_score)(void* ctx, const char* board, int place, char* name, int size, float* value);
    // A line in the chat from the game; to 0: everybody.
    void  (*chat_message)(void* ctx, unsigned to, const char* text);
    bool  (*player_name)(void* ctx, unsigned e, char* out, int size);
    // What the player screen's buttons do: "party_invite", "guild_found", "say" ... `arg`: the other player's entity as a number, or a text.
    bool  (*social)(void* ctx, unsigned e, const char* what, const char* arg);
    // What stands in a text field (or a label) of a shown UI document.
    bool  (*ui_text)(void* ctx, const char* path, const char* id, char* out, int size);

    // Dialogue (0.9.67; engine.dialogue): the project's .dialogue files by id. dialogue "": what `other` has to say (Talker).
    bool  (*start_talk)(void* ctx, unsigned e, unsigned other, const char* dialogue);
    void  (*end_talk)(void* ctx, unsigned e);
    // Where a talk of `e` is: "farmer.hello", the dialogue and the line. False: they do not talk.
    bool  (*talk_line)(void* ctx, unsigned e, char* out, int size);
    // The map and the notices (0.9.67; engine.map). icon: a picture of the project, "" a dot.
    bool  (*map_marker)(void* ctx, unsigned e, const char* name, const char* icon, float r, float g, float b);
    void  (*map_unmark)(void* ctx, unsigned e);
    void  (*show_notice)(void* ctx, const char* text, const char* icon);
    // What an agent does when (0.9.67; engine.behavior): a behavior of the project, "" the one every agent has.
    bool  (*agent_behave)(void* ctx, unsigned e, const char* behavior);
    int   (*agent_step)(void* ctx, unsigned e, char* out, int size);    // the step it is at
    // Cutscenes (0.9.68; engine.cutscene): a .seq file of the project, seen by everybody in an online game.
    bool  (*play_cutscene)(void* ctx, const char* path);
    void  (*skip_cutscene)(void* ctx);
    bool  (*cutscene_plays)(void* ctx);
    // Windows, menus, Inspector sections and importers of an editor extension (0.9.71; docs/systems/EXTENSIONS.md). Registered in
    // on_start; `token` names the function of the script that draws the window, runs the entry, or reads the file.
    void (*register_panel)(void* ctx, const char* title, const char* token);
    void (*register_menu)(void* ctx, const char* path, const char* token);    // "Level/Count lamps": an entry in the menu Extensions
    void (*register_section)(void* ctx, const char* component, const char* title, const char* token);    // "Light"; "" for every object
    void (*register_importer)(void* ctx, const char* endings, const char* token);    // ".csv .tsv": files dropped on the editor
    int (*import_source)(void* ctx, char* out, int size);    // the file that is being imported
    int (*read_file)(void* ctx, const char* path, char* out, int size);    // its length, -1: cannot be read. In the project, or the one that is imported
    bool (*write_file)(void* ctx, const char* path, const char* text, int length);    // in the project only
    void (*rename_entity)(void* ctx, unsigned e, const char* name);
    // The parts of a window, in the order they are called; only in a function that draws. True: clicked, or changed.
    void (*panel_text)(void* ctx, const char* text, const char* style);    // "", "title", "quiet", "warning"
    bool (*panel_button)(void* ctx, const char* label);
    bool (*panel_checkbox)(void* ctx, const char* label, bool* value);
    bool (*panel_number)(void* ctx, const char* label, float* value, float lowest, float highest);    // both 0: any number
    bool (*panel_whole)(void* ctx, const char* label, int* value, int lowest, int highest);
    bool (*panel_input)(void* ctx, const char* label, char* text, int size);
    bool (*panel_color)(void* ctx, const char* label, float rgb[3]);
    bool (*panel_choice)(void* ctx, const char* label, int* index, const char* lines);    // one line of `lines` for each
    bool (*panel_list)(void* ctx, const char* label, int* index, const char* lines, int shown);    // so many lines high
    bool (*panel_fold)(void* ctx, const char* label);    // true while it is open
    void (*panel_same_line)(void* ctx);    // the next part beside the last one
    void (*panel_line)(void* ctx);
    void (*panel_hint)(void* ctx, const char* text);    // what the last part says when the mouse is on it

} SchizoScriptApi;

}  // extern "C"

// Common GLFW key codes for key_down().
enum {
    SCHIZO_KEY_SPACE = 32,
    SCHIZO_KEY_A = 65, SCHIZO_KEY_D = 68, SCHIZO_KEY_E = 69, SCHIZO_KEY_F = 70,
    SCHIZO_KEY_G = 71, SCHIZO_KEY_Q = 81, SCHIZO_KEY_S = 83, SCHIZO_KEY_W = 87,
    SCHIZO_KEY_RIGHT = 262, SCHIZO_KEY_LEFT = 263, SCHIZO_KEY_DOWN = 264, SCHIZO_KEY_UP = 265,
    SCHIZO_KEY_LSHIFT = 340, SCHIZO_KEY_LCTRL = 341,
    SCHIZO_MOUSE_LEFT = 0, SCHIZO_MOUSE_RIGHT = 1, SCHIZO_MOUSE_MIDDLE = 2,
};

#if defined(_WIN32)
#define SCHIZO_SCRIPT extern "C" __declspec(dllexport)
#else
#define SCHIZO_SCRIPT extern "C" __attribute__((visibility("default")))
#endif
