# Licensing

The engine is under the [PolyForm Strict License 1.0.0](../LICENSE), a standard text written
by lawyers and used here word for word. The source is public, but it is not open source:

| | Allowed |
|---|---|
| Reading, building and using it without a commercial purpose | yes |
| Commercial use | with a permission |
| Passing the engine on, changed or not, also inside an exported game | with a permission |
| Changing it | [to contribute](../CONTRIBUTING.md), otherwise with a permission |

The licensor can give such a permission to anybody, on any terms, a share of a game's revenue
among them. The [terms for contributions](../CONTRIBUTING.md) let the licensor do that for
what others wrote as well.

Up to and including 0.9.55 the engine had a licence of its own: free to use and to ship with,
credit required, and 3% of what a game earned above EUR 250,000. Those versions stay
available under that licence.

## The licences of others

What the Engine contains keeps its own licence, and nearly all of these licences ask for
their text to be passed on. So:

- Every folder in `third_party/` has the licence of what is in it.
  (`tinygltf` has none: the code in it was written for the Engine.
  `tinyusdz-parts` has nothing but licences, those of the code inside TinyUSDZ.)
- [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md) has a table of the components and
  the text of every one of these licences.
- That file and `LICENSE` are in every package of the Engine since 0.8.6, and in the folder
  `licenses` of every exported game: from the Windows editor since 0.8.54, from Linux since
  0.9.51. A game for Linux is one file, so `MyGame.run --licenses` prints them.
- `notices_check` (part of `gws test`) compares the texts with `third_party/` and looks
  whether everything that makes a package sends them along.

Something new in `third_party/`? Put its licence next to it, add a row to the table and run
`notices_check --write`.
