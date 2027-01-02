# Selecting, finding and seeing objects

## Several at once

| | |
|---|---|
| Click | only this one |
| **Ctrl** + click | one more, or one less |
| **Shift** + click in the Hierarchy | all from the last one to this one |
| Drag a frame in the view | all whose middle is in it; with **Ctrl** or **Shift** they are added |
| **Ctrl+A** | every object on the top level |

The last one is the **main one**: it has the gizmo, and the Inspector shows it. In the view its
box is yellow, the others are blue.

- **Move, turn, scale:** the others go along. They keep their distances, and turn round the main one.
- **Inspector:** what you change is changed on all of them, as soon as the mouse is let go. Of a
  position or a colour only the number that you change. An object without that component is left
  alone; a component that you add or remove is added or removed on all.
- **Delete, Duplicate, Copy, Cut, Activate, dragging below another object:** all of them.

Each of these is one undo step.

## Find by name

The field above the Hierarchy. It lists every object that has the text in its name, **Enter**
selects all of them.

## Why can I not see this?

Right-click an object in the Hierarchy. The window names what keeps it off the picture and has a
button for each: switched off (itself or what it hangs on), a size of zero, nothing to show, a
model or a material that is not there, transparent, only seen from near, behind you, beside the
picture, too far, too small, below the ground, no light.

## How it works

`editor/include/selection.h` is the selection; it reads as the number of the main object, so a
panel that knows only one needs to know no more. `group_drag.h` moves the others, `edit_together.h`
says what of a change is for another object, `why_unseen.h` has the reasons. All of them are tested
by `tools/undo_check`.
