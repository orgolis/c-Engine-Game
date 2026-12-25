#include "undo_commands.h"

#include "component_inspector.h"   // apply_component_state, keep_changed_components
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "grid_change.h"
#include "logic_graph_panel.h"     // apply_logic_graph_text
#include "material_asset_cache.h"
#include "object_copies.h"
#include "objects_step.h"
#include "prefabs.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "scene_serializer.h"
#include "terrain_stamps.h"        // rebuild_terrain_stack
#include "transform_component.h"
#include "undo_redo_manager.h"

#include <imgui.h>
#include <imgui_internal.h>        // GetActiveID
#include <spdlog/spdlog.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

using gws::assets::MaterialDesc;
using schizo::editor::EditorCommand;
using schizo::editor::FieldChange;
using schizo::editor::FieldChanges;
using schizo::editor::FieldGesture;
using schizo::editor::FunctionCommand;
using schizo::editor::GridChange;
using schizo::editor::ObjectChange;
using schizo::editor::ObjectsStep;
using schizo::editor::ObjectState;
using schizo::editor::SceneSerializer;
using schizo::scene::Entity;
using schizo::scene::Scene;
using schizo::scene::TerrainComponent;

std::shared_ptr<schizo::scene::Entity> FindEntityById(
        const std::shared_ptr<schizo::scene::Scene>& scene, uint32_t id) {
    return scene && id ? scene->GetEntityById(id) : nullptr;
}

// ============================================================================
// Undo for an object that is changed.
//
// The step holds the OBJECT, as deleting does, and asks each time whether it is still
// where it was: deleted meanwhile, or in a prefab that is no longer the open one, it is
// left alone. No two objects have the same number, in whichever scene they are.
// ============================================================================
static std::shared_ptr<Scene> SceneOf(const EditorState& st, bool in_prefab) {
    return in_prefab ? st.prefab_stage : st.editor_scene->GetScene();
}

static bool InPrefab(const EditorState& st, const Entity& object) {
    return st.prefab_stage && st.prefab_stage->GetEntityById(object.GetId()).get() == &object;
}

static bool Playing(const EditorState& st) { return st.scene_playback_manager && st.scene_playback_manager->IsPlaying(); }

static std::unique_ptr<EditorCommand> ObjectStep(EditorState& st, const std::shared_ptr<Entity>& object, const std::string& what,
                                                 ObjectAction redo, ObjectAction undo, bool stop_takes_it_back) {
    const bool in_prefab = InPrefab(st, *object);
    // One that Play has made is gone after Stop, and what was done to it with it.
    stop_takes_it_back |= !in_prefab && Playing(st) && st.scene_playback_manager->BeforePlay().newer(*object);
    const auto run = [&st, object, in_prefab](const ObjectAction& action) {
        if (FindEntityById(SceneOf(st, in_prefab), object->GetId()) != object) {
            st.set_status("Nothing changed: " + object->GetName() + (in_prefab ? " is not in the open prefab" : " is not in this scene"));
        } else if (in_prefab && !PrefabStageIsCurrent(st)) {
            st.set_status("Nothing changed: " + st.prefab_edit_path + " is another file by now");
        } else {
            action(*object);
            if (in_prefab) PrefabChanged(st);
            else           st.editor_scene->MarkModified();
        }
    };
    return std::make_unique<FunctionCommand>([run, redo = std::move(redo)] { run(redo); },
                                             [run, undo = std::move(undo)] { run(undo); }, what, stop_takes_it_back);
}

// `of_open_edit`: the step of an edit that is complete now. Another one may have begun in the
// same frame, and goes on.
static void Push(EditorState& st, std::unique_ptr<EditorCommand> step, bool of_open_edit) {
    if (of_open_edit) st.undo_redo_manager.PushFinished(std::move(step));
    else              st.undo_redo_manager.PushExecuted(std::move(step));
}

void PushObjectStep(EditorState& st, const std::shared_ptr<Entity>& object, const std::string& what,
                    ObjectAction redo, ObjectAction undo, bool stop_takes_it_back) {
    st.undo_redo_manager.PushExecuted(ObjectStep(st, object, what, std::move(redo), std::move(undo), stop_takes_it_back));
}

// The steps for a change of an object. `began`: what World Streaming had moved the world by when
// the first of it was made.
static void PushChange(EditorState& st, const std::shared_ptr<Entity>& object, ObjectChange change, const std::string& what,
                       const glm::vec3& began, bool of_open_edit) {
    const bool in_prefab = InPrefab(st, *object);
    const auto moved = [&st, in_prefab] { return st.moved_by(SceneOf(st, in_prefab)); };
    // The world was moved in the middle of the drag: then its two ends are not in the same place.
    if (moved() != began) std::erase_if(change.fields, [](const FieldChange& c) { return c.key == "TRANSFORM_POS"; });

    const auto one = [&](ObjectChange part, bool stop_takes_it_back) {
        if (part.empty()) return;
        const std::string name = what.empty() ? part.name(object->GetName()) : what;
        const auto put = [&st, moved, began, part = std::make_shared<const ObjectChange>(std::move(part))](bool after) {
            return [&st, moved, began, part, after](Entity& o) {
                if (!part->apply(o, after, moved() - began))
                    spdlog::warn("Undo: not every setting of '{}' came back as it was", o.GetName());
                if (std::any_of(part->fields.begin(), part->fields.end(), [](const FieldChange& c) { return c.key == "SCRIPT_PATH"; }))
                    st.script_system.force_reload(o.GetId());
            };
        };
        Push(st, ObjectStep(st, object, name, put(true), put(false), stop_takes_it_back), of_open_edit);
    };
    // Where an object is and a few things more Stop gives back by itself, and the rest stays as
    // Play has changed it. So they are steps of their own.
    if (!in_prefab && Playing(st)) {
        const bool look = st.scene_playback_manager->BeforePlay().keeps(*object);
        ObjectChange back;
        auto& f = change.fields;
        const auto rest = std::stable_partition(f.begin(), f.end(), [&](const FieldChange& c) { return !schizo::editor::stop_gives_back(c.key, look); });
        back.fields.assign(std::make_move_iterator(rest), std::make_move_iterator(f.end()));
        f.erase(rest, f.end());
        one(std::move(back), true);
    }
    one(std::move(change), false);
}

// The same for the scene's own settings.
static void PushSceneChange(EditorState& st, const FieldChanges& changes) {
    if (changes.empty()) return;
    const auto put = [&st, scene = std::weak_ptr<Scene>(st.editor_scene->GetScene()), changes](bool after) {
        return [&st, scene, changes, after] {
            const auto it = scene.lock();
            if (!it || it != st.editor_scene->GetScene()) return;
            if (!SceneSerializer::ChangeEnvironment(*it, changes, after)) spdlog::warn("Undo: not every setting of the scene came back as it was");
            st.editor_scene->MarkModified();
        };
    };
    Push(st, std::make_unique<FunctionCommand>(put(true), put(false), schizo::editor::name_of(changes)), /*of_open_edit=*/true);
}

// An edit of an object's lines, or of the scene's, is complete (field_edits.h).
static void PushGesture(EditorState& st, FieldGesture::Step step) {
    if (step.object == 0) return PushSceneChange(st, step.changes);
    auto object = FindEntityById(st.editor_scene->GetScene(), step.object);
    if (!object) object = FindEntityById(st.prefab_stage, step.object);
    if (object) PushChange(st, object, {std::move(step.changes), {}, {}}, {}, st.object_edits_moved, /*of_open_edit=*/true);
}

UndoScope::UndoScope(EditorState& st, std::shared_ptr<Entity> object)
    : st_(st), object_(std::move(object)), scene_(object_ ? nullptr : st.editor_scene->GetScene()), before_(now()) {}

ObjectState UndoScope::now() const {
    return object_ ? ObjectState::of(*object_) : ObjectState{SceneSerializer::WriteEnvironment(*scene_), {}};
}

UndoScope::~UndoScope() {
    if (const ImGuiID id = ImGui::GetActiveID()) st_.last_widget = id;
    if (left_out_) return;
    const ObjectState after = now();
    const glm::vec3 moved = object_ ? st_.moved_by(SceneOf(st_, InPrefab(st_, *object_))) : glm::vec3(0.0f);
    if (after.components != before_.components) {
        // One click, so what was going on before it is complete.
        PushChange(st_, object_, ObjectChange::between(before_, after), {}, moved, /*of_open_edit=*/false);
        return;
    }
    const bool went_on = st_.object_edits.going_on();
    auto step = st_.object_edits.update(object_ ? object_->GetId() : 0, st_.last_widget, before_.settings, after.settings, ImGui::IsAnyItemActive());
    const bool complete = step.has_value();
    if (step) PushGesture(st_, std::move(*step));
    if (complete || !went_on) st_.object_edits_moved = moved;
}

void EditObject(EditorState& st, const std::shared_ptr<Entity>& object, const std::function<void()>& change, const std::string& what) {
    if (!object) return;
    st.undo_redo_manager.FinishOpenEdits();
    const ObjectState before = ObjectState::of(*object);
    change();
    auto made = ObjectChange::between(before, ObjectState::of(*object));
    if (made.empty()) return;
    const bool in_prefab = InPrefab(st, *object);
    if (in_prefab) PrefabChanged(st);
    else           st.editor_scene->MarkModified();
    PushChange(st, object, std::move(made), what, st.moved_by(SceneOf(st, in_prefab)), /*of_open_edit=*/false);
}

void EditScene(EditorState& st, const std::function<void()>& change) {
    st.undo_redo_manager.FinishOpenEdits();
    const auto scene = st.editor_scene->GetScene();
    const std::string before = SceneSerializer::WriteEnvironment(*scene);
    change();
    const FieldChanges changes = schizo::editor::changed_fields(before, SceneSerializer::WriteEnvironment(*scene));
    if (changes.empty()) return;
    st.editor_scene->MarkModified();
    PushSceneChange(st, changes);
}

// `object`: its number, or 0 for what belongs to no object.
static bool IsOpen(const EditorState& st, uint32_t object, const std::string& what) {
    const ImGuiID id = ImGui::GetActiveID();
    const auto& e = st.value_edit;
    return e.finish && e.object == object && e.what == what && (id == 0 || e.widget == 0 || e.widget == id);
}

static void Begin(EditorState& st, uint32_t object, const std::string& what, std::function<void()> finish, bool brush) {
    st.undo_redo_manager.FinishOpenEdits();
    st.value_edit = {object, brush ? 0 : ImGui::GetActiveID(), what, std::move(finish)};
}

bool IsOpenEdit(const EditorState& st, const Entity& object, const std::string& what) { return IsOpen(st, object.GetId(), what); }

void BeginEdit(EditorState& st, const Entity& object, const std::string& what, std::function<void()> finish, bool brush) {
    Begin(st, object.GetId(), what, std::move(finish), brush);
}

void FinishEdits(EditorState& st) {
    FinishGizmoDrag(st);
    if (auto edit = st.field_edits.flush()) PushComponentEditCommand(st, std::move(*edit));
    if (auto step = st.object_edits.finish()) PushGesture(st, std::move(*step));
    if (const auto finish = std::exchange(st.value_edit.finish, {})) finish();
}

void DropEdits(EditorState& st) {
    st.field_edits.cancel();
    st.object_edits.drop();
    st.value_edit.finish = {};
}

void EndEditFrame(EditorState& st) {
    if (auto edit = st.field_edits.end_frame()) PushComponentEditCommand(st, std::move(*edit));
    if (auto step = st.object_edits.end_frame()) PushGesture(st, std::move(*step));
    if (st.value_edit.finish && !ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) st.undo_redo_manager.FinishOpenEdits();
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
// Undo for a terrain's ground and the paint on it.
//
// These maps are big: megabytes at the higher resolutions, and a whole one in each step would
// be hundreds of them after an hour of sculpting. A brush touches a small part. So a step keeps
// the rectangle that has changed (grid_change.h), and a whole copy is only there while a stroke
// goes on.
// ============================================================================
void PushGroundStep(EditorState& st, const std::shared_ptr<Entity>& terrain, const std::string& what,
                    const std::vector<float>& heights, const std::vector<uint8_t>& holes) {
    const auto now = terrain->GetComponent<TerrainComponent>();
    if (!now) return;
    const TerrainComponent& is = *now;
    // The holes are a map of their own: the brush that digs them changes no height.
    struct Ground { GridChange<float> heights; GridChange<uint8_t> holes; };
    const auto changed = std::make_shared<const Ground>(Ground{GridChange<float>::between(heights, is.Heights(), is.VertsPerSide()),
                                                               GridChange<uint8_t>::between(holes, is.Holes(), is.GetResolution())});
    if (changed->heights.empty() && changed->holes.empty()) return;
    const auto put = [changed](bool after) {
        return [changed, after](Entity& o) {
            const auto t = o.GetComponent<TerrainComponent>();
            if (!t) return;
            const auto& [h, gaps] = *changed;
            // Only the cells it touches are built again. A vertex belongs to those on either side.
            if (h.put(t->MutableHeights(), after))  t->MarkDirtyRect(h.x - 1, h.z - 1, h.x + h.w, h.z + h.h);
            if (gaps.put(t->MutableHoles(), after)) t->MarkDirtyRect(gaps.x, gaps.z, gaps.x + gaps.w, gaps.z + gaps.h);
        };
    };
    PushObjectStep(st, terrain, what, put(true), put(false));
}

void PushPaintStep(EditorState& st, const std::shared_ptr<Entity>& terrain, const std::string& what, const std::vector<uint8_t>& paint) {
    const auto now = terrain->GetComponent<TerrainComponent>();
    if (!now) return;
    const TerrainComponent& is = *now;
    const auto changed = std::make_shared<const GridChange<uint8_t>>(
        GridChange<uint8_t>::between(paint, is.Splat(), is.SplatResolution(), schizo::scene::kSplatChannels));
    if (changed->empty()) return;
    const auto put = [changed](bool after) {
        return [changed, after](Entity& o) {
            if (const auto t = o.GetComponent<TerrainComponent>(); t && changed->put(t->MutableSplat(), after))
                t->MarkSplatRect(changed->x, changed->z, changed->x + changed->w - 1, changed->z + changed->h - 1);
        };
    };
    PushObjectStep(st, terrain, what, put(true), put(false));
}

// Two resolutions have no rectangle in common, so here it is the whole ground, and the paint
// as well when shapes stand on it: with another size theirs is somewhere else.
void ResizeTerrain(EditorState& st, const std::shared_ptr<Entity>& terrain, int resolution, float size) {
    const auto now = terrain->GetComponent<TerrainComponent>();
    if (!now) return;
    struct Ground {
        int                  resolution;
        float                size;
        std::vector<float>   heights, beneath, built;            // the last two: terrain_stamps.h
        std::vector<uint8_t> holes, paint, paint_beneath, paint_built;
    };
    const TerrainComponent& is = *now;
    const auto before = std::make_shared<Ground>(Ground{is.GetResolution(), is.GetSize(), is.Heights(), is.StackBaseHeights(), is.StackLastHeights(), is.Holes(), {}, {}, {}});
    if (is.HasStack()) {
        before->paint         = is.Splat();
        before->paint_beneath = is.StackBaseSplat();
        before->paint_built   = is.StackLastSplat();
    }
    const auto resize = [resolution, size](Entity& o) {
        const auto t = o.GetComponent<TerrainComponent>();
        if (!t) return;
        t->Refit(resolution, size);
        schizo::scene::rebuild_terrain_stack(*t);
    };
    resize(*terrain);
    st.editor_scene->MarkModified();
    PushObjectStep(st, terrain, "Resize the terrain", resize, [before](Entity& o) {
        const auto t = o.GetComponent<TerrainComponent>();
        if (!t) return;
        t->Resize(before->resolution, before->size);
        t->MutableHeights()   = before->heights;
        t->MutableHoles()     = before->holes;
        t->StackBaseHeights() = before->beneath;
        t->StackLastHeights() = before->built;
        t->SetStackBuiltVersion(t->StackVersion());
        if (before->paint.empty()) return;
        t->MutableSplat()   = before->paint;
        t->StackBaseSplat() = before->paint_beneath;
        t->StackLastSplat() = before->paint_built;
        t->MarkSplatDirty();
    });
}

// ============================================================================
// Undo for a material file.
//
// The file is no part of a scene and everything that uses it shares it, so the step holds its
// path. In a drag the change is in memory only (MaterialAssetCache::set), and the file is
// written once, at its end.
// ============================================================================
static void PutMaterial(EditorState& st, const std::string& path, const MaterialDesc& from, const MaterialDesc& to) {
    const MaterialDesc* now = st.material_assets->get(path);
    if (!now)                                      st.set_status("Nothing changed: " + path + " cannot be read");
    else if (*now != from)                         st.set_status("Nothing changed: " + path + " is another file by now");
    else if (!st.material_assets->save(path, to))  st.set_status("Nothing changed: " + path + " cannot be written");
}

void EditMaterial(EditorState& st, const std::string& path, const MaterialDesc& now) {
    const MaterialDesc* is = st.material_assets ? st.material_assets->get(path) : nullptr;
    if (!is) return;
    const std::string what = "Edit " + path;
    if (!IsOpen(st, 0, what))
        Begin(st, 0, what, [&st, path, what, before = *is] {
            const MaterialDesc* is_now = st.material_assets->get(path);
            if (!is_now || *is_now == before) return;
            const MaterialDesc after = *is_now;
            if (!st.material_assets->save(path, after)) {
                st.material_assets->set(path, before);       // what is seen is what the file says
                st.set_status("Nothing changed: " + path + " cannot be written");
                return;
            }
            Push(st, std::make_unique<FunctionCommand>([&st, path, before, after] { PutMaterial(st, path, before, after); },
                                                       [&st, path, before, after] { PutMaterial(st, path, after, before); }, what), /*of_open_edit=*/true);
        }, /*brush=*/false);
    st.material_assets->set(path, now);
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
// The gizmo has a beginning and an end of its own, so there is nothing to infer: where the
// object was is kept when the drag begins. The step is made when the mouse is let go, and
// when Play begins or ends meanwhile -- what Play has made of the object is no part of it.
// ============================================================================
void FinishGizmoDrag(EditorState& st) {
    if (!std::exchange(st.gizmo_dragging, false)) return;
    st.transform_gizmo.EndDrag();
    st.gizmo_axis = 0;
    const auto scene = st.editor_scene->GetScene();
    const auto object = FindEntityById(scene, std::exchange(st.gizmo_undo_entity, 0u));
    if (!object || st.moved_by(scene) != st.gizmo_undo_moved) return;

    struct Place { glm::vec3 position; glm::quat rotation; glm::vec3 scale; };
    const Place was{st.gizmo_undo_position, st.gizmo_undo_rotation, st.gizmo_undo_scale};
    const auto& t = *std::as_const(*object).GetTransform();
    const Place is{t.GetLocalPosition(), t.GetLocalRotation(), t.GetLocalScale()};

    // A click that selects without moving anything is not an edit. Recording it
    // would put no-ops on the undo stack, which reads as Ctrl+Z being broken.
    const float eps = 1e-5f;
    const bool moved  = glm::length(is.position - was.position) > eps;
    const bool scaled = glm::length(is.scale - was.scale) > eps;
    const bool turned = std::fabs(std::fabs(glm::dot(is.rotation, was.rotation)) - 1.0f) > eps;
    if (!moved && !scaled && !turned) return;

    const auto put = [&st, scene, then = st.gizmo_undo_moved](const Place& p) {
        return [&st, scene, then, p](Entity& o) {
            auto& to = *o.GetTransform();
            to.SetLocalPosition(o.GetParent() ? p.position : p.position + st.moved_by(scene) - then);
            to.SetLocalRotation(p.rotation);
            to.SetLocalScale(p.scale);
        };
    };
    PushObjectStep(st, object, (moved ? "Move " : turned ? "Rotate " : "Scale ") + object->GetName(), put(is), put(was),
                   /*stop_takes_it_back=*/true);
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
// The components are looked up when it is applied: a delete and its undo give the
// same object a new ECS entity, so an id kept from before would write into nothing.
// ============================================================================
void PushComponentEditCommand(EditorState& editor_state, schizo::editor::CoalescedEdit edit) {
    if (!editor_state.ecs_bridge || !editor_state.editor_scene) return;
    auto object = FindEntityById(editor_state.editor_scene->GetScene(), edit.entity_id);
    const bool in_prefab = !object;                         // the one open in the Inspector
    if (in_prefab) object = FindEntityById(editor_state.prefab_stage, edit.entity_id);
    if (!object) return;
    const std::string what = schizo::editor::keep_changed_components(edit);

    const auto put = [&editor_state, in_prefab](std::vector<uint8_t> state) {
        return [&editor_state, in_prefab, state = std::move(state)](Entity& o) {
            auto* bridge = in_prefab ? editor_state.prefab_bridge.get() : editor_state.ecs_bridge;
            if (bridge) schizo::editor::apply_component_state(*bridge, o, state);
        };
    };
    Push(editor_state, ObjectStep(editor_state, object, what + " (" + object->GetName() + ")", put(std::move(edit.after)),
                                  put(std::move(edit.before)), /*stop_takes_it_back=*/!in_prefab), /*of_open_edit=*/true);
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
        if (prefab) { PrefabChanged(st); return; }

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
