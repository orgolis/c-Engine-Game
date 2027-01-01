#include "play_sequences.h"

#include "camera_component.h"
#include "doc_io.h"
#include "ecs/gameplay_camera_areas.h"
#include "ecs/gameplay_damage.h"
#include "ecs/gameplay_events.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "game_texts.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "transform.h"

#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace schizo::editor {

namespace ecs = schizo::ecs;

namespace {
ecs::Entity entity_of(const EcsSceneBridge& bridge, const scene::Entity* object) {
    const uint32_t id = object ? bridge.ecs_entity_id(object->GetTransform()) : kNoEcsEntity;
    return id == kNoEcsEntity ? ecs::Entity{ecs::null_entity} : static_cast<ecs::Entity>(id);
}
}  // namespace

bool PlaySequences::start(const std::string& path) {
    Sequence read;
    if (!load_sequence(path, read)) {
        spdlog::warn("[cutscene] '{}' cannot be read", path);
        return false;
    }
    seq_ = std::move(read);
    path_ = path;
    running_ = true;
    began_ = skip_ = false;
    time_ = held_ = 0.0f;
    ++number_;
    spdlog::info("[cutscene] '{}' begins, {:.1f} s", path, seq_.duration());
    return true;
}

void PlaySequences::reset() {
    running_ = began_ = skip_ = watched_ = camera_ = false;
    time_ = held_ = 0.0f;
    path_.clear();
    sounds_.clear();
}

// Everything that happens after `from` and up to `to`, in its order.
void PlaySequences::pass(float from, float to, bool skipped, const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, bool watches) {
    const auto* player = play.GetPlayerEntity();
    for (const SequenceCue& c : seq_.cues()) {
        if (c.time <= from) continue;
        if (c.time > to) break;
        const auto object = c.object ? scene->GetEntityByPermanentId(c.object) : nullptr;
        if (c.kind == SequenceCue::Event && !watches) {
            ecs::GameplayEvent ev;
            ev.name = c.text;
            ev.param = c.param;
            ev.instigator = entity_of(bridge, player);
            ev.target = object ? entity_of(bridge, object.get()) : ev.instigator;
            bridge.events().publish(ev);
        } else if (c.kind == SequenceCue::Sound && !skipped && !c.text.empty()) {
            sounds_.push_back({c.text, object != nullptr, object ? object->GetTransform()->GetWorldPosition() : glm::vec3(0.0f)});
        }
    }
}

void PlaySequences::finish(EcsSceneBridge& bridge, ScenePlaybackManager& play, bool skipped, bool watches) {
    play.SetHeld(false);
    if (camera_) play.SetAreaCamera(nullptr, 0.0f, 0);
    camera_ = false;
    auto& w = bridge.world();
    if (const auto e = entity_of(bridge, play.GetPlayerEntity()); w.valid(e) && w.has<ecs::OutOfHarm>(e)) w.remove<ecs::OutOfHarm>(e);
    if (running_ && !watches) {
        ecs::GameplayEvent ev;
        ev.name = "cutscene.end";
        ev.param = path_;
        ev.value = skipped ? 1.0f : 0.0f;
        bridge.events().publish(ev);
    }
    if (running_) spdlog::info("[cutscene] '{}' {}", path_, skipped ? "was skipped" : "is over");
    running_ = false;
}

void PlaySequences::frame(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, float dt, bool skip_key, bool watches) {
    GWS_PROFILE_ZONE("cutscene");
    if (!running_ || !scene || !play.IsPlaying() || play.IsPaused() || play.IsGamePaused()) return;
    watched_ = watches;
    const float was = began_ ? time_ : -1.0f;
    if (!began_) {
        began_ = true;
        if (!watches) { ecs::GameplayEvent ev; ev.name = "cutscene.begin"; ev.param = path_; bridge.events().publish(ev); }
    } else {
        time_ += dt;
    }
    held_ = skip_key && seq_.skippable && !watches ? held_ + dt : 0.0f;
    const bool skipped = skip_ || held_ >= kHold;
    if (skipped) time_ = seq_.duration();
    const bool over = time_ >= seq_.duration();

    // Who watches stands still, and nothing can hurt them.
    play.SetHeld(seq_.holds_player);
    auto& w = bridge.world();
    const auto* player = play.GetPlayerEntity();
    if (const auto e = entity_of(bridge, player); seq_.holds_player && w.valid(e) && !w.has<ecs::OutOfHarm>(e)) w.tag<ecs::OutOfHarm>(e);

    if (!watches) {
        std::vector<std::uint64_t> moved;
        apply_tracks(seq_, time_, *scene, play.OriginShift(), &moved);
        for (const auto id : moved)
            if (const auto object = scene->GetEntityByPermanentId(id)) {
                if (object.get() == player) play.TeleportPlayer(object->GetTransform()->GetWorldPosition(), object->GetTransform()->GetWorldRotation());
                else play.CarryObject(*object);
            }
    }
    pass(was, over ? seq_.duration() : time_, skipped, scene, bridge, play, watches);
    if (over) { finish(bridge, play, skipped, watches); return; }

    // The camera.
    const int at = seq_.camera_at(time_);
    const auto cam = at >= 0 ? scene->GetEntityByPermanentId(seq_.cues()[static_cast<size_t>(at)].object) : nullptr;
    if (cam) {
        const auto& c = seq_.cues()[static_cast<size_t>(at)];
        ecs::CameraShot shot{cam->GetTransform()->GetWorldPosition(), cam->GetTransform()->GetWorldRotation(), 0.0f};
        if (const auto lens = std::as_const(*cam).GetComponent<scene::CameraComponent>()) shot.fov = lens->GetFOV();
        play.SetAreaCamera(&shot, c.seconds, (1ull << 62) + number_ * 4096 + static_cast<std::uint64_t>(at));
        camera_ = true;
    } else if (camera_) {
        play.SetAreaCamera(nullptr, at >= 0 ? seq_.cues()[static_cast<size_t>(at)].seconds : 0.0f, 0);
        camera_ = false;
    }
}

void PlaySequences::draw(ImDrawList* dl, const ImVec2& from, const ImVec2& to, const std::string& key) const {
    if (!running_) return;
    const float k = std::clamp((to.y - from.y) / 1080.0f, 0.6f, 2.5f);
    if (const float dark = seq_.dark_at(time_); dark > 0.0f) dl->AddRectFilled(from, to, IM_COL32(0, 0, 0, static_cast<int>(dark * 255.0f + 0.5f)));
    if (const auto* c = seq_.caption_at(time_)) {
        std::string text = c->text;
        game_texts().table().fill(text);
        const float size = 30.0f * k, wrap = (to.x - from.x) * 0.7f;
        ImFont* font = ImGui::GetFont();
        // Line by line, each in the middle.
        std::vector<std::string> lines;
        for (size_t at = 0; at <= text.size();) {
            const size_t end = std::min(text.find('\n', at), text.size());
            const char *b = text.data() + at, *e = text.data() + end;
            do {
                const char* cut = font->CalcWordWrapPosition(size, b, e, wrap);
                if (cut == b) cut = e;
                lines.emplace_back(b, cut);
                b = cut;
                while (b < e && *b == ' ') ++b;
            } while (b < e);
            at = end + 1;
        }
        float y = to.y - 90.0f * k - size * 1.2f * static_cast<float>(lines.size());
        for (const auto& line : lines) {
            const ImVec2 wide = font->CalcTextSizeA(size, 1e6f, 0.0f, line.c_str());
            const ImVec2 p(std::floor((from.x + to.x - wide.x) * 0.5f), std::floor(y));
            for (const ImVec2 o : {ImVec2(-1, 1), ImVec2(1, 1), ImVec2(1, -1), ImVec2(-1, -1)})
                dl->AddText(font, size, ImVec2(p.x + o.x * 1.5f * k, p.y + o.y * 1.5f * k), IM_COL32(0, 0, 0, 200), line.c_str());
            dl->AddText(font, size, p, IM_COL32(255, 255, 255, 255), line.c_str());
            y += size * 1.2f;
        }
    }
    if (seq_.skippable && !watched_ && held_ > 0.0f) {       // said once the key is touched, so nobody has to look at it
        const std::string text = key.empty() ? std::string("Skip") : "Hold " + key + " to skip";
        const float size = 20.0f * k;
        const ImVec2 wide = ImGui::GetFont()->CalcTextSizeA(size, 1e6f, 0.0f, text.c_str());
        const ImVec2 p(to.x - wide.x - 30.0f * k, to.y - 50.0f * k);
        dl->AddText(ImGui::GetFont(), size, p, IM_COL32(255, 255, 255, 210), text.c_str());
        dl->AddRectFilled(ImVec2(p.x, p.y + size * 1.25f), ImVec2(p.x + wide.x * std::min(held_ / kHold, 1.0f), p.y + size * 1.25f + 3.0f * k), IM_COL32(255, 255, 255, 230));
    }
}

}  // namespace schizo::editor
