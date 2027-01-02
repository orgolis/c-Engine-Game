#pragma once
/**
 * @file prefab_in_view.h
 * @brief The prefab that is open in the Inspector, drawn before the viewport's camera: what is
 *        changed on it is seen at once, without placing one.
 *
 * It lives in a scene of its own (EditorState::prefab_stage) at the origin. Only its draws are
 * moved to where one is looking; it cannot be clicked there, and nothing of it is in the scene.
 */

#include "scene_draws.h"

#include <glm/glm.hpp>

#include <memory>
#include <string>
#include <vector>

struct EditorState;

class PrefabInView {
public:
    struct Lens { glm::vec3 eye, along; float fov_degrees = 60.0f; };

    /// Before the scene's own list is made: which models this needs, so that they are kept.
    void before(const EditorState& st, schizo::editor::SceneDraws& scene);
    /// After it: what there is to draw goes behind the lists. `from` is the scene's.
    void add(EditorState& st, const schizo::editor::SceneDraws::From& from, const Lens& lens, std::vector<gws::renderer::gpu::DrawItem>& solid,
             std::vector<gws::renderer::gpu::DrawItem>& through);
    /// Before the caches go.
    void clear();

private:
    schizo::editor::SceneDraws                     draws_{true};
    std::shared_ptr<const schizo::scene::Scene>    shown_;      // of which scene draws_ knows
    glm::mat4                                      where_{1.0f};
    Lens                                           placed_{};   // how it was looked at then
    glm::vec3                                      min_{0.0f}, max_{0.0f};
    std::vector<gws::renderer::gpu::DrawItem>      solid_, through_;
};
