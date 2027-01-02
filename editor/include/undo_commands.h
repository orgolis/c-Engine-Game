#pragma once

// ============================================================================
// What the editor puts on its undo stack. Why each entry holds what it holds
// stands with it in undo_commands.cpp.
// ============================================================================

#include "edit_coalescer.h"
#include "grid_change.h"
#include "object_edits.h"
#include "terrain_component.h"
#include "undo_redo_manager.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct EditorState;                                    // editor_state.h
namespace gws::assets { struct MaterialDesc; }
namespace schizo::scene { class Entity; class Scene; }
namespace schizo::editor { class EcsSceneBridge; }

std::shared_ptr<schizo::scene::Entity> FindEntityById(
        const std::shared_ptr<schizo::scene::Scene>& scene, uint32_t id);

// ---- an object that exists is changed ----

/// Stands round the widgets for an object, or without one for the scene's own settings (sky,
/// fog, wind): whatever they change on it becomes an undo step, one for a whole drag. The
/// widgets themselves do nothing for it.
class UndoScope {
public:
    UndoScope(EditorState& st, std::shared_ptr<schizo::scene::Entity> object);
    ~UndoScope();
    UndoScope(const UndoScope&) = delete;
    UndoScope& operator=(const UndoScope&) = delete;

    /// What changes in this frame has a step of its own.
    void leave_out() { left_out_ = true; }

private:
    schizo::editor::ObjectState now() const;

    EditorState&                           st_;
    std::shared_ptr<schizo::scene::Entity> object_;
    std::shared_ptr<schizo::scene::Scene>  scene_;      // without an object
    schizo::editor::ObjectState            before_;
    bool                                   left_out_ = false;
};

/// The same change to several objects, as one undo step.
void EditObjects(EditorState& st, const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects,
                 const std::function<void(schizo::scene::Entity&)>& change, const std::string& what);

/// The same for a change that is made at once, anywhere in the editor: runs it, and what it
/// has changed on the object is one step. `what` names it; else its name is worked out.
void EditObject(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& object,
                const std::function<void()>& change, const std::string& what = {});
/// And for the scene's own settings: the sky, the fog.
void EditScene(EditorState& st, const std::function<void()>& change);

/// An object as it was before something changed it that does not say what: an extension.
struct ObjectWas {
    std::shared_ptr<schizo::scene::Entity> object;
    schizo::editor::ObjectState            state;
    std::vector<std::uint8_t>              gameplay;      // its gameplay components
    glm::vec3                              moved{0.0f};   // by World Streaming

    static ObjectWas now(const EditorState& st, std::shared_ptr<schizo::scene::Entity> object);
    bool             differs(const EditorState& st) const;
};
/// Everything that is different on these objects since then is one undo step. It leaves what is
/// being changed by hand open. Returns on how many of them something is.
std::size_t PushChangesSince(EditorState& st, const std::vector<ObjectWas>& before, const std::string& what);

/// A step with functions of its own, for what an object's text does not have (its ground, its
/// plants, its path). They are given the object when it is where it was: in the open scene, or
/// in the prefab that is open in the Inspector, whose file is then written. Otherwise nothing
/// happens, and the status line says why. The change has been made already.
/// `stop_takes_it_back`, `bytes`: see EditorCommand.
using ObjectAction = std::function<void(schizo::scene::Entity&)>;
void PushObjectStep(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& object, const std::string& what,
                    ObjectAction redo, ObjectAction undo, bool stop_takes_it_back = false, std::size_t bytes = 0);

/// What a value takes that is a list of plain numbers; 0 for any other.
template <class T>
std::size_t ListBytes(const T& value) {
    if constexpr (requires { value.size(); typename T::value_type; }) return value.size() * sizeof(typename T::value_type);
    else return 0;
}

/// Whether this is what is being changed by hand, with the widget that is in use now.
bool IsOpenEdit(const EditorState& st, const schizo::scene::Entity& object, const std::string& what);
/// It is, from now on: `finish` makes the step when it is over. `brush`: it is made with the
/// mouse in the viewport and with no widget, until the button is let go.
void BeginEdit(EditorState& st, const schizo::scene::Entity& object, const std::string& what, std::function<void()> finish, bool brush = false);

/// For such a value that a widget or a brush changes. Call it in each frame before it is
/// changed: a whole drag is one step. `get` reads the value from the object, `set` puts one there.
template <class Get, class Set>
void EditValue(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& object, const std::string& what, Get get, Set set, bool brush = false) {
    if (IsOpenEdit(st, *object, what)) return;
    BeginEdit(st, *object, what, [&st, object, what, get, set, before = get(std::as_const(*object))] {
        const auto after = get(std::as_const(*object));
        if (after == before) return;
        PushObjectStep(st, object, what, [set, after](schizo::scene::Entity& o) { set(o, after); },
                       [set, before](schizo::scene::Entity& o) { set(o, before); }, false, ListBytes(before) + ListBytes(after));
    }, brush);
}

/// The step for a terrain's ground and for what is painted on it, of what has changed there
/// (grid_change.h). When nothing has, there is no step.
void PushGroundStep(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& terrain, const std::string& what,
                    schizo::editor::GridChange<float> heights, schizo::editor::GridChange<std::uint8_t> holes);
void PushPaintStep(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& terrain, const std::string& what,
                   schizo::editor::GridChange<std::uint8_t> paint);
/// Puts the heights back as they were, or there again, and says where the ground has changed.
void PutHeights(schizo::scene::TerrainComponent& terrain, const schizo::editor::GridChange<float>& heights, bool after);
/// Another resolution or size for a terrain, with the same ground (refit_terrain). Fewer
/// cells lose some of it, so the step keeps the old one.
void ResizeTerrain(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& terrain, int resolution, float size);

/// A material file is changed: whatever uses it looks like `now` from this frame on. When the
/// drag is over the file is written, and that is one step.
void EditMaterial(EditorState& st, const std::string& path, const gws::assets::MaterialDesc& now);

/// What is being changed by hand right now is complete: a slider that is held, a name that is
/// being typed, a drag at the gizmo. Undo, Redo, Play and every new step do this first
/// (UndoRedoManager::SetOpenEdits). DropEdits forgets it: another scene is open.
void FinishEdits(EditorState& st);
void DropEdits(EditorState& st);
/// Once a frame, after the Inspector: what it no longer shows is complete, too.
void EndEditFrame(EditorState& st);
/// The drag at the gizmo is over: one step.
void FinishGizmoDrag(EditorState& st);

// ---- objects are made or deleted ----

/// Runs `make`, and everything it has added to the scene is one undo step. For
/// whatever makes objects in the editor: menus, tools, dropped files. The first of
/// them is selected (not with `select` false), and in a running game they get their
/// bodies. `with`: another change that belongs to the step; it is made first.
/// Returns the new objects. When there are none, nothing has happened.
std::vector<std::shared_ptr<schizo::scene::Entity>> AddObjects(
        EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene, const std::string& what,
        const std::function<void()>& make, bool select = true,
        std::unique_ptr<schizo::editor::EditorCommand> with = nullptr);

/// Deletes objects with everything below them, as one undo step. `what` names it
/// ("Delete Crate" when empty), `with` as above.
void DeleteObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                   const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects, std::string what = {},
                   std::unique_ptr<schizo::editor::EditorCommand> with = nullptr);

/// Duplicate: a copy of each, with all it has and everything below it, right after its
/// original. One undo step, and the first copy is selected.
void DuplicateObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                      const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects);

/// Copy keeps the objects as they are now, in the editor and as a text on the computer's
/// clipboard (object_clipboard.h). Paste makes new ones of them, in the same place in the
/// world or as children of `parent`: as often as you like, in another scene and in another
/// editor too. Cut is Copy and then Delete.
void CopyObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                 const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects);
void CutObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects);
void PasteObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                  const std::shared_ptr<schizo::scene::Entity>& parent = nullptr);
/// For a menu that names what Paste would take: something may have been copied in another
/// editor since. Returns what the user should know about it, or nothing.
std::string LookAtClipboard(EditorState& editor_state);

/// Hangs objects below `parent`, or on top for none, as one undo step. Left out is what cannot
/// hang there: the parent itself, and what the parent is below of. Returns how many it were.
std::size_t HangUnder(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                      const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects,
                      const std::shared_ptr<schizo::scene::Entity>& parent);

void PushReparentCommand(EditorState& editor_state,
                         const std::shared_ptr<schizo::scene::Scene>& scene,
                         uint32_t child_id,
                         uint32_t old_parent_id,
                         uint32_t new_parent_id);

/// `together`: it was made in the Inspector, and is made to the others that are selected as well.
void PushComponentEditCommand(EditorState& editor_state, schizo::editor::CoalescedEdit edit, bool together = false);
