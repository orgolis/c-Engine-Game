# The files of a project

## Check Project

**View > Check Project** looks through the whole project and lists what is wrong with its
files. It reads what is saved on the disk; *Check again* looks once more.

| Tab | What it lists |
|---|---|
| **Broken** | Every place that names a file which is not there: in scenes, prefabs, materials, animation graphs, screens (`.ui`), logic graphs, cutscenes, gameplay files, settings, `.gltf` models and scripts. Also names written with other capitals than the file has, which work on Windows and fail on Linux, and places on your own computer (`C:/...`) that nobody else has. |
| **Not used** | Models, pictures, sounds, materials, prefabs, screens and terrain files that nothing names any more, largest first. A material that is not used does not count as using its pictures. |
| **Older files** | Scenes and prefabs that an older editor has saved (only there when there are some). |

A click on a file shows it in its folder. A name in a script says *missing, if the script uses
it*: a script can name a file it never loads. When a script puts a name together
(`"assets/models/stone_" + n`), every file that begins like that counts as used. Look at a file
before you delete it all the same.

The export shows the broken names of the files it takes along as warnings.

On the command line, without the editor:

```
gws validate <project>             every broken name; ends with 1 when there is one
gws validate <project> --unused    the files nothing names as well
gws validate <project> --json      for a script or an assistant
```

Names in scripts are listed as hints and do not make it fail.

## Projects of an older version

A project of an older version opens as it is: the editor reads every older form of a file. When
some of its files are in one, the status line says so after opening, and **Check Project >
Older files** has the button **Bring them up to date**:

- Scenes and prefabs from before v0.9.49 get permanent IDs for their objects. Without them two
  people cannot work on one scene, and Git does not recognise an object.
- A scene's own logic graph, from before v0.9.55, becomes a logic script on an object called
  *Scene Logic*.

What the files were is kept in `.old_files/<date and time>/` in the project's folder, and the
window says for each file what was done. A file that cannot be read stays as it is and is
listed. To go back, copy the kept files over the new ones.

All other files have no older form that lacks something. Lines that an older editor does not
know are kept when it saves (see [Scenes](SCENE-MANAGEMENT-SYSTEM.md)).

## For programmers

`engine/core/assets/project_links.h` finds the names (standard library only; used by `gws`, the
export and the window; check `projectlinks_check`). `editor/include/project_upgrade.h` does the
upgrade (check `projectupgrade_check`, which also takes a project's folder and upgrades it).
