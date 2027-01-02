# Changes (Git)

**View > Changes (Git)** lists the project's files that are new or different since the last
version, and says what is different in the one that is selected:

```
2 objects added, 1 light changed
  Tree          added
  Stone         added
  Lamp          light intensity 800 to 1200
```

Scenes and prefabs are compared object by object. Each object has a permanent ID in the file, so it
is found again under another name and in another place. Files of lines, such as materials and
weapons, are compared line by line. Of pictures and models only that they are others.

It shows what is saved. A scene with changes that are not saved yet is compared as it lies on the
disk.

## Making a version

Take the tick off what does not belong to it, write what you have done, **Make a Version**. What
lies beside a scene (`.gameplay`, the heights of the ground) goes with the scene.

- **Send** gives your versions to the others, **Get Newest** brings theirs. Where both sides have
  changed the same file and Git cannot bring it together, nothing happens and the files are named.
- **Look Again** asks the server what is new.

## Files that cannot be merged

Two people who change the same picture or model have made two files, and only one can stay.
**Lock** tells the others that you are working on it. They see a lock on it in the Asset Browser,
and a warning when they save it. It is released with **Unlock**. This needs Git LFS and a server
that has locks, such as GitHub.

## In the Asset Browser

A green dot is a new file, a yellow one a changed file, a pink one a file that both sides have
changed. A red lock: somebody else is working on it.

## What it needs

Git (it comes from git-scm.com) and a project in a repository. It uses your own Git with its own
sign-in; nothing of it goes through WorldShaper's server. On Windows only, for now.
