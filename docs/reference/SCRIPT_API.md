# Script API reference

**Generated** by `gws docs` from `assets/scripts/schizo_script.h` — do not edit by hand.

One shared C table is exposed identically to all three scripting backends (Python, C++ and C#),
so every verb below is callable from any of them. The table is the contract: its layout is
static_asserted, and adding a verb once exposes it everywhere.

**204 verbs** exposed.

| signature | notes |
|---|---|
| `void (*log)(void* ctx, const char* msg)` |  |
| `unsigned (*find_entity)(void* ctx, const char* name)` |  |
| `bool (*get_position)(void* ctx, unsigned e, float out[3])` |  |
| `void (*set_position)(void* ctx, unsigned e, const float p[3])` |  |
| `bool (*get_rotation_euler)(void* ctx, unsigned e, float out_deg[3])` |  |
| `void (*set_rotation_euler)(void* ctx, unsigned e, const float deg[3])` |  |
| `bool (*get_scale)(void* ctx, unsigned e, float out[3])` |  |
| `void (*set_scale)(void* ctx, unsigned e, const float s[3])` |  |
| `bool (*key_down)(void* ctx, int glfw_key)` |  |
| `bool (*mouse_down)(void* ctx, int button)` |  |
| `void (*mouse_delta)(void* ctx, float out[2])` |  |
| `unsigned (*spawn_primitive)(void* ctx, int shape, const float pos[3],` |  |
| `void (*destroy_entity)(void* ctx, unsigned e)` |  |
| `void (*set_velocity)(void* ctx, unsigned e, const float v[3])` |  |
| `void (*add_impulse)(void* ctx, unsigned e, const float i[3])` |  |
| `bool (*raycast)(void* ctx, const float origin[3], const float dir[3],` |  |
| `void (*set_color)(void* ctx, unsigned e, const float rgba[4])` |  |
| `void (*set_emissive)(void* ctx, unsigned e, const float rgb[3], float intensity)` |  |
| `void (*audio_play)(void* ctx, unsigned e)` |  |
| `void (*audio_stop)(void* ctx, unsigned e)` |  |
| `float (*get_attribute)(void* ctx, unsigned e, const char* name)` |  |
| `void  (*set_attribute)(void* ctx, unsigned e, const char* name, float value)` |  |
| `void  (*adjust_attribute)(void* ctx, unsigned e, const char* name, float delta)` |  |
| `bool  (*has_tag)(void* ctx, unsigned e, const char* tag)` |  |
| `void  (*add_tag)(void* ctx, unsigned e, const char* tag)` |  |
| `void  (*remove_tag)(void* ctx, unsigned e, const char* tag)` |  |
| `float (*apply_damage)(void* ctx, unsigned e, float amount, const char* type)` |  |
| `void  (*apply_heal)(void* ctx, unsigned e, const char* attribute, float amount)` |  |
| `bool  (*activate_ability)(void* ctx, unsigned e, int index, unsigned target)` |  |
| `void  (*grant_xp)(void* ctx, unsigned e, float amount)` |  |
| `int   (*get_level)(void* ctx, unsigned e)` |  |
| `bool  (*unlock_skill)(void* ctx, unsigned e, const char* node_id)` |  |
| `bool  (*send_state_event)(void* ctx, unsigned e, const char* event)` |  |
| `bool  (*in_state)(void* ctx, unsigned e, const char* state)` |  |
| `int   (*add_item)(void* ctx, unsigned e, const char* def_id, int qty)` |  |
| `int   (*item_count)(void* ctx, unsigned e, const char* def_id)` |  |
| `bool  (*equip_item)(void* ctx, unsigned e, const char* def_id)` |  |
| `bool  (*use_item)(void* ctx, unsigned e, const char* def_id)` |  |
| `bool  (*interact)(void* ctx, unsigned e);   /* G7: use the nearest interactable in range */` |  |
| `bool  (*fire_weapon)(void* ctx, unsigned e);   /* G12: fire the entity's Weapon */` |  |
| `bool  (*reload_weapon)(void* ctx, unsigned e); /* G12: reload the entity's Weapon */` |  |
| `void  (*drive)(void* ctx, unsigned e, float throttle, float steer, int brake, int boost); /* G13 */` |  |
| `bool  (*toggle_flashlight)(void* ctx, unsigned e);   /* G15: toggle the entity's Flashlight */` |  |
| `float (*get_param_float)(void* ctx, unsigned e, const char* name, float def)` |  |
| `int   (*get_param_int)(void* ctx, unsigned e, const char* name, int def)` |  |
| `bool  (*get_param_bool)(void* ctx, unsigned e, const char* name, int def)` |  |
| `int   (*get_param_string)(void* ctx, unsigned e, const char* name,` |  |
| `int   (*get_flag)(void* ctx, const char* key)` |  |
| `void  (*set_flag)(void* ctx, const char* key, int value)` |  |
| `void  (*emit_event)(void* ctx, const char* name)` |  |
| `float (*distance)(void* ctx, unsigned a, unsigned b)` |  |
| `void  (*translate)(void* ctx, unsigned e, const float delta[3])` |  |
| `bool  (*get_forward)(void* ctx, unsigned e, float out[3])` |  |
| `void (*register_command)(void* ctx, const char* title, const char* category,` |  |
| `bool (*run_command)(void* ctx, const char* title)` |  |
| `unsigned (*selected_entity)(void* ctx)` |  |
| `void     (*select_entity)(void* ctx, unsigned e)` |  |
| `int      (*entity_count)(void* ctx)` |  |
| `unsigned (*entity_at)(void* ctx, int index)` |  |
| `int      (*entity_name)(void* ctx, unsigned e, char* out, int out_size)` |  |
| `void     (*set_status)(void* ctx, const char* msg)` |  |
| `int      (*event_count)(void* ctx)` |  |
| `bool     (*event_get)(void* ctx, int index, char* name_out, int name_size,` |  |
| `int      (*biome_at)(void* ctx, unsigned e, char* name_out, int name_size, float* weight)` |  |
| `bool     (*save_game)(void* ctx, const char* slot)` |  |
| `bool     (*load_game)(void* ctx, const char* slot)` |  |
| `void     (*show_message)(void* ctx, const char* text, float seconds)` |  |
| `bool     (*ui_show)(void* ctx, const char* path)` |  |
| `void     (*ui_hide)(void* ctx, const char* path)` |  |
| `bool     (*ui_set_text)(void* ctx, const char* path, const char* id, const char* text)` |  |
| `bool     (*ui_shown)(void* ctx, const char* path)` |  |
| `void     (*set_game_paused)(void* ctx, bool paused)` |  |
| `void     (*quit_game)(void* ctx)` |  |
| `bool     (*action_down)(void* ctx, const char* action)` |  |
| `void     (*rebind_action)(void* ctx, const char* action)` |  |
| `void     (*reset_controls)(void* ctx)` |  |
| `int      (*key_for_action)(void* ctx, const char* action, char* out, int out_size)` |  |
| `bool     (*set_setting)(void* ctx, const char* name, const char* value)` |  |
| `int      (*get_setting)(void* ctx, const char* name, char* out, int out_size)` |  |
| `int      (*next_setting)(void* ctx, const char* name, char* out, int out_size)` |  |
| `bool     (*set_skill_tree)(void* ctx, unsigned e, const char* tree)` |  |
| `void     (*add_skill_points)(void* ctx, unsigned e, int points)` |  |
| `int      (*skill_state)(void* ctx, unsigned e, const char* skill)` |  |
| `int      (*skill_points)(void* ctx, unsigned e)` |  |
| `int      (*ui_selected)(void* ctx, const char* path, const char* id)` |  |
| `bool     (*item_in_slot)(void* ctx, unsigned e, int index, char* id_out, int id_size, char* name_out, int name_size,` |  |
| `bool     (*give_weapon)(void* ctx, unsigned e, const char* weapon)` |  |
| `bool     (*select_weapon)(void* ctx, unsigned e, int index)` |  |
| `int      (*current_weapon)(void* ctx, unsigned e, char* id_out, int id_size)` |  |
| `bool     (*unequip_item)(void* ctx, unsigned e, const char* slot)` |  |
| `bool     (*equipped_item)(void* ctx, unsigned e, const char* slot, char* id_out, int id_size, char* name_out,` |  |
| `bool     (*stow_weapon)(void* ctx, unsigned e, int index)` |  |
| `bool     (*equip_weapon)(void* ctx, unsigned e, const char* weapon, int slot)` |  |
| `void     (*set_weapon_slots)(void* ctx, unsigned e, int count)` |  |
| `bool     (*weapon_in_slot)(void* ctx, unsigned e, int index, char* id_out, int id_size, char* name_out,` |  |
| `bool     (*equip_ability)(void* ctx, unsigned e, int known_index, int slot)` |  |
| `bool     (*play_animation)(void* ctx, unsigned e, const char* clip, bool loop,` |  |
| `bool     (*bone_position)(void* ctx, unsigned e, const char* bone, float out[3])` |  |
| `bool     (*spawn_effect)(void* ctx, const char* effect, const float pos[3], const float dir[3], float scale, float reach)` |  |
| `void     (*set_environment)(void* ctx, float darkness, float whiteout)` |  |
| `bool     (*set_bone_rotation)(void* ctx, unsigned e, const char* bone, const float degrees[3])` |  |
| `unsigned (*spawn_mesh)(void* ctx, const char* path, const float pos[3], float scale)` |  |
| `bool (*set_damage_receiver)(void* ctx, unsigned part, unsigned owner, float multiplier)` |  |
| `bool (*bone_point)(void* ctx, unsigned e, const char* bone, const float model_point[3], float out[3])` |  |
| `bool (*play_montage)(void* ctx, unsigned e, const char* clip, const char* slot, float rate, float blend_in, float blend_out)` |  |
| `bool (*stop_montage)(void* ctx, unsigned e, const char* slot, float blend_out)` |  |
| `bool (*set_anim_param)(void* ctx, unsigned e, const char* name, float value)` |  |
| `int (*anim_state)(void* ctx, unsigned e, int layer, char* out, int out_size)` |  |
| `int  (*apply_status)(void* ctx, unsigned e, const char* status, int stacks, unsigned by)` |  |
| `int  (*status_stacks)(void* ctx, unsigned e, const char* status)` |  |
| `bool (*clear_status)(void* ctx, unsigned e, const char* status)` |  |
| `bool (*add_perk)(void* ctx, unsigned e, const char* perk)` |  |
| `bool (*remove_perk)(void* ctx, unsigned e, const char* perk)` |  |
| `bool (*has_perk)(void* ctx, unsigned e, const char* perk)` |  |
| `bool (*equip_ability_id)(void* ctx, unsigned e, const char* ability, int slot)` |  |
| `int  (*ability_in_slot)(void* ctx, unsigned e, int slot, char* out, int out_size)` |  |
| `int  (*explode)(void* ctx, const float pos[3], float radius, float damage, float force, const char* effect, unsigned by)` |  |
| `void (*shake_camera)(void* ctx, float strength)` |  |
| `bool (*use_item_at)(void* ctx, unsigned e, int index)` |  |
| `bool (*event_segment)(void* ctx, int event, float start[3], float end[3])` | Gameplay script support for spatial events, owned ability hits and tracked shields. |
| `unsigned (*combat_owner)(void* ctx, unsigned target)` |  |
| `int (*nearby_combatants)(void* ctx, unsigned caster, const float center[3], float radius, bool allies, unsigned* out, int capacity)` |  |
| `float (*apply_ability_hit)(void* ctx, unsigned caster, unsigned target, const char* ability, float scale)` |  |
| `void (*report_shot_paths)(void* ctx, bool enabled)` |  |
| `float (*status_shield)(void* ctx, unsigned bearer, const char* status)` |  |
| `int (*status_info)(void*,unsigned,const char*,unsigned*,float*)` |  |
| `void (*edit_status)(void*,unsigned,const char*,int,float,float)` |  |
| `float (*attribute_max)(void*,unsigned,const char*)` |  |
| `void (*recharge_energy)(void*,unsigned,const char*,float)` |  |
| `float (*held_weapon_value)(void*,unsigned,const char*)` |  |
| `void (*modify_weapon_rating)(void*,unsigned,const char*,int,float)` |  |
| `void (*damage_poise)(void*,unsigned,unsigned,float)` |  |
| `bool (*ability_label)(void*,const char*,const char*)` |  |
| `unsigned (*camera_target)(void*,unsigned,float)` |  |
| `void (*viewer_effect)(void*,unsigned,const char*,const float*,const float*,float,float)` |  |
| `int (*event_prior_status)(void*,int,const char*)` |  |
| `int (*gear_action)(void*,unsigned,const char*,int,const char*,char*,int)` |  |
| `int (*melee_attack)(void*,unsigned,char*,int,float*)` | Is the actor mid-attack? Writes the move id and {damage, poise}; returns 1 if so. |
| `bool (*ui_set_color)(void* ctx, const char* path, const char* id, const float rgba[4])` | Recolour a shown UI element: a label's or button's text, a panel's fill (rgba 0..1). |
| `void (*set_wind)(void* ctx, float x, float z, float strength, float gusts)` | A negative strength hands the wind back to the scene's atmosphere. |
| `void (*foliage_push)(void* ctx, const float pos[3], float radius, float seconds)` | Bend grass away from a point (an explosion, a landing ship) within radius m, for seconds. |
| `unsigned (*spawn_prefab)(void* ctx, const char* prefab, const float pos[3], float yaw)` | its bodies. Its first object, 0 when it cannot be read. destroy_entity takes it away; Stop too. |
| `bool     (*open_scene)(void* ctx, const char* scene, const char* beside)` | ("" where the scene has them). 0 without such a scene, and in an online game. |
| `bool     (*watch_contacts)(void* ctx, unsigned e, bool on)` | event_segment gives the place and, one metre further, the direction away from the other thing. |
| `bool (*place_ready)(void* ctx, const float pos[3], float radius)` | Are all colliders there within radius m of a point (at any height)? On a large map the far ones come while the game runs, and raycast goes through those that are missing. Query engine.place_ready first. |
| `int      (*get_property)(void* ctx, unsigned e, const char* property, float out[4], char* text, int text_size)` | text (in text, at most text_size with its end); 0 when the entity has no such setting. |
| `bool     (*set_property)(void* ctx, unsigned e, const char* property, const float value[4], const char* text)` | Stop brings back what the scene says, as after everything a script does. |
| `bool (*start_quest)(void* ctx, unsigned e, const char* quest)` | Begins a quest; false: there is none, it is under way or done, or another has to be done before. |
| `bool (*drop_quest)(void* ctx, unsigned e, const char* quest)` |  |
| `int  (*quest_state)(void* ctx, unsigned e, const char* quest)` | 0 not begun, 1 under way, 2 done. |
| `bool (*craft_item)(void* ctx, unsigned e, const char* recipe)` | False: something is missing, or there is no room for what it makes. |
| `bool (*trade)(void* ctx, unsigned e, unsigned vendor, const char* item, int count)` | Buys so many of an item from an object with a Vendor (a count below 0 sells them to it). |
| `float (*money)(void* ctx, unsigned e, const char* currency)` | Money is an attribute ("Gold", or another one). change_money: false when there is not enough to take. |
| `bool (*change_money)(void* ctx, unsigned e, float amount, const char* currency)` |  |
| `bool (*deal_with)(void* ctx, unsigned e, unsigned other)` | Opens the screen of a shop or a crafting station, as using it does (0: closes it). |
| `unsigned (*build)(void* ctx, unsigned e, const char* building, const float pos[3], float yaw)` | stands within its reach where there is room: the object, or 0. take_down gives back what it says and what lay in it. |
| `bool (*take_down)(void* ctx, unsigned e, unsigned building)` |  |
| `bool (*enter_vehicle)(void* ctx, unsigned e, unsigned vehicle)` | 0 none, 1 under way, 2 finished; lap from 1, gate the next one's number in the order, time in seconds (each may be null). |
| `float (*vehicle_speed)(void* ctx, unsigned e)` |  |
| `bool (*start_race)(void* ctx, unsigned e, const char* track)` |  |
| `int (*race_state)(void* ctx, unsigned e, int* lap, int* gate, float* time, float* best_lap)` |  |
| `int (*standing)(void* ctx, unsigned e, unsigned other)` | set_faction "": none. set_factions says what two factions are to each other until the game ends. |
| `bool (*set_faction)(void* ctx, unsigned e, const char* faction)` |  |
| `bool (*set_factions)(void* ctx, const char* a, const char* b, int standing)` |  |
| `float (*reputation)(void* ctx, unsigned e, const char* faction)` |  |
| `void (*change_reputation)(void* ctx, unsigned e, const char* faction, float points)` |  |
| `int   (*submit_score)(void* ctx, const char* board, unsigned e, float value)` | with e a player it counts for their name, else for the object's. get_score by place, from 1. |
| `bool  (*get_score)(void* ctx, const char* board, int place, char* name, int size, float* value)` |  |
| `void  (*chat_message)(void* ctx, unsigned to, const char* text)` | A line in the chat from the game; to 0: everybody. |
| `bool  (*player_name)(void* ctx, unsigned e, char* out, int size)` |  |
| `bool  (*social)(void* ctx, unsigned e, const char* what, const char* arg)` | What the player screen's buttons do: "party_invite", "guild_found", "say" ... `arg`: the other player's entity as a number, or a text. |
| `bool  (*ui_text)(void* ctx, const char* path, const char* id, char* out, int size)` | What stands in a text field (or a label) of a shown UI document. |
| `bool  (*start_talk)(void* ctx, unsigned e, unsigned other, const char* dialogue)` | Dialogue (0.9.67; engine.dialogue): the project's .dialogue files by id. dialogue "": what `other` has to say (Talker). |
| `void  (*end_talk)(void* ctx, unsigned e)` |  |
| `bool  (*talk_line)(void* ctx, unsigned e, char* out, int size)` | Where a talk of `e` is: "farmer.hello", the dialogue and the line. False: they do not talk. |
| `bool  (*map_marker)(void* ctx, unsigned e, const char* name, const char* icon, float r, float g, float b)` | The map and the notices (0.9.67; engine.map). icon: a picture of the project, "" a dot. |
| `void  (*map_unmark)(void* ctx, unsigned e)` |  |
| `void  (*show_notice)(void* ctx, const char* text, const char* icon)` |  |
| `bool  (*agent_behave)(void* ctx, unsigned e, const char* behavior)` | What an agent does when (0.9.67; engine.behavior): a behavior of the project, "" the one every agent has. |
| `int   (*agent_step)(void* ctx, unsigned e, char* out, int size)` | the step it is at |
| `bool  (*play_cutscene)(void* ctx, const char* path)` | Cutscenes (0.9.68; engine.cutscene): a .seq file of the project, seen by everybody in an online game. |
| `void  (*skip_cutscene)(void* ctx)` |  |
| `bool  (*cutscene_plays)(void* ctx)` |  |
| `void (*register_panel)(void* ctx, const char* title, const char* token)` | on_start; `token` names the function of the script that draws the window, runs the entry, or reads the file. |
| `void (*register_menu)(void* ctx, const char* path, const char* token)` | "Level/Count lamps": an entry in the menu Extensions |
| `void (*register_section)(void* ctx, const char* component, const char* title, const char* token)` | "Light"; "" for every object |
| `void (*register_importer)(void* ctx, const char* endings, const char* token)` | ".csv .tsv": files dropped on the editor |
| `int (*import_source)(void* ctx, char* out, int size)` | the file that is being imported |
| `int (*read_file)(void* ctx, const char* path, char* out, int size)` | its length, -1: cannot be read. In the project, or the one that is imported |
| `bool (*write_file)(void* ctx, const char* path, const char* text, int length)` | in the project only |
| `void (*rename_entity)(void* ctx, unsigned e, const char* name)` |  |
| `void (*panel_text)(void* ctx, const char* text, const char* style)` | "", "title", "quiet", "warning" |
| `bool (*panel_button)(void* ctx, const char* label)` |  |
| `bool (*panel_checkbox)(void* ctx, const char* label, bool* value)` |  |
| `bool (*panel_number)(void* ctx, const char* label, float* value, float lowest, float highest)` | both 0: any number |
| `bool (*panel_whole)(void* ctx, const char* label, int* value, int lowest, int highest)` |  |
| `bool (*panel_input)(void* ctx, const char* label, char* text, int size)` |  |
| `bool (*panel_color)(void* ctx, const char* label, float rgb[3])` |  |
| `bool (*panel_choice)(void* ctx, const char* label, int* index, const char* lines)` | one line of `lines` for each |
| `bool (*panel_list)(void* ctx, const char* label, int* index, const char* lines, int shown)` | so many lines high |
| `bool (*panel_fold)(void* ctx, const char* label)` | true while it is open |
| `void (*panel_same_line)(void* ctx)` | the next part beside the last one |
| `void (*panel_line)(void* ctx)` |  |
| `void (*panel_hint)(void* ctx, const char* text)` | what the last part says when the mouse is on it |

