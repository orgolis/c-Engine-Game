// ============================================================================
// timeline_panel — the sequencer's surface (4.4).
//
// The model is in sequence.h and tested there. This is playback control, track
// rows, the cues, the playhead, and applying evaluated values to the scene.
//
// Applying is the part with a trap in it. A timeline that writes entity
// transforms every frame will overwrite whatever the user is doing with the
// gizmo, so playback and editing fight each other and the loser is whoever
// touched the mouse last. Values are therefore only applied while the timeline
// is PLAYING or being SCRUBBED -- when it is idle the scene belongs to the
// editor. What it moved it puts back at Stop (TimelineState::before).
// ============================================================================
#include "timeline_panel.h"

#include "editor_windows.h"
#include "number_field.h"

#include "asset_drop.h"
#include "camera_component.h"
#include "curve_editor.h"
#include "document_bar.h"
#include "play_sequences.h"      // apply_tracks, as in a game
#include "sequence.h"

#include "entity.h"
#include "scene.h"
#include "transform.h"

#include <glm/gtc/quaternion.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>
#include <utility>

namespace schizo::editor {

namespace {

constexpr TrackTarget kPlaceAndTurn[] = {TrackTarget::PositionX,   TrackTarget::PositionY,     TrackTarget::PositionZ,
                                         TrackTarget::RotationYaw, TrackTarget::RotationPitch, TrackTarget::RotationRoll};

float value_now(const scene::Transform& t, TrackTarget target) {
    const glm::vec3 p = t.GetLocalPosition(), turn = track_angles(t.GetLocalRotation());
    switch (target) {
        case TrackTarget::PositionX:     return p.x;
        case TrackTarget::PositionY:     return p.y;
        case TrackTarget::PositionZ:     return p.z;
        case TrackTarget::RotationYaw:   return turn.x;
        case TrackTarget::RotationPitch: return turn.y;
        case TrackTarget::RotationRoll:  return turn.z;
        default:                         return t.GetLocalScale().x;
    }
}

void key_now(Sequence& seq, scene::Entity& object, TrackTarget target, float time) {
    Track& tr = seq.add_track(object.EnsurePermanentId(), target);
    float v = value_now(*object.GetTransform(), target);
    // An angle goes on from the key before it: from 170 to -170 degrees is 20, not 340.
    if (target == TrackTarget::RotationYaw || target == TrackTarget::RotationPitch || target == TrackTarget::RotationRoll) {
        const gws::anim::CurveKey* near_key = nullptr;
        for (const auto& k : tr.curve.keys()) if (k.time < time - 1e-3f || !near_key) near_key = &k;
        if (near_key) v += 360.0f * std::round((near_key->value - v) / 360.0f);
    }
    Sequence::set_key(tr, time, v);
}

void put_back(TimelineState& st, scene::Scene* scene) {
    for (const auto& b : st.before)
        if (const auto e = scene ? scene->GetEntityByPermanentId(b.id) : nullptr) {
            e->GetTransform()->SetLocalPosition(b.position);
            e->GetTransform()->SetLocalRotation(b.rotation);
            e->GetTransform()->SetLocalScale(b.scale);
        }
    st.before.clear();
}

void remember(const Sequence& seq, TimelineState& st, scene::Scene& scene) {
    for (const Track& tr : seq.tracks()) {
        if (std::any_of(st.before.begin(), st.before.end(), [&](const auto& b) { return b.id == tr.entity_id; })) continue;
        if (const auto e = scene.GetEntityByPermanentId(tr.entity_id)) {
            const auto* t = std::as_const(*e).GetTransform();
            st.before.push_back({tr.entity_id, t->GetLocalPosition(), t->GetLocalRotation(), t->GetLocalScale()});
        }
    }
}

/// Where the camera of cue `at` stands. False: the player's own, or an object that is not there.
bool camera_of(const Sequence& seq, int at, scene::Scene& scene, glm::vec3& position, glm::quat& rotation, float& fov) {
    if (at < 0) return false;
    const auto e = scene.GetEntityByPermanentId(seq.cues()[static_cast<size_t>(at)].object);
    if (!e) return false;
    position = e->GetTransform()->GetWorldPosition();
    rotation = e->GetTransform()->GetWorldRotation();
    const auto lens = std::as_const(*e).GetComponent<scene::CameraComponent>();
    fov = lens ? lens->GetFOV() : 0.0f;
    return true;
}

void look_through(const Sequence& seq, TimelineState& st, scene::Scene& scene) {
    const int at = seq.camera_at(st.time);
    st.shown = camera_of(seq, at, scene, st.position, st.rotation, st.fov);
    if (!st.shown) return;
    const SequenceCue& c = seq.cues()[static_cast<size_t>(at)];
    const float way = c.seconds > 0.0f ? (st.time - c.time) / c.seconds : 1.0f;
    if (way >= 1.0f) return;
    int from = at - 1;
    while (from >= 0 && seq.cues()[static_cast<size_t>(from)].kind != SequenceCue::Camera) --from;
    glm::vec3 p;
    glm::quat q;
    float fov = 0.0f;
    if (!camera_of(seq, from, scene, p, q, fov)) return;      // (from the player's, which there is none of now)
    const float k = way * way * (3.0f - 2.0f * way);
    st.position = glm::mix(p, st.position, k);
    st.rotation = glm::slerp(q, st.rotation, k);
    if (fov > 0.0f && st.fov > 0.0f) st.fov = glm::mix(fov, st.fov, k);
}

ImU32 cue_color(SequenceCue::Kind k) {
    switch (k) {
        case SequenceCue::Camera:  return IM_COL32(110, 190, 255, 255);
        case SequenceCue::Event:   return IM_COL32(255, 200, 90, 255);
        case SequenceCue::Sound:   return IM_COL32(130, 225, 140, 255);
        case SequenceCue::Caption: return IM_COL32(235, 235, 240, 255);
        default:                   return IM_COL32(150, 130, 190, 255);
    }
}

/// The whole length at a glance: every key and every cue; a click or a drag moves the playhead.
void draw_strip(const Sequence& seq, TimelineState& st) {
    const ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 50.0f), 44.0f), a = ImGui::GetCursorScreenPos(), b(a.x + size.x, a.y + size.y);
    ImGui::InvisibleButton("##strip", size);
    if (ImGui::IsItemActive()) {
        st.time = std::clamp((ImGui::GetMousePos().x - a.x) / size.x, 0.0f, 1.0f) * seq.duration();
        st.scrubbing = true;
    }
    auto* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_FrameBg), 4.0f);
    const auto x = [&](float t) { return a.x + std::clamp(t / seq.duration(), 0.0f, 1.0f) * size.x; };
    for (const Track& tr : seq.tracks())
        for (const auto& k : tr.curve.keys()) dl->AddLine(ImVec2(x(k.time), b.y - 12.0f), ImVec2(x(k.time), b.y - 4.0f), ImGui::GetColorU32(ImGuiCol_TextDisabled));
    for (const auto& c : seq.cues()) {
        if (c.seconds > 0.0f) dl->AddRectFilled(ImVec2(x(c.time), a.y + 12.0f), ImVec2(x(c.time + c.seconds), a.y + 18.0f), (cue_color(c.kind) & 0x00FFFFFF) | 0x60000000);
        dl->AddRectFilled(ImVec2(x(c.time) - 2.0f, a.y + 5.0f), ImVec2(x(c.time) + 2.0f, a.y + 25.0f), cue_color(c.kind), 2.0f);
    }
    dl->AddLine(ImVec2(x(st.time), a.y), ImVec2(x(st.time), b.y), IM_COL32(255, 90, 80, 255), 2.0f);
}

bool text_field(const char* id, std::string& s, const char* hint, bool lines = false) {
    char buf[1024];
    std::snprintf(buf, sizeof buf, "%s", s.c_str());
    const bool now = lines ? ImGui::InputTextMultiline(id, buf, sizeof buf, ImVec2(-1.0f, ImGui::GetTextLineHeight() * 2.0f + 8.0f)) : ImGui::InputTextWithHint(id, hint, buf, sizeof buf);
    if (now) s = buf;
    return now;
}

void draw_cues(Sequence& seq, TimelineState& st, scene::Scene* scene, scene::Entity* selected) {
    if (seq.cues().empty()) return;
    int gone = -1;
    bool sort = false;
    if (ImGui::BeginTable("##cues", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("at", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("seconds", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("##x", ImGuiTableColumnFlags_WidthFixed, 30.0f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < seq.cues().size(); ++i) {
            SequenceCue& c = seq.cues()[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::DragFloat("##t", &c.time, 0.02f, 0.0f, seq.duration(), "%.2f s");
            sort |= ImGui::IsItemDeactivatedAfterEdit();       // (in the middle of a drag the row would jump away)
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(cue_color(c.kind)), "%s", cue_kind_name(c.kind));
            ImGui::TableNextColumn();
            // The object it goes by: the selected one, or none.
            const auto object = [&](const char* none) {
                const auto e = c.object && scene ? scene->GetEntityByPermanentId(c.object) : nullptr;
                const std::string name = e ? e->GetName() : c.object ? std::string("(not in this scene)") : std::string(none);
                if (ImGui::SmallButton((name + "##obj").c_str())) c.object = selected ? selected->EnsurePermanentId() : 0;
                ImGui::SetItemTooltip("%s", selected ? ("Click: " + selected->GetName() + ", which is selected").c_str() : "Click: none. Select an object first to put it here");
            };
            switch (c.kind) {
                case SequenceCue::Camera: object("the player's camera"); break;
                case SequenceCue::Event:
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.4f);
                    text_field("##name", c.text, "name");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
                    text_field("##param", c.param, "what it says");
                    ImGui::SameLine();
                    object("the player");
                    break;
                case SequenceCue::Sound:
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.65f);
                    text_field("##file", c.text, "assets/sounds/bell.wav");
                    if (ImGui::BeginDragDropTarget()) {
                        if (const std::string dropped = accept_any_asset_payload(); !dropped.empty()) c.text = dropped;
                        ImGui::EndDragDropTarget();
                    }
                    ImGui::SameLine();
                    object("everywhere");
                    break;
                case SequenceCue::Caption: text_field("##words", c.text, "", true); break;
                default: ImGui::TextDisabled(c.kind == SequenceCue::Dark ? "the picture turns black" : "and comes back"); break;
            }
            ImGui::TableNextColumn();
            if (c.kind != SequenceCue::Event && c.kind != SequenceCue::Sound) {
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::DragFloat("##s", &c.seconds, 0.02f, 0.0f, 600.0f, c.kind == SequenceCue::Camera && c.seconds == 0.0f ? "a cut" : "%.2f s");
            }
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) gone = static_cast<int>(i);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (gone >= 0) seq.cues().erase(seq.cues().begin() + gone);
    if (sort) seq.sort_cues();
    (void)st;
}

}  // namespace

void draw_timeline_panel(bool& open,
                         Sequence& seq,
                         TimelineState& st,
                         const std::shared_ptr<scene::Scene>& scene,
                         uint32_t selected_entity_id,
                         float delta_time,
                         DocumentFile* doc) {
    if (!open) return;

    ImGui::SetNextWindowSize(ImVec2(880.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Timeline", &open)) { ImGui::End(); return; }

    // The file this document lives in (4.10). Null for callers that have no
    // file -- a test harness, or a scratch document.
    if (doc) draw_document_bar(*doc, "sequence");
    if (!open) { st.playing = false; put_back(st, scene.get()); }       // closed now: the scene is the editor's again

    // ---- transport ---------------------------------------------------------
    if (ImGui::Button(st.playing ? "Pause" : "Play")) st.playing = !st.playing;
    ImGui::SameLine();
    if (ImGui::Button("Stop")) {
        st.playing = false;
        st.time = 0.0f;
        put_back(st, scene.get());
    }
    ImGui::SetItemTooltip("Back to the beginning, and every object where it stood before.");
    ImGui::SameLine();
    ImGui::Checkbox("loop", &st.loop);
    ImGui::SameLine();

    float dur = seq.duration();
    ImGui::SetNextItemWidth(90.0f);
    if (ImGui::DragFloat("duration", &dur, 0.05f, 0.1f, 600.0f, "%.2f s")) seq.set_duration(dur);
    ImGui::SameLine();
    ImGui::Checkbox("through its cameras", &st.through);
    ImGui::SetItemTooltip("The view shows the picture of the camera that has it at this time.");
    ImGui::SameLine(0.0f, 24.0f);
    ImGui::TextDisabled("in a game:");
    ImGui::SameLine();
    ImGui::Checkbox("holds the player", &seq.holds_player);
    ImGui::SetItemTooltip("The player stands still and cannot be hurt while it runs.");
    ImGui::SameLine();
    ImGui::Checkbox("can be skipped", &seq.skippable);

    ImGui::SetNextItemWidth(-1.0f);
    // Dragging the playhead is scrubbing, and scrubbing must apply values --
    // otherwise the scene does not move while you drag and the timeline looks
    // dead.
    if (field::Number("##time", &st.time, 0.0f, seq.duration(), "%.2f s"))
        st.scrubbing = true;
    draw_strip(seq, st);

    if (st.playing) st.time = seq.advance(st.time, delta_time, st.loop);

    // ---- apply, but only when the timeline is driving -----------------------
    if (scene && (st.playing || st.scrubbing)) {
        remember(seq, st, *scene);
        apply_tracks(seq, st.time, *scene, glm::vec3(0.0f));
        st.scrubbing = false;
    }
    st.shown = false;
    if (scene && st.through) look_through(seq, st, *scene);

    ImGui::Separator();

    // ---- keys for the selection, and what happens at the playhead -----------
    const auto sel = scene ? scene->GetEntityById(selected_entity_id) : nullptr;
    if (sel) {
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Selected: %s", sel->GetName().c_str());
        ImGui::SameLine();
        if (ImGui::Button("Key place and turn"))
            for (const TrackTarget t : kPlaceAndTurn) key_now(seq, *sel, t, st.time);
        ImGui::SetItemTooltip("Where it stands and how it is turned, at this time.");
        ImGui::SameLine();
        static int target = 0;
        ImGui::SetNextItemWidth(140.0f);
        const char* names[] = {"Position X", "Position Y", "Position Z",
                               "Rotation Yaw", "Rotation Pitch", "Rotation Roll", "Scale"};
        ImGui::Combo("##target", &target, names, IM_ARRAYSIZE(names));
        ImGui::SameLine();
        if (ImGui::Button("Add track"))
            seq.add_track(sel->EnsurePermanentId(), static_cast<TrackTarget>(target));
        ImGui::SameLine();
        // Keying the CURRENT value at the CURRENT time is the gesture people
        // expect from a timeline: pose the object, press the key.
        if (ImGui::Button("Key current value")) key_now(seq, *sel, static_cast<TrackTarget>(target), st.time);
    } else {
        ImGui::TextDisabled("Select an entity to add a track for it.");
    }
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("At the playhead:");
        const auto add = [&](const char* label, SequenceCue::Kind kind, float seconds, const char* text, bool of_selected, const char* tip) {
            ImGui::SameLine();
            if (ImGui::Button(label)) {
                SequenceCue c;
                c.kind = kind;
                c.time = st.time;
                c.seconds = seconds;
                c.text = text;
                if (of_selected && sel) c.object = sel->EnsurePermanentId();
                seq.add_cue(c);
            }
            ImGui::SetItemTooltip("%s", tip);
        };
        ImGui::BeginDisabled(!sel);
        add("Camera", SequenceCue::Camera, 0.0f, "", true, "From here on the picture is that of the selected object, along its -Z.\nA Camera component on it gives its field of view.");
        ImGui::EndDisabled();
        add("Player's camera", SequenceCue::Camera, 0.5f, "", false, "The picture is the player's again.");
        add("Event", SequenceCue::Event, 0.0f, "", true, "Tells graphs and scripts something, such as gate.open. The selected object is its target.");
        add("Sound", SequenceCue::Sound, 0.0f, "", true, "A sound file, from the selected object or everywhere.");
        add("Caption", SequenceCue::Caption, 3.0f, "", false, "Words at the bottom of the picture.");
        add("Dark", SequenceCue::Dark, 1.0f, "", false, "The picture turns black.");
        add("Light", SequenceCue::Light, 1.0f, "", false, "And comes back.");
    }

    ImGui::Separator();
    draw_cues(seq, st, scene.get(), sel.get());

    // ---- tracks ------------------------------------------------------------
    if (seq.tracks().empty()) {
        ImGui::TextDisabled("No tracks yet. Select an entity, put it where it should be at "
                            "this time, and press Key place and turn.");
    }

    int to_remove = -1;
    for (size_t i = 0; i < seq.tracks().size(); ++i) {
        Track& tr = seq.tracks()[i];
        ImGui::PushID(static_cast<int>(i) + 100000);

        auto ent = scene ? scene->GetEntityByPermanentId(tr.entity_id) : nullptr;
        const std::string label =
            (ent ? ent->GetName() : std::string("(an object that is not in this scene)")) +
            "  ·  " + track_target_name(tr.target);

        ImGui::Checkbox("##en", &tr.enabled);
        ImGui::SameLine();
        ImGui::SetNextItemAllowOverlap();
        const bool opened = ImGui::CollapsingHeader(label.c_str());
        ImGui::SameLine(ImGui::GetWindowWidth() - 60.0f);
        if (ImGui::SmallButton("del")) to_remove = static_cast<int>(i);

        if (opened) {
            // The SAME curve editor the material and VFX work will use, on the
            // same Curve type the runtime evaluates. A second curve widget here
            // would ease differently from what plays back.
            static int sel_key = -1;
            ImGui::TextDisabled("%zu key(s) — right-click the graph to add one",
                                tr.curve.size());
            draw_curve_editor("##track", tr.curve, 110.0f, &sel_key);

            // A marker showing where the playhead sits relative to the keys is
            // the difference between editing a curve and editing THIS curve at
            // THIS time.
            ImGui::TextDisabled("playhead %.2fs of %.2fs", st.time, seq.duration());
        }
        ImGui::PopID();
    }
    if (to_remove >= 0) seq.remove_track(static_cast<size_t>(to_remove));

    ImGui::End();
}

}  // namespace schizo::editor
