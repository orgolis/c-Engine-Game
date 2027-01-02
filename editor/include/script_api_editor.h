#pragma once

// Editor-side implementation of the ScriptApi table: marshals script calls
// onto the live scene, the play-mode physics world, GLFW input, and the
// component-driven render/audio properties. Kept separate from ScriptSystem so
// headless tools (tools/script_check) can supply their own minimal table
// without linking the whole editor.

#include "script_api.h"

#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <cstdint>

struct GLFWwindow;
namespace schizo::scene { class Scene; }
namespace schizo::ecs { struct ItemInstance; }

namespace schizo::editor { class CommandRegistry; class ExtensionSystem; }

namespace schizo::editor {

class ScenePlaybackManager;
class EcsSceneBridge;

/// Everything the editor ScriptApi needs. main.cpp owns ONE persistent
/// instance (the table captures its address) and refreshes the pointers +
/// mouse delta every frame.
struct EditorScriptCtx {
    bool pad_escape = false;   // a gamepad's Start (B in a menu): Escape to every script
    int simulated_key = 0;  // existing Play test input, also visible to script key events
    std::function<bool(int)> test_holds;    // the keys a test holds (play_test_host.h); mouse buttons as in input/action_map.h
    std::shared_ptr<schizo::scene::Scene> scene;
    ScenePlaybackManager* playback = nullptr;
    GLFWwindow*           window   = nullptr;   // none in a run without a window
    EcsSceneBridge*       bridge   = nullptr;   // ECS gameplay components (G0–G4)
    float dt = 0.0f;                            // this frame's delta time (s), for continuous gameplay calls
    float mouse_dx = 0.0f, mouse_dy = 0.0f;   // this frame's cursor delta (px)
    bool  ignore_real_mouse = false;          // a --frames run: the person at the PC is not the player
    std::function<bool(uint32_t, const std::string&, bool, float, float, bool)> play_animation;
    std::function<bool(uint32_t, const std::string&, float*)> bone_position;
    std::function<bool(uint32_t, const std::string&, const float*, float*)> bone_point;
    // 0.8.61: the animation graph (montages, parameters, states).
    std::function<bool(uint32_t, const std::string&, const std::string&, float, float, float)> play_montage;
    std::function<bool(uint32_t, const std::string&, float)> stop_montage;
    std::function<bool(uint32_t, const std::string&, float)> set_anim_param;
    std::function<std::string(uint32_t)> agent_step;      // the step of its behavior an agent is at
    std::function<int(uint32_t, int, std::string&)> anim_state;
    std::function<bool(const char*, const float*, const float*, float, float)> spawn_effect;
    std::function<void(unsigned,const char*,const float*,const float*,float,float)> viewer_effect;
    std::function<bool(uint32_t, const std::string&, const float*)> set_bone_rotation;
    float environment_darkness = 0.0f, environment_whiteout = 0.0f;
    std::function<void(int,const std::string&,const std::string&,const std::string&)> network_ui;
    std::function<bool(uint32_t,const float*,int)> network_force;
    std::function<bool(unsigned,const std::string&,int,const std::string&)> network_gear;
    std::function<void(unsigned,const std::string&,const std::string&,int,float)> network_rating;
    std::function<void(uint32_t,float)> network_xp;
    class PlaySequences* cutscene = nullptr;
    std::function<void(const glm::vec3&, const ecs::ItemInstance&)> lay_down;   // on the ground, to be picked up
    bool network_active=false;
    std::function<bool(const std::string&, const std::string&)> open_scene;   // scene_change.h: the scene, and beside which object
    std::function<bool(const std::string& slot)> save_game, load_game;

    // ---- gameplay event feed (ScriptApi::event_count / event_get) ----
    // The bus hands events to `feed_incoming` as it flushes; the first query of
    // a new frame moves them to `feed_current`, which is what scripts read. So
    // every script sees the same list for the whole frame, one frame after the
    // event happened.
    struct FeedEvent {
        float start[3]{}, end[3]{};
        bool has_segment = false;
        std::vector<std::pair<std::string,int>> prior_statuses;
        std::string name, param;
        uint32_t    instigator = 0, target = 0;
        float       value = 0.0f;
    };
    uint64_t               frame = 0;              // main.cpp bumps this once per frame
    uint64_t               feed_frame = ~0ull;
    EcsSceneBridge*        feed_bridge = nullptr;  // the bridge the feed is subscribed to
    std::vector<FeedEvent> feed_incoming, feed_current;

    // ---- editor extensions (Phase 4.8) ----
    // Filled only for the EDITOR extension api; a gameplay script's table leaves
    // these null and its editor entries unbound.
    //
    // Selection and status are std::function rather than pointers into
    // EditorState because EditorState lives in main.cpp: a pointer to it here
    // would invert the dependency and drag the whole editor into anything that
    // includes this header -- including the headless tools this file exists to
    // keep buildable.
    CommandRegistry*                        commands   = nullptr;
    ExtensionSystem*                        extensions = nullptr;
    std::function<uint32_t()>               get_selection;
    std::function<void(uint32_t)>           set_selection;
    std::function<void(const std::string&)> set_status;
    // So that what an extension does can be undone (extension_edits.h): called before an object is
    // changed, round what makes objects, and in place of placing a prefab and of deleting.
    std::function<void(uint32_t)>                                                                before_change;
    std::function<void(const std::function<void()>& make)>                                       make_objects;
    std::function<uint32_t(const std::string& file, const glm::vec3& at, const glm::quat& turn)> place_prefab;
    std::function<void(uint32_t)>                                                                remove_object;
};

/// Fill `api` with the editor implementations bound to `ctx`. Call once; the
/// ctx pointer is captured, so `ctx` must outlive `api`.
void bind_editor_script_api(ScriptApi& api, EditorScriptCtx* ctx);

}  // namespace schizo::editor
