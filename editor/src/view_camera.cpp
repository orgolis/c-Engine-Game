#include "view_camera.h"
#include "photo_mode.h"

#include "camera_component.h"
#include "editor_state.h"
#include "play_save.h"       // play_camera_shake
#include "play_settings.h"

#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <utility>

namespace schizo::editor {
namespace {

using schizo::scene::CameraComponent;
using schizo::scene::CameraProjection;

// The lens: on the camera's object, or on the one it hangs on.
std::shared_ptr<const CameraComponent> lens_of(const schizo::scene::Entity& camera) {
    if (auto lens = camera.GetComponent<CameraComponent>()) return lens;
    const auto parent = camera.GetParent();
    return parent ? std::as_const(*parent).GetComponent<CameraComponent>() : nullptr;
}

glm::mat4 projection_of(const CameraComponent* lens, float aspect, float area_fov) {
    if (!lens) return glm::perspective(glm::radians(area_fov > 0.0f ? area_fov : 45.0f), aspect, 0.1f, 10000.0f);
    glm::mat4 proj = lens->GetProjectionMatrix(aspect);
    // A field of view chosen in the game's settings (vertical, degrees).
    if (const float fov = play_settings().fov; fov > 0.0f && lens->GetProjection() == CameraProjection::Perspective)
        proj = glm::perspective(glm::radians(fov), aspect, lens->GetNearPlane(), lens->GetFarPlane());
    // The place the player is in has a camera of its own, with its own.
    if (area_fov > 0.0f && lens->GetProjection() == CameraProjection::Perspective)
        proj = glm::perspective(glm::radians(area_fov), aspect, lens->GetNearPlane(), lens->GetFarPlane());
    // GWS_TEST_NEAR=<m>: a deeper near plane, so the held gun crosses it (A/B of no_near_clip).
    if (const char* deeper = std::getenv("GWS_TEST_NEAR")) {
        const glm::mat4 d = glm::perspective(1.0f, 1.0f, static_cast<float>(std::atof(deeper)), lens->GetFarPlane());
        proj[2][2] = d[2][2];   // only the depth changes
        proj[3][2] = d[3][2];
    }
    return proj;
}

// Explosions and Shake Camera: turned and moved by the square of how hard it
// shakes, smoothly. The view only, never the aim.
void shake(glm::vec3& position, glm::vec3& forward, glm::vec3& up, float hard) {
    const float a = hard * hard;
    const float t = static_cast<float>(glfwGetTime());
    auto wob = [t](float k) { return std::sin(t * 31.0f + k) * 0.6f + std::sin(t * 19.0f + k * 2.3f) * 0.4f; };
    const glm::vec3 right = glm::normalize(glm::cross(forward, up));
    const glm::quat q = glm::angleAxis(glm::radians(2.4f * a * wob(1.0f)), right) *
                        glm::angleAxis(glm::radians(2.4f * a * wob(4.0f)), up) *
                        glm::angleAxis(glm::radians(1.6f * a * wob(7.0f)), forward);
    forward = q * forward;
    up = q * up;
    position += (right * wob(9.0f) + up * wob(11.0f)) * (0.05f * a);
}

ViewCamera game_camera(const EditorState& st, const schizo::scene::Entity& camera, float aspect) {
    ViewCamera cam;
    cam.position = camera.GetTransform()->GetWorldPosition();
    const glm::quat turned = camera.GetTransform()->GetWorldRotation();
    glm::vec3 forward = turned * glm::vec3(0.0f, 0.0f, -1.0f), up = turned * glm::vec3(0.0f, 1.0f, 0.0f);
    if (const float hard = play_camera_shake(); hard > 0.0f) shake(cam.position, forward, up, hard);
    cam.view = glm::lookAt(cam.position, cam.position + forward, up);
    const bool area = st.scene_playback_manager->AreaCamera();
    cam.proj = projection_of(lens_of(camera).get(), aspect, st.scene_playback_manager->AreaFov());
    // Aiming down the sights narrows the view.
    if (const auto& hud = st.player_weapon.hud(); hud.armed && !area) {
        const float zoom = std::max(0.1f, hud.view_zoom);
        cam.proj[0][0] /= zoom;
        cam.proj[1][1] /= zoom;
    }
    return cam;
}

// GWS_TEST_PLAY_CAMERA=1 (with GWS_TEST_CAMERA): in Play too, seen from that fixed
// place, such as an encounter from the side. GWS_TEST_CAMERA_FOLLOW=<object>: the
// six numbers are offsets from it (the camera, then the point it looks at), so it
// is kept in view. Never changes the scene.
void test_camera(const EditorState& st, ViewCamera& cam) {
    static const bool on = std::getenv("GWS_TEST_PLAY_CAMERA") != nullptr;
    const char* where = on ? std::getenv("GWS_TEST_CAMERA") : nullptr;
    float v[6]{};
    if (!where || std::sscanf(where, "%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return;
    glm::vec3 from(0.0f);
    if (const char* name = std::getenv("GWS_TEST_CAMERA_FOLLOW"); name && st.script_ctx.scene)
        if (const auto who = st.script_ctx.scene->GetEntityByName(name)) from = who->GetTransform()->GetWorldPosition();
    cam.position = from + glm::vec3(v[0], v[1], v[2]);
    cam.view = glm::lookAt(cam.position, from + glm::vec3(v[3], v[4], v[5]), glm::vec3(0.0f, 1.0f, 0.0f));
}

}  // namespace

ViewCamera view_camera(const EditorState& st, float aspect) {
    if (photo_mode().on()) return photo_mode().camera(aspect);
    const bool playing = st.scene_playback_manager && st.scene_playback_manager->IsPlaying();
    const schizo::scene::Entity* camera = playing ? st.scene_playback_manager->GetPlaybackCamera() : nullptr;
    if (static bool said = false; playing && !said) {
        said = true;
        if (camera) spdlog::info("Play: seen through the camera '{}'", camera->GetName());
        else        spdlog::warn("Play: the game has no camera, seen through the editor's");
    }
    ViewCamera cam = camera ? game_camera(st, *camera, aspect)
                            : ViewCamera{st.viewport_camera.GetPosition(), st.viewport_camera.GetViewMatrix(),
                                         st.viewport_camera.GetProjectionMatrix(aspect)};
    // The Timeline shows its own cameras ("through its cameras"), while nothing plays.
    if (const auto& line = st.timeline; !playing && line.shown) {
        cam.position = line.position;
        cam.view = glm::lookAt(line.position, line.position + line.rotation * glm::vec3(0.0f, 0.0f, -1.0f), line.rotation * glm::vec3(0.0f, 1.0f, 0.0f));
        if (line.fov > 0.0f) cam.proj = glm::perspective(glm::radians(line.fov), aspect, 0.1f, 10000.0f);
    }
    test_camera(st, cam);
    return cam;
}

std::vector<glm::vec3> player_places(EditorState& st) {
    std::vector<glm::vec3> all;
    if (!st.scene_playback_manager || !st.scene_playback_manager->IsPlaying()) return all;
    if (st.net_session.active()) st.net_session.remote_player_positions(all);
    if (const auto* player = st.scene_playback_manager->GetPlayerEntity()) all.push_back(player->GetTransform()->GetWorldPosition());
    return all;
}

}  // namespace schizo::editor
