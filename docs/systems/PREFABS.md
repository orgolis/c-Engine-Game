# Prefabs

A prefab is an object with all it has and everything below it, as a file of its own
(`assets/prefabs/Lamp Post.prefab`). It can be placed as often as you like, and every placed one
is a copy that follows the file.

## Make and place one

- **Make:** select the object, **Save as Prefab** in the Inspector (or in the menu of its row in
  the Hierarchy, or drag the row into the Asset Browser). The object is the first copy.
- **Place:** drag the file from the Asset Browser into the view. It stands under the mouse, on the
  ground or on what is there. Or **+ Add Entity > From Prefab**, which puts it where it was saved.
- **Change:** click the file in the Asset Browser. The Inspector shows it like any object, and what
  you change is written to the file. Or change a copy and press **Apply**.

## What a copy takes over

When the file changes, every open scene follows within a second, and every other scene when it is
opened. A copy takes over everything except what was changed on it:

| On the copy | The file changes | Then |
|---|---|---|
| nothing | its colour | the copy has the new colour |
| a colour of its own | its colour | the copy keeps its own |
| a colour of its own | its size, a script, a component | the copy gets them, and keeps its colour |
| moved up by a metre | moved to the side | both: each number of a place or a size counts for itself; a colour and a turn are one |
| an object deleted | that object | it stays deleted |
| an object added | anything | it stays |

Always the copy's own are the **name**, the **place** and the **turn** of the object on top.

The Inspector of a copy lists what is different on it. For each:

- **Reset**: as the file says again.
- **Apply**: into the file, and so to every copy that has nothing of its own there.

**Apply the Whole Copy** makes the prefab what the copy is, with objects that were added and
without those that were deleted. **Unlink** ends it: the object stays as it is and follows nothing.
All of it can be undone.

## Good to know

- During Play the copies wait. They follow after Stop.
- The ground of a terrain and the path of a river have files of their own and stay as they were
  placed.
- A prefab that was saved from copies of other prefabs follows none of them: what is placed of it
  follows it alone.
- Copies that were placed before version 0.9.70 follow nothing. Place them again, or save one
  as a prefab.

## How it works

`editor/include/prefab_copies.h`. Every object of a copy has the path of the file and the
permanent ID of its object there (`PrefabPart`, `engine/scene/include/prefab_part.h`), and a
pointer to the file as it was when the copy last followed it. What is different is found by
comparing the two, as text (`SceneSerializer::WriteSettings`) and for gameplay components field by
field. Only the scene file says it in words, for the time in which it is closed:

```
PREFAB=assets/prefabs/Lamp Post.prefab
PREFAB_OBJECT=x8712340011
PREFAB_OWN=MESH_RENDERER_COLOR#2;*Health#max
PREFAB_GONE=x4556123987
```

`#2` is the third number of a value, `*` a gameplay component, `+` and `-` a component that only
the copy or only the file has. `tools/prefab_check` changes a prefab under twenty copies.
