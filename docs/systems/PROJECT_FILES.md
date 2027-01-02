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

## Who made what

A game may only contain what its maker allows, and many licences ask for the maker's name. Say it
once for each model, picture, sound or font, or once for a whole folder:

- **Drop a file on the window:** the editor asks for licence and maker. *For everything in …* says
  it for the folder, and it does not ask there again.
- **Asset Browser:** right-click a file or folder, *Who Made This...*.
- **View > Check Project > Credits:** everything nothing is said about yet, folder by folder, and
  what a licence does not allow.

It is kept in `config/credits.txt`, one line each. Put it under version control with the rest:

```
assets/models/trees/ | CC0 1.0 | Kenney, https://kenney.nl
assets/sky/noon.hdr | CC BY 4.0 | Jane Roe, https://example.org/noon
assets/models/hero.glb | Own work |
```

A file's own line counts before that of its folder. Files that you rename, move or copy in the
Asset Browser take it along. An exported game gets a `CREDITS.txt` from it, without your own work,
and the export warns about what is missing. `gws credits <project>` prints both.

## One cache for several computers

A model is made ready once: its levels of detail, its clusters, its collision shape. The result is
kept in your user folder and only read from then on. Several computers can share that work, so that
each model is made ready once for all of them.

**Render Settings > Shared cache:** a folder that all of them see (a network drive, a
synchronized folder) or a web address. The editor looks there before it makes something, and puts
there what it has made. *Also put there what is made here* can be switched off. The setting is of
this computer, not of the project.

- A file is found by the contents of the model, so the same model is found again under another name.
  A model whose pictures lie in files beside it is made on every computer.
- What comes from there is checked before it is used. A damaged file is ignored.
- A place that does not answer is left alone until the next start, and nothing waits for it.
- The folder may be emptied at any time. It does not get smaller by itself.
- **Web address:** a server that answers `GET` and takes `PUT` for plain files. Use `https`.

On a build server, as variables; they come before the setting, and `assetcook` uses them as well:

| | |
|---|---|
| `GWS_SHARED_CACHE` | the folder or the address |
| `GWS_SHARED_CACHE_GIVE=0` | only take, put nothing there |
| `GWS_SHARED_CACHE_PASS` | sent along to a web address as `Authorization: Bearer ...` |

Everybody who can write there decides what the others' models look like: give the address only to
people you work with.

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
export and the window; check `projectlinks_check`). `engine/core/assets/asset_credits.h` reads and
writes the credits (check `credits_check`), `engine/core/assets/shared_store.h` is the shared cache
(check `sharedstore_check`). `editor/include/project_upgrade.h` does the
upgrade (check `projectupgrade_check`, which also takes a project's folder and upgrades it).
