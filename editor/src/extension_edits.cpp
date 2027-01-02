#include "extension_edits.h"

#include "component_inspector.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "prefabs.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "transform.h"

#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <utility>

namespace schizo::editor {

ExtensionEdits& extension_edits() {
    static ExtensionEdits one;
    return one;
}

bool ExtensionEdits::playing() const { return st_->scene_playback_manager && st_->scene_playback_manager->IsPlaying(); }

void ExtensionEdits::attach(EditorState& st) {
    st_ = &st;
    st.extensions.before_call = [this](const std::string& what) { begin(what); };
    st.extensions.after_call  = [this] { end(); };
    st.finish_extension_edits = [this](bool keep) { keep ? finish() : drop(); };

    auto& ctx = st.extension_ctx;
    ctx.before_change = [this](uint32_t e) { touch(e); };
    ctx.make_objects  = [this](const std::function<void()>& make) {
        if (playing()) return make();
        group();
        for (const auto& o : AddObjects(*st_, st_->editor_scene->GetScene(), now_, make, /*select=*/false)) made_.insert(o->GetId());
    };
    ctx.place_prefab = [this](const std::string& file, const glm::vec3& at, const glm::quat& turn) -> uint32_t {
        const auto scene = st_->editor_scene->GetScene();
        group();
        uint32_t last = 0;
        for (const auto& o : scene->GetEntities()) last = std::max(last, o->GetId());
        if (!PlacePrefab(*st_, file, nullptr, at)) return 0;
        std::shared_ptr<scene::Entity> top;
        for (const auto& o : scene->GetEntities()) {
            if (o->GetId() <= last) continue;
            made_.insert(o->GetId());
            if (!top && !o->GetParent()) top = o;
        }
        if (!top) return 0;
        top->GetTransform()->SetWorldPosition(at);
        top->GetTransform()->SetWorldRotation(turn);
        return top->GetId();
    };
    ctx.remove_object = [this](uint32_t e) {
        const auto scene = st_->editor_scene->GetScene();
        const auto o = FindEntityById(scene, e);
        if (!o) return;
        group();
        settle();        // what was done to it before has to be undone after it is back
        finish();
        DeleteObjects(*st_, scene, {o}, now_);
    };
}

void ExtensionEdits::begin(const std::string& what) {
    if (depth_++ > 0) return;
    now_ = what;
    call_.clear();
    changed_.clear();
    made_.clear();
    grouped_ = false;
}

void ExtensionEdits::end() {
    if (--depth_ > 0) return;
    settle();
    if (!std::exchange(grouped_, false)) return;
    finish();
    st_->undo_redo_manager.EndGroup([name = now_](const std::vector<std::string>&) { return name; });
}

void ExtensionEdits::group() {
    if (grouped_ || depth_ == 0 || playing() || st_->undo_redo_manager.Grouping()) return;
    st_->undo_redo_manager.BeginGroup();      // (what was open before is a step of its own then)
    grouped_ = true;
}

void ExtensionEdits::touch(uint32_t e) {
    if (depth_ == 0 || playing() || made_.count(e)) return;
    if (std::any_of(call_.begin(), call_.end(), [&](const ObjectWas& w) { return w.object->GetId() == e; })) return;
    if (const auto o = FindEntityById(st_->editor_scene->GetScene(), e)) call_.push_back(ObjectWas::now(*st_, o));
}

void ExtensionEdits::settle() {
    for (ObjectWas& was : std::exchange(call_, {})) {
        if (!was.differs(*st_)) continue;      // it has set what was there
        if (!pending_.empty() && what_ != now_) finish();
        what_  = now_;
        quiet_ = 0;
        changed_.insert(was.object->GetId());
        st_->editor_scene->MarkModified();
        if (std::none_of(pending_.begin(), pending_.end(), [&](const ObjectWas& w) { return w.object == was.object; })) pending_.push_back(std::move(was));
    }
}

void ExtensionEdits::frame() {
    if (pending_.empty() || ++quiet_ < 3 || ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
    finish();
}

void ExtensionEdits::finish() {
    if (!pending_.empty()) PushChangesSince(*st_, std::exchange(pending_, {}), what_);
}

void ExtensionEdits::drop() {
    call_.clear();
    pending_.clear();
}

bool ExtensionEdits::changed(const scene::Entity& object) const { return changed_.count(object.GetId()) != 0; }

}  // namespace schizo::editor
