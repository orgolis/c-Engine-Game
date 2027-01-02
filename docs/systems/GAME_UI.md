# Game UI: menus, HUDs and screens

A game's menus, HUD and screens are files in its project (`.ui`), shown and
hidden by its scripts. Nothing about a particular game's UI is in the engine.

## The UI Designer

Double-click a `.ui` file in the Asset Browser, or open **View > UI Designer** and choose one
there. A new one: the same window ("A new screen"), or **New > Authoring > Menu or HUD** in
the Asset Browser. The engine's own screens (shop, journal, map ...) can be taken into the
project from there too, to change them.

- **Add** puts a button, a text, a box, a bar ... on the screen. Drag it where it belongs, drag
  its handles to make it larger. Edges and middles of the others hold it; **Alt** moves freely,
  **Shift** moves straight.
- **Several at once:** drag a box around them, or Ctrl+click. They can be lined up and spread
  with the same gaps.
- **On the right** is everything that can be said about what is picked: text, colours, what a
  click does. Nothing picked: the screen itself (does it take the mouse, does the game stand still).
- **Hangs from** is the point of the screen it keeps its distance to. The list with `16:9` shows
  the same screen in other shapes: look whether everything is still where it belongs.
- **Keys:** arrows move by 1 (Shift: 10), Ctrl+D doubles, Ctrl+C / Ctrl+V also between two
  screens, Delete, Ctrl+Z / Ctrl+Y, Ctrl+S. A click on what is picked already picks what lies under it.
- Live values show examples; **Example values** off shows their names.
- Saved while the game runs, a screen that is shown changes at once.

The designer writes the text file described below. Comments, and words it does not know,
stay as they are, so a file can be changed by hand and in the designer in turn.

## A UI document

One widget per line, values as `key=value`, `#` starts a comment:

```
# ui/pause.ui -- the pause menu
ui modal pause layer=30
panel  id=dim     anchor=fill color=0,0,0,0.6
label  id=title   anchor=center x=0 y=-210 w=480 h=80 text="Paused" size=60 align=center
button id=resume  anchor=center x=0 y=-90 w=400 h=66 text="Resume" size=28
button id=quit    anchor=center x=0 y=170 w=400 h=66 text="Quit" size=28
```

- **`ui`** line, options: `modal` (while shown, the mouse is free over the game
  and its buttons work; the game's own input is off), `pause` (the game stands
  still while shown), `cover` (a full screen: documents on lower layers, such as
  the HUD, are not drawn while it is shown -- they stay shown and keep their texts),
  `layer=N` (higher is drawn on top).
- **Widgets:** `panel` (a coloured box), `label` (text), `button` (text that can
  be clicked; needs an `id`), `bar` (a fill bar), `slots` (a grid of cells, for
  an inventory: `cols=`, `rows=`, `bind=player.inventory` or
  `bind=player.weapons` -- the weapon slots, the gun in hand framed in
  `frame=r,g,b,a`; needs an `id`).
- **`list`**: lines that scroll -- a shop, a journal, a table of scores. See
  [Lists and tables](#lists-and-tables).
- **`input`**: a line to type into; needs an `id`. `hint="Your name"` stands there while it
  is empty, `max=` is how much fits, `numbers=1` lets only digits in, `bind=` shows a value
  until somebody types, `focus=1` takes the keyboard when the document is shown. A click gives
  it the keyboard too, Esc takes it away. Enter sends **On UI Button** with its id, and the
  line is empty again (`keep=1`: it stays; `closes=1`: the document goes away). The node **Get
  UI Text** reads it, **Set UI Text** fills it. While somebody types, the keys do nothing else.
- **Slots options:** `tiers=r,g,b,a;r,g,b,a;...` -- a colour per rarity (0, 1, ...): an
  item's cell gets a stripe and a light tint of its rarity's colour. `hover_preview=1` --
  while the pointer is over a filled cell, the grid reads as having that cell selected
  (for an inspection card that follows the mouse); off the grid, the clicked cell again.
- **Icons in cells:** an item or weapon with an `icon <image>` line (a project path, e.g.
  `assets/icons/rifle.png`; white on transparent works best) shows it at the cell's left.
  A bag gun without an item block uses its weapon's icon.
- **`bind=player.equipped.<slot>`** (a one-cell slots grid) -- what is worn in that slot:
  its name, rarity (for `tiers=`), icon and rolled stats; empty when nothing is worn.
  A button placed after it in the file, at the same place, takes the clicks.
- **Bar option:** `max=N` -- the bar fills to the value out of N instead of the value's
  own maximum (for stats on a fixed scale).
- **Placement:** in a 1920×1080 reference screen, scaled to the real one.
  `anchor` is the point of the screen the widget hangs from, and the point of
  the widget that sits there: `top_left`, `top`, `top_right`, `left`, `center`,
  `right`, `bottom_left`, `bottom`, `bottom_right`. `x`, `y` move it from there;
  `w`, `h` are its size. `anchor=fill` covers the screen.
- **Looks:** `color=r,g,b,a` (0..1), `size=` (text, in reference pixels),
  `align=left|center|right`, `text_color=` and `hover=` for buttons, `bg=` for
  bars, `hidden=1`. Boxes (panels, buttons, bars, slot cells): `radius=` (corner
  radius), `border=r,g,b,a` and `border_width=` (an outline), `shadow=1` on a
  panel (a soft drop shadow); `border_hover=` on a button (its outline while
  hovered). Text (labels, buttons): `bold=1`, `shadow=1` (a dark shadow under
  it, so it reads over the game). `wrap=1` on a label: the text starts at the top
  of its box and goes on in the next line where the box ends.
- **Marks inside a text:** `<c=1,0.8,0.3>gold</>` or `<c=#ffcc4d>gold</>` (colour),
  `<b>bold</>`, `<s=1.4>larger</>`, `<icon=assets/icons/coin.png>` (an image as high
  as the letters). `</>` ends the last mark. They work in every text of a UI
  document, in the names of things, in **Show Message** and in prompts.
- **Live values:** text in braces and a bar's `bind=` read the game each frame:
  `player.<Attribute>` (e.g. `player.Health`; a bar shows it against its
  maximum), `player.ammo`, `player.reserve`, `player.weapon`, `player.level`,
  `player.xp` (a bar shows it against the next level), `player.skill_points`,
  `player.ability.<n>` (the name on the Ability Bar's slot n, from 1; a bar
  shows its cooldown), `player.ability.<n>.charges` (the uses it has left, 0 or 1
  for one without charges), `player.item.<id>` (how many the bag holds),
  `player.equipped.<slot>` (what is worn there), `player.weapon_slot.<n>`
  (the gun in weapon slot n, from 1), `player.weapon_slots`, `skill.<id>` ("Learned",
  "Learn (1 pt)" or "Locked"),
  `flag.<key>`, `time`, and the game's data by id: `ability.<id>.name` / `.about` / `.cooldown`,
  `perk.<id>.name` / `.about`, `status.<id>.name` / `.about`. Example: `text="{player.ammo} / {player.reserve}"`.
- **Enabled by a value:** `enabled=<value>` on a button greys it out (and it
  cannot be clicked) while the value is 0 -- `enabled=skill.<id>.can` (1 when
  that skill can be learned now), `enabled=bag.count` (an item is picked),
  `enabled=guns.filled` (the picked cell has something in it).
- **Slots:** a click on a cell picks it. `{<slots id>.name}`, `.count`,
  `.detail` (the item's kind), `.info` (its `about` line), `.index` and
  `.filled` (1 when something is in it) are the picked cell's, e.g.
  `text="{bag.name}"`.

A line that cannot be read is reported (with its line number) when the
document is shown; the rest still shows.

## Scripts

Logic scripts (category UI and Game):

| Node | |
|---|---|
| **Show UI** (File) | shows a document, e.g. `ui/pause.ui` |
| **Hide UI** (File) | |
| **Set UI Text** (File, Id, Text) | a label's or button's text; with `{placeholders}` in it, it follows them like text in the file |
| **Set UI Color** (File, Id, Color) | recolours a shown element: a label's or button's text, a panel's fill |
| **Is UI Shown** (File) | |
| **On UI Button** (Button = id) | runs when that button is clicked -- or a cell of the slots grid with that id (Index: the cell) |
| **Selected Slot** (File, Id) | the picked cell of a slots grid (-1: none) |
| **Item In Slot** (Entity, Index) | what is in an inventory at that place: Item (its id), Name, Count -- for **Use Item** |
| **Show Message** (Text, Seconds) | a line across the top of the view (at the bottom while a menu is up) |
| **Pause Game** (Paused) | the game stands still; scripts and UI go on |
| **Quit Game** | ends Play in the editor; closes an exported game |

C++ scripts have the same in the API table (`ui_show`, `ui_hide`,
`ui_set_text`, `ui_shown`, `ui_selected`, `item_in_slot`, `set_game_paused`,
`quit_game`); a click is the gameplay event `ui.click` with the button's id as
its param (and a grid's cell as its value). `ui_set_color(ctx, path, id, rgba)` recolours a
shown element: a label's or button's text, a panel's fill (for example an item name by rarity).
Wind and grass (0.9.13): `set_wind(ctx, x, z, strength, gusts)` and
`foliage_push(ctx, pos, radius, seconds)`; see docs/systems/FOLIAGE.md.

## Controls and settings

The player's controls are **actions**, each bound to a key or mouse button and to
an input of a gamepad:
`move_forward`, `move_back`, `move_left`, `move_right`, `jump`, `sprint`,
`crouch`, `dash`, `fire`, `aim`, `reload`, `interact`, `ability_1` .. `ability_8`,
`next_weapon`, `prev_weapon`, `last_weapon`, `weapon_1` .. `weapon_4`,
`quick_save`, `quick_load`, `photo_mode`. The engine has defaults (WASD, Space, Left Shift,
Left Ctrl, V, the mouse buttons, R, E, 1-8, the mouse wheel, Q, F6, F9, F8; the
weapon keys unbound). `Wheel Up` / `Wheel Down` can be bound like keys. Guns
and gear: docs/systems/WEAPONS_AND_GEAR.md. A project changes them and
adds its own in `input.cfg` in the project folder:

```
# input.cfg
inventory = I
label inventory = Open the bag
dash = Q
map = M, Pad Back
```

A player rebinds them in the game; their choices (and mouse and stick sensitivity,
invert-Y, field of view, language, full screen) are kept per user and game, in the config
folder (`games/<project>/controls.txt`).

| Node | |
|---|---|
| **Action Pressed / Action Released** (Action) | runs when the action's key goes down / up (follows rebinding) |
| **Rebind Action** (Action) | the next key, mouse button or gamepad input pressed becomes the action's; Esc or Start cancels; then the gameplay event `input.rebound` |
| **Reset Controls** | back to the project's controls |
| **Key For Action** (Action) | its key's name ("Space", "Mouse Left"), or its input's on a gamepad ("A", "LB+X") when that was used last |
| **Set Setting** (Name, Value), **Get Setting** (Name), **Next Setting Value** (Name) | a setting by name, below |

Settings by name: `quality` (Low, Medium, High), `ambient_occlusion`,
`reflections`, `clouds`, `volumetric` (On, Off), `shadow_quality` (Low, Medium,
High, Ultra), `render_scale` (50%, 67%, 75%, 100%), `hold_fps` (Off, 30, 60, 75, 90, 120, 144: the scene is drawn
smaller while the graphics card is too slow for that many frames), `vsync` (On,
Off -- on restart), `fov` (Camera, 70 .. 110), `mouse_sensitivity` (0.05 .. 10),
`pad_sensitivity` (0.05 .. 10: how fast the right stick turns the view),
`invert_y` (On, Off), `volume` and one for each bus of the mixer, `volume_music`, `volume_sfx`, `volume_ui`, `volume_voice`,
`volume_ambience` (100% .. 0%; **Set Setting** also takes `+10` and `-10`), `language` (the files in `texts/`, below), `fullscreen` (On, Off -- also F11 and, in a game, Alt+Enter), `text_size` (100%, 125%,
150%, 175%, 200%), `colors` (Off, Weak red, Weak green, Weak blue), `subtitles` (On, Off),
`read_menus` (On, Off) -- these four below, [For who sees or hears less](#for-who-sees-or-hears-less) --, `record_play` (On, Off: the player's games are written
down, for a crash report; ask them first, [REPLAY.md](REPLAY.md)).
Graphics settings in the editor are the machine's: the same as the editor's
render settings; an exported game keeps its own per player
(`games/<project>/render_settings.txt`, docs/EXPORTING_A_GAME.md). Next Setting Value steps through a setting's
choices, so a settings menu needs one button per setting.

### Gamepad

A pad works as soon as it is plugged in; of several, the one pressed last. Every
action has one input on it beside its key:

| Pad | Action |
|---|---|
| Left stick, right stick | move (halfway: at half the speed), look (slower while aiming) |
| A, B, X, Y | `jump`, `dash`, `reload`, `interact` |
| RT, LT | `fire`, `aim` |
| LB, RB | `guard`, `parry` |
| LB held with X, Y, B, A, Up, Right, Down, Left | `ability_1` .. `ability_8` |
| Up, Right, Left, Down | `last_weapon`, `next_weapon`, `prev_weapon`, `crouch` |
| Left stick pressed | `sprint`, until the stick is let go |
| Right stick pressed | `lock_on` |
| Start | Escape |

In `input.cfg` the pad's input stands behind the key: `jump = Space, Pad A`,
`ability_1 = 1, Pad LB+X` (X while LB is held), or alone: `map = Pad Back`. A line
without one leaves the pad as it was; `Pad None` takes it away. The names are those of the table with
`Pad` before them, also `Pad Back`, `Pad LS`, `Pad RS`, `Pad Left Stick Up` and so on. An action
the project adds has no pad input until its line gives it one. Scripts that ask for
an action hear the pad too; those that ask for a key (Key Pressed) don't, except for Escape.

In a modal document the left stick or the cross goes from button to button (and
through the cells of slots and skill trees), A presses, B is Escape. The names of
buttons on the screen -- `{key.<action>}`, the hotbar, the prompt of something to pick
up -- are those of the device used last.

`GWS_TEST_PAD` pretends a pad in a test run, by Play frame:
`LS:0/1@60~200,A@120,RS:0.5/0@140~30,LB+X@200,RT@220~10`.

In UI documents, `{key.<action>}` shows an action's key or pad input ("press a key..."
while it is being rebound) and `{setting.<name>}` a setting's value -- in
labels and on buttons.

## Lists and tables

```
list id=shop anchor=center w=900 h=780 row=48 size=24 columns="name=Item; 2=Kind:180; 3=Price:140:right"
row list=shop text="Potion | Drink | 25 gold"
row list=shop text="Old sword | Weapon | 90 gold"
label id=picked anchor=bottom w=600 h=40 text="{shop.name}: {shop.3}"
```

The lines come from one of three places:

- **the file:** `row` lines below the list, columns separated by `|`,
- **a script:** **Set UI Text** on the list, one line of text for each line of it,
- **the game:** `bind=player.inventory` and the other sources of `slots`.

`columns="what=Title:width:side; ..."` makes a table of it. `what` is `name`, `count`,
`detail`, `info` or `stats` for things of the game, or a number: the column of the
line, from 1. Without a width a column shares what is left. Without `columns=` a line
shows its name, and its count and kind at the right.

A click picks a line: **On UI Button** with the list's id and the line as Index,
**Selected Slot**, and in texts `{shop.name}`, `{shop.index}`, `{shop.rows}` (how many
there are) or `{shop.3}` (a column). The mouse wheel, the bar at the right and a gamepad
scroll it. Only the lines that are seen are drawn, so a thousand cost as much as ten.

`first=1` picks the first line from the start. A button can act on the picked line by
itself, without a script: `does="buy goods"` buys what is picked in the list `goods`, and
`enabled=goods.can` greys the button out while that is not possible. What it can do, and
the lists of quests, recipes and shops: [QUESTS_CRAFTING_SHOPS.md](QUESTS_CRAFTING_SHOPS.md#the-screens).

Looks: `row=` (a line's height), `size=`, `color=` (behind it), `stripe=` (every second
line), `hover=`, `selected=`, `text_color=`, `head_color=`, `bar_color=`, and `tiers=`,
`hover_preview=1`, `radius=` and `border=` as for `slots`.

## Texts and languages

A game can keep its texts in a folder `texts/`, one file per language:

```
# texts/en.txt
language    = English
menu.start  = Start
hud.ammo    = {player.ammo} of {player.reserve}
item.potion = Health potion
```

```
# texts/de.txt
language   = Deutsch
menu.start = Los
```

A line is `name = text`; `\n` in it begins a new line. The name has no spaces
and no braces. Wherever the game shows a text, `{text.<name>}` stands for the
line: in a UI document (`text="{text.menu.start}"`), in the name or description
of an item, an ability, a perk or a skill, in the prompt of something to pick up,
in **Show Message** and in **Set UI Text**. A text may name other texts, and one
that a UI document shows may have live values in it. Scripts that read such a name get `{text.item.potion}` as it is
written; it becomes words when it is shown.

`en` is the language that has everything (without it, the first file by name).
What another language does not have is taken from there. A name that is in no
file is shown as the name itself, so that it is easy to find. Lines that cannot
be read are named in the log when Play starts.

The player's language is the setting `language`: its values are the names of the
files, and **Next Setting Value** goes from one to the next. It is kept with
their other choices. A button that shows `{text.language}` says it in its own
words. The files are read when Play starts.

A text can take something along: `{text.sign.to:Harbour|3}` shows the line `sign.to`
with `Harbour` where it has `{0}` and `3` where it has `{1}`. So a translation can put
them where its language wants them: `sign.to = {1} km to {0}`.

**What the engine says itself** -- its screens (shop, quests, map, chests, machines,
players, ...), the prompts, "You died" -- is there in English and German and follows the
same setting. To say one of them differently, or in another language, write a line with
its name into your file: `engine.died = Game over`. All the names and what they say:
`engine/core/ui/engine_texts.h`. A project without a folder `texts/` is in English, and a
language that the engine does not have shows its texts in English until your file has
them.

**View > Check Project** has a tab **Texts**: which names a language lacks, where a
translation has other values in braces than the first language, which names the menus
use that exist nowhere, and which texts of the menus stand there as words and not by name.

### Other letters

The editor's font has the letters of Europe (Latin, Greek, Cyrillic), Hebrew and Arabic.
For Chinese, Japanese, Korean, Thai and Hindi a font of the player's system is
added when a text needs it; that takes a moment once. To look the same on every computer,
or to have a face of its own, a game puts one at `assets/fonts/ui.ttf` (and
`assets/fonts/ui_bold.ttf` for bold text). What that one lacks still comes from the others.

Arabic and Hebrew are written from right to left, with the letters joined and the numbers
and foreign words in them the right way round; a label with `align=left` then begins at
its right edge. Chinese, Japanese and Thai lines are broken without spaces.

### For who sees or hears less

Four settings, for the game's options menu (**Next Setting Value**, or a button each):

- `text_size` -- the letters of the menus, prompts, captions and messages, up to twice as
  large. Boxes keep their size: a text that would no longer fit into its button or its
  column gets as large as there is room, and a label with `wrap=1` takes more lines. Look
  at your menus once at 200%.
- `colors` -- moves the colours of menus, marks and the HUD apart for who cannot tell red from
  green, or blue from yellow. The world keeps its colours.
- `subtitles` -- what is said in sounds, [AUDIO.md](AUDIO.md#other-languages-and-subtitles).
- `read_menus` -- a voice of the system reads the menu that opens and the part that has the
  focus or the pointer, in the game's language if there is a voice for it. On Linux it
  needs `spd-say`. `name="..."` on a part says what the voice calls it, for a button with only
  an icon or an `x`; on the `ui` line it is the name of the whole menu.

A menu that can be used with the keyboard or a gamepad (it can, without doing anything
for it) and has names where there are only icons is one that a blind player can use.

## A skill tree, drawn

```
skilltree id=tree anchor=center x=0 y=-40 w=1780 h=700 bind=hero node_w=140 node_h=60 size=16
label id=info anchor=center x=0 y=380 w=1700 h=30 text="{tree.name}: {tree.info}"
```

`bind=` names the tree (the skills' `tree`); each skill's `pos` places it (else
a row above what it needs). The root is at the bottom (`root=top` turns it
over). A click on a skill is the button `learn_<skill id>` (`click=` changes
the prefix) for On UI Button. `{tree.name}`, `{tree.about}`, `{tree.cost}`,
`{tree.state}` and `{tree.info}` (what it does, its cost and what it needs) are
the skill under the pointer, else the one clicked last. Colours: `learned=`,
`open=`, `locked=`, `color=` (the boxes).

## Ability slots

A `slots` grid bound to `player.abilities` shows the ability slots: each its
key in the corner, the ability, its cooldown darkening the cell with the
seconds over it, the one being cast framed. One with charges has the uses left
under its name ("2 / 3") and darkens only when none is left. `player.known_abilities` lists
every ability the player knows ("slot 2" under one on the bar); see
docs/systems/ABILITIES.md for equipping. A weapon grid (`player.weapons`)
shows each slot's key too. `{player.weapon}`, `{player.ammo}`,
`{player.reserve}` and a bar bound to `player.reload` (the reload's progress)
make an ammunition box; a HUD that binds `player.ammo` or `player.abilities`
replaces the built-in ammunition box or ability bar.

A grid bound to `player.statuses` shows the statuses on the player
(docs/systems/STATUSES_AND_PERKS.md): each its name, its stacks, its time
running out darkening the cell with the seconds over it; `{<grid>.info}` is the
picked one's `about`. A bar bound to `player.Shield` shows a status's shield.

## The combat HUD

With a gun in hand, Play draws the crosshair (its gap is the spread), a hit
marker, and the ammunition: the gun's name over the rounds in the magazine and
in reserve, a bar of the magazine that fills while reloading. Being hit shows
a red arc round the crosshair toward where it came from; at low health the
edges of the view glow red. A project's own HUD (`ui/hud.ui`) goes round them.

## Esc, and getting the mouse back in the editor

In Play the game holds the mouse; the editor's panels get none of it.

- **Shift+F1** always frees the mouse for the editor (click the game view to
  go back).
- **Esc** frees it too, unless the project gives Esc to the game: add
  `escape = game` to `project.schizo`. Esc is then only the game's -- for a
  pause menu: a script listens with Key Pressed (Escape) and shows its menu,
  which, being modal, frees the mouse for its buttons. Closing the menu gives
  the mouse back to the game.
- **A project file that does not say** (no `escape` line) but whose game logic
  listens for Escape (a `.lgraph` with Key Pressed (Escape)) gives Esc to the
  game too -- the log names the graph. Never both: before 0.8.66 the engine
  freed the mouse (and drew "Click viewport to resume input" over the game's
  menu, taking the click meant for its buttons) while the game opened its
  menu; in an exported game the engine's Paused panel came up beside it.
  `escape = release` keeps Esc the editor's whatever the logic does.
- While a menu of the game's is up, the editor never draws "click to resume"
  over it and a click there goes to its buttons.
- **An exported game** never frees the mouse the editor's way: Esc goes to the
  project's menu (`escape = game`) or, when it has none, the engine's Paused
  menu (Resume / Quit game) -- docs/EXPORTING_A_GAME.md.

Things the player can pick up or use (an Interactable) are named where they
are: a label over each one within 14 m in view (not through walls), fading
with distance, a Pickup by its item's or gun's name; in the prompt's colour
once it is in reach of E.

## Full screen

**F11** (or the sign with four corners in the menu bar) shows the game view alone over
the whole monitor the editor is on -- no menus, toolbars or panels -- in Play
or not; F11 again brings the editor back as it was. Not while typing, and
not while a logic script is stopped at a breakpoint (there F11 is Step Into).

## Example

The TestGame project (docs/systems/TEST_GAME.md) has a title menu, a HUD, a
pause menu, settings, an inventory, a skill tree and a win screen this way:
`ui/*.ui` and its GameRules script.
