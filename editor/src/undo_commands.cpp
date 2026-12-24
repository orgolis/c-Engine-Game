#include "undo_commands.h"

#include "component_inspector.h"   // apply_component_state, keep_changed_components
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "logic_graph_panel.h"     // apply_logic_graph_text
#include "object_copies.h"
#include "objects_step.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "terrain_stamps.h"        // rebuild_terrain_stack
#include "transform_component.h"
#include "undo_redo_manager.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

using schizo::editor::EditorCommand;
using schizo::editor::ObjectsStep;

std::shared_ptr<schizo::scene::Entity> FindEntityById(
        const std::shared_ptr<schizo::scene::Scene>& scene, uint32_t id) {
    return scene && id ? scene->GetEntityById(id) : nullptr;
}

// ============================================================================
// Undo for a logic-graph edit.
//
// The graph round-trips through text (logic_to_text / logic_from_text), so an
// entry stores the whole graph before and after. That is fine here and would
// NOT be fine for terrain: a graph is a handful of nodes, a heightmap is
// megabytes. Same problem, different right answer.
// ============================================================================
void PushLogicGraphCommand(EditorState& editor_state,
                           schizo::editor::EcsSceneBridge* bridge,
                           const schizo::editor::CoalescedEdit& edit) {
    if (!bridge) return;
    const std::string before(edit.before.begin(), edit.before.end());
    const std::string after (edit.after.begin(),  edit.after.end());

    auto apply = [bridge](const std::string& text) {
        schizo::editor::apply_logic_graph_text(*bridge, text);
    };

    auto cmd = std::make_unique<schizo::editor::FunctionCommand>(
        [apply, after, &editor_state]()  { apply(after);  editor_state.editor_scene->MarkModified(); },
        [apply, before, &editor_state]() { apply(before); editor_state.editor_scene->MarkModified(); },
        "Edit logic graph");
    editor_state.undo_redo_manager.PushExecuted(std::move(cmd));   // the panel already applied it
}

// ============================================================================
// Undo for a terrain sculpt stroke.
//
// Two problems, and the second is the one that made this the last undo item.
//
// A stroke spans many frames while the mouse is held, so it must be coalesced
// like a gizmo drag — mouse-down to mouse-up is one entry.
//
// And a heightmap is big. Storing a full copy per stroke is the obvious
// implementation and the wrong one: at higher resolutions that is megabytes per
// entry, so a session of sculpting would quietly consume hundreds of MB. But a
// brush only touches a small disc. So the stroke keeps ONE transient full
// snapshot (cheap, and only while the mouse is down) and the entry that
// survives stores just the bounding rectangle of what actually changed.
//
// Returns false when nothing changed, so a click that sculpts nothing does not
// push a no-op onto the stack.
// ============================================================================
bool PushTerrainStrokeCommand(EditorState& editor_state,
                              const std::shared_ptr<schizo::scene::Scene>& scene,
                              uint32_t entity_id,
                              const std::vector<float>& before_heights,
                              const std::vector<uint8_t>& before_holes) {
    if (!scene || !entity_id) return false;
    auto ent = FindEntityById(scene, entity_id);
    if (!ent) return false;
    auto tc = ent->GetComponent<schizo::scene::TerrainComponent>();
    if (!tc) return false;

    const std::vector<float>& now_h = tc->Heights();
    if (now_h.size() != before_heights.size()) return false;   // resized mid-stroke

    const int n = tc->VertsPerSide();
    int x0 = n, x1 = -1, z0 = n, z1 = -1;
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x) {
            const size_t i = static_cast<size_t>(z) * n + x;
            if (now_h[i] != before_heights[i]) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (z < z0) z0 = z;
                if (z > z1) z1 = z;
            }
        }

    // Holes are a separate, cell-resolution mask; a hole brush changes no
    // heights at all, so it needs its own comparison or digging would be
    // silently un-undoable.
    const int res = tc->GetResolution();
    std::vector<uint8_t> now_holes(static_cast<size_t>(res) * res, 0);
    for (int z = 0; z < res; ++z)
        for (int x = 0; x < res; ++x)
            now_holes[static_cast<size_t>(z) * res + x] = tc->HasHole(x, z) ? 1u : 0u;
    const bool holes_changed = (now_holes != before_holes) && before_holes.size() == now_holes.size();

    if (x1 < x0 && !holes_changed) return false;   // the stroke did nothing

    // Copy out only the changed rectangle.
    struct Rect { int x0, z0, w, h; };
    Rect r{0, 0, 0, 0};
    std::vector<float> before_rect, after_rect;
    if (x1 >= x0) {
        r = Rect{x0, z0, x1 - x0 + 1, z1 - z0 + 1};
        before_rect.reserve(static_cast<size_t>(r.w) * r.h);
        after_rect.reserve(static_cast<size_t>(r.w) * r.h);
        for (int z = r.z0; z < r.z0 + r.h; ++z)
            for (int x = r.x0; x < r.x0 + r.w; ++x) {
                const size_t i = static_cast<size_t>(z) * n + x;
                before_rect.push_back(before_heights[i]);
                after_rect.push_back(now_h[i]);
            }
    }

    auto holes_before = holes_changed ? before_holes : std::vector<uint8_t>{};
    auto holes_after  = holes_changed ? now_holes    : std::vector<uint8_t>{};

    auto apply = [scene, entity_id, r, n, res](const std::vector<float>& rect,
                                               const std::vector<uint8_t>& holes) {
        auto e = FindEntityById(scene, entity_id);
        if (!e) return;
        auto t = e->GetComponent<schizo::scene::TerrainComponent>();
        if (!t || t->VertsPerSide() != n) return;   // resized since; refuse rather than corrupt
        if (!rect.empty()) {
            auto& h = t->MutableHeights();
            size_t k = 0;
            for (int z = r.z0; z < r.z0 + r.h; ++z)
                for (int x = r.x0; x < r.x0 + r.w; ++x)
                    h[static_cast<size_t>(z) * n + x] = rect[k++];
        }
        if (!holes.empty() && t->GetResolution() == res) {
            for (int z = 0; z < res; ++z)
                for (int x = 0; x < res; ++x)
                    t->SetHole(x, z, holes[static_cast<size_t>(z) * res + x] != 0);
            t->MarkAllDirty();          // a hole mask is compared whole, so it is
        } else if (!rect.empty()) {
            // Dirty only the cells the rect touches, so undoing a small stroke
            // rebuilds a few chunks instead of the entire terrain. The rect is
            // in VERTEX coords; a vertex influences the cells on either side.
            t->MarkDirtyRect(r.x0 - 1, r.z0 - 1, r.x0 + r.w, r.z0 + r.h);
        } else {
            t->MarkAllDirty();
        }
    };

    auto cmd = std::make_unique<schizo::editor::FunctionCommand>(
        [apply, after_rect, holes_after, &editor_state]() {
            apply(after_rect, holes_after);
            editor_state.editor_scene->MarkModified();
        },
        [apply, before_rect, holes_before, &editor_state]() {
            apply(before_rect, holes_before);
            editor_state.editor_scene->MarkModified();
        },
        "Sculpt terrain");
    editor_state.undo_redo_manager.PushExecuted(std::move(cmd));   // the stroke already applied it
    return true;
}

// One undo step for a terrain's stamps and splines (0.9.24): `before` -> as
// they are now. The ground follows by rebuilding from what lies beneath them.
void PushTerrainStackCommand(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                             uint32_t entity_id, std::vector<schizo::scene::TerrainStamp> before_stamps,
                             std::vector<schizo::scene::TerrainSpline> before_splines, const char* what) {
    auto e = FindEntityById(scene, entity_id);
    auto t = e ? e->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
    if (!t) return;
    std::weak_ptr<schizo::scene::Scene> wsc = scene;
    auto set = [wsc, entity_id, &editor_state](const std::vector<schizo::scene::TerrainStamp>& s,
                                               const std::vector<schizo::scene::TerrainSpline>& p) {
        if (auto en = FindEntityById(wsc.lock(), entity_id))
            if (auto tc = en->GetComponent<schizo::scene::TerrainComponent>()) {
                tc->MutableStamps() = s;
                tc->MutableSplines() = p;
                tc->MarkStackDirty();
                schizo::scene::rebuild_terrain_stack(*tc);
                editor_state.editor_scene->MarkModified();
            }
    };
    editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
        [set, as = t->Stamps(), ap = t->Splines()] { set(as, ap); },
        [set, bs = std::move(before_stamps), bp = std::move(before_splines)] { set(bs, bp); }, what));
    editor_state.editor_scene->MarkModified();
}

// ============================================================================
// Undo for reparenting in the hierarchy.
//
// Dragging one entity onto another rewrites the scene graph, and it was the
// easiest edit in the editor to do by accident -- a drag that lands one row off
// silently restructures the scene. Recording the OLD parent makes that
// recoverable.
//
// Entities are resolved by id at apply time, not captured, so an entity deleted
// and restored by an undo of its own still resolves.
// ============================================================================
void PushReparentCommand(EditorState& editor_state,
                         const std::shared_ptr<schizo::scene::Scene>& scene,
                         uint32_t child_id,
                         uint32_t old_parent_id,
                         uint32_t new_parent_id) {
    if (!scene || !child_id || old_parent_id == new_parent_id) return;

    auto set_parent = [scene](uint32_t cid, uint32_t pid) {
        auto c = FindEntityById(scene, cid);
        if (!c) return;
        c->SetParent(pid ? FindEntityById(scene, pid) : nullptr);
    };

    auto child = FindEntityById(scene, child_id);
    const std::string label = "Reparent " + (child ? child->GetName() : std::string("entity"));

    auto cmd = std::make_unique<schizo::editor::FunctionCommand>(
        [set_parent, child_id, new_parent_id, &editor_state]() {
            set_parent(child_id, new_parent_id);
            editor_state.editor_scene->MarkModified();
        },
        [set_parent, child_id, old_parent_id, &editor_state]() {
            set_parent(child_id, old_parent_id);
            editor_state.editor_scene->MarkModified();
        },
        label, /*stop_takes_it_back=*/true);
    editor_state.undo_redo_manager.PushExecuted(std::move(cmd));   // the drop already applied it
}

// ============================================================================
// Undo for a gizmo drag.
//
// Moving something is the most common edit in any editor, and it was not
// undoable. The gizmo already has explicit BeginDrag/EndDrag, so unlike
// inspector fields there is no coalescing to infer — the gesture boundaries are
// stated by the code. Capture on begin, push on release.
//
// Looks the entity up by id at apply time rather than capturing a pointer: it
// may have been deleted and restored by an undo of its own since this entry was
// recorded.
// ============================================================================
void PushGizmoTransformCommand(EditorState& editor_state,
                               const std::shared_ptr<schizo::scene::Scene>& scene,
                               uint32_t entity_id,
                               const glm::vec3& before_pos,
                               const glm::quat& before_rot,
                               const glm::vec3& before_scale) {
    if (!scene || !entity_id) return;
    auto ent = FindEntityById(scene, entity_id);
    if (!ent) return;
    auto* t = ent->GetTransform();
    if (!t) return;

    const glm::vec3 after_pos   = t->GetLocalPosition();
    const glm::quat after_rot   = t->GetLocalRotation();
    const glm::vec3 after_scale = t->GetLocalScale();

    // A click that selects without moving anything is not an edit. Recording it
    // would put no-ops on the undo stack, which reads as Ctrl+Z being broken.
    const float eps = 1e-5f;
    const bool moved =
        glm::length(after_pos   - before_pos)   > eps ||
        glm::length(after_scale - before_scale) > eps ||
        std::fabs(std::fabs(glm::dot(after_rot, before_rot)) - 1.0f) > eps;
    if (!moved) return;

    auto apply = [scene, entity_id](const glm::vec3& p, const glm::quat& r, const glm::vec3& sc) {
        auto e = FindEntityById(scene, entity_id);
        if (!e) return;
        if (auto* tr = e->GetTransform()) {
            tr->SetLocalPosition(p);
            tr->SetLocalRotation(r);
            tr->SetLocalScale(sc);
        }
    };

    auto cmd = std::make_unique<schizo::editor::FunctionCommand>(
        [apply, after_pos, after_rot, after_scale, &editor_state]() {
            apply(after_pos, after_rot, after_scale);
            editor_state.editor_scene->MarkModified();
        },
        [apply, before_pos, before_rot, before_scale, &editor_state]() {
            apply(before_pos, before_rot, before_scale);
            editor_state.editor_scene->MarkModified();
        },
        "Move " + ent->GetName(), /*stop_takes_it_back=*/true);
    // Already applied by the drag itself.
    editor_state.undo_redo_manager.PushExecuted(std::move(cmd));
}

// ============================================================================
// Undo for an edit in the Inspector's Gameplay Components.
//
// The edit arrives already coalesced — one entry per drag, not one per frame
// (edit_coalescer.h) — and holds the changed components before and after it.
// Both directions put stored bytes back, which works for ANY authorable
// component with no per-component code, the same property that made play-mode
// change keeping cheap.
//
// The step holds the OBJECT, as deleting does, and its components are looked up
// when it is applied: a delete and its undo give the same object a new ECS
// entity, so an id kept from before would write into nothing.
// ============================================================================
void PushComponentEditCommand(EditorState& editor_state, schizo::editor::CoalescedEdit edit) {
    if (!editor_state.ecs_bridge || !editor_state.editor_scene) return;
    // No two objects have the same number, in whichever scene they are.
    auto object = FindEntityById(editor_state.editor_scene->GetScene(), edit.entity_id);
    const bool in_prefab = !object;                         // the one open in the Inspector
    if (in_prefab) object = FindEntityById(editor_state.prefab_stage, edit.entity_id);
    if (!object) return;
    const std::string what = schizo::editor::keep_changed_components(edit);

    auto apply = [&editor_state, object, in_prefab](const std::vector<uint8_t>& state) {
        auto* bridge = in_prefab ? editor_state.prefab_bridge.get() : editor_state.ecs_bridge;
        if (!bridge || !schizo::editor::apply_component_state(*bridge, *object, state))
            editor_state.set_status("Nothing changed: " + object->GetName() + (in_prefab ? " is not in the open prefab" : " is not in this scene"));
        else if (in_prefab)
            editor_state.prefab_dirty = true;
        else
            editor_state.editor_scene->MarkModified();
    };
    // Already applied by the widget as the user dragged it. Routing this
    // through ExecuteCommand would re-apply it -- harmless for an idempotent
    // write, wrong in principle, and wrong outright the moment a command is not
    // idempotent.
    editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
        [apply, after = edit.after]() { apply(after); },
        [apply, before = edit.before]() { apply(before); },
        what + " (" + object->GetName() + ")", /*stop_takes_it_back=*/!in_prefab));
}

// ============================================================================
// Undo for objects that are made or deleted (objects_step.h).
//
// What the editor does besides, each time they come into the scene or leave it --
// so also when undo or redo does that.
// ============================================================================
static ObjectsStep::Changed FollowObjects(EditorState& st, const std::shared_ptr<schizo::scene::Scene>& scene, bool select) {
    return [&st, in = std::weak_ptr<schizo::scene::Scene>(scene), select](const ObjectsStep::Objects& objects, bool here) {
        const auto scene = in.lock();
        const bool prefab = scene == st.prefab_stage;   // the prefab open in the Inspector: a scene of its own
        if (!scene || (!prefab && scene != st.editor_scene->GetScene())) return;   // one that is closed by now
        uint32_t& selected = prefab ? st.prefab_selected_id : st.selected_entity_id;
        for (const auto& o : objects)
            if (!here && selected == o->GetId()) selected = prefab ? st.prefab_root_id : 0;
        if (here && select && !objects.empty()) selected = objects.front()->GetId();
        if (prefab) { st.prefab_dirty = true; return; }

        st.editor_scene->MarkModified();
        auto* play = st.scene_playback_manager.get();
        if (!play || !play->IsPlaying()) return;
        for (const auto& o : objects) {
            if (!here) play->RemoveBodyForEntity(o->GetId());
            else if (o->IsActiveInHierarchy() && o.get() != play->GetPlayerEntity()) play->AddRuntimeBody(o);
        }
    };
}

// Two changes as one step; the first can be missing.
static std::unique_ptr<EditorCommand> Together(std::unique_ptr<EditorCommand> first, std::unique_ptr<EditorCommand> second,
                                               const std::string& what) {
    if (!first) return second;
    std::vector<std::unique_ptr<EditorCommand>> both;
    both.push_back(std::move(first));
    both.push_back(std::move(second));
    return std::make_unique<schizo::editor::CommandGroup>(std::move(both), what);
}

std::vector<std::shared_ptr<schizo::scene::Entity>> AddObjects(
        EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene, const std::string& what,
        const std::function<void()>& make, bool select, std::unique_ptr<EditorCommand> with) {
    ObjectsStep::Objects made;
    if (!scene) return made;
    if (with) with->Execute();
    // IDs count up, so whatever `make` adds has a higher one than all that is there.
    uint32_t last = 0;
    for (const auto& o : scene->GetEntities()) last = std::max(last, o->GetId());
    make();
    for (const auto& o : scene->GetEntities())
        if (o->GetId() > last) made.push_back(o);
    if (made.empty()) {
        if (with) with->Undo();
        return made;
    }

    const auto changed = FollowObjects(editor_state, scene, select);
    changed(made, true);
    editor_state.undo_redo_manager.PushExecuted(Together(std::move(with),
        std::make_unique<ObjectsStep>(ObjectsStep::Kind::Made, scene, made, what, changed, scene != editor_state.prefab_stage), what));
    spdlog::info("{}: {} (ID: {}){}", what, made.front()->GetName(), made.front()->GetId(),
                 made.size() > 1 ? " and " + std::to_string(made.size() - 1) + " more" : "");
    return made;
}

void DeleteObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                   const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects, std::string what,
                   std::unique_ptr<EditorCommand> with) {
    const auto all = scene ? scene->WithAllBelow(objects).objects.size() : 0;
    if (all == 0) return;
    const bool plain = !with;      // the objects are what it is about, not a part of something else
    if (what.empty()) what = "Delete " + (objects.size() == 1 ? objects.front()->GetName() : std::to_string(objects.size()) + " objects");
    if (plain && all > objects.size()) what += " and " + std::to_string(all - objects.size()) + " below";
    editor_state.undo_redo_manager.ExecuteCommand(Together(std::move(with),
        std::make_unique<ObjectsStep>(ObjectsStep::Kind::Deleted, scene, objects, what, FollowObjects(editor_state, scene, plain),
                                      scene != editor_state.prefab_stage), what));
    if (plain && all > objects.size()) editor_state.set_status(what + " -- Ctrl+Z brings all of it back");
    spdlog::info("{}", what);
}

// ============================================================================
// Duplicate, Copy and Paste (object_copies.h).
// ============================================================================

void DuplicateObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                      const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects) {
    if (objects.empty()) return;
    const std::string what = objects.size() == 1 ? objects.front()->GetName() : std::to_string(objects.size()) + " objects";
    AddObjects(editor_state, scene, "Duplicate " + what,
               [&] { schizo::editor::copy_beside(scene, objects, 1, editor_state.bridge_of(scene)); });
}

// Onto the clipboard. False when there is nothing to copy: then it has what it had.
static bool TakeCopy(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                     const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects) {
    if (!scene) return false;
    auto copied = schizo::editor::copy_objects(*scene, objects, editor_state.bridge_of(scene), editor_state.moved_by(scene));
    if (copied.empty()) return false;
    ImGui::SetClipboardText(editor_state.clipboard.put(std::move(copied)).c_str());
    return true;
}

void CopyObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                 const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects) {
    if (TakeCopy(editor_state, scene, objects)) editor_state.set_status("Copied " + editor_state.clipboard.copied().what);
}

void CutObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects) {
    if (!TakeCopy(editor_state, scene, objects)) return;
    const std::string what = "Cut " + editor_state.clipboard.copied().what;
    editor_state.set_status(what);
    DeleteObjects(editor_state, scene, objects, what);
}

std::string LookAtClipboard(EditorState& editor_state) {
    const char* text = ImGui::GetClipboardText();
    return text ? editor_state.clipboard.look(text) : std::string();
}

void PasteObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                  const std::shared_ptr<schizo::scene::Entity>& parent) {
    const std::string note = LookAtClipboard(editor_state);
    const auto& copied = editor_state.clipboard.copied();
    const auto made = AddObjects(editor_state, scene, "Paste " + copied.what, [&] {
        schizo::editor::paste_objects(scene, copied, editor_state.bridge_of(scene), parent, editor_state.moved_by(scene));
    });
    editor_state.set_status(!note.empty()    ? note
                            : !made.empty()  ? "Pasted " + copied.what
                            : copied.empty() ? std::string("Nothing has been copied yet")
                                             : copied.what + " could not be pasted: the Output panel says why");
}
