# Map, damage numbers and notices

What the game tells its player while it runs. Three components, no script.

| Component | On | What it does |
|---|---|---|
| **World Map** | any object of the scene | gives the scene a map, this object in its middle |
| **Map Marker** | whatever should be on it | a dot or a picture on the map and the minimap |
| **Game HUD** | the player | damage numbers, notices, comparing items |

Without them a game looks as it did before.

## The map

**M** (`map` in the controls) opens the whole map, and the minimap is in the upper right corner.
The wheel goes nearer, pulling moves it, and a click marks a place: the mark is on the minimap
too, and goes away when the player gets there or clicks on it again.

Nobody has to draw it. It is made from what stands in the scene: the engine looks down from
above, a few rows a frame, colours what it finds by the objects' colours, shades slopes and
draws edges where something is higher. That takes a second or two after Play begins, and goes on
slowly after that, so a wall that is gone is gone from the map too.

| In World Map | |
|---|---|
| picture | the project's own map, north (-Z) up. Nothing is drawn then |
| width, depth | metres it covers. 0: the ground of the scene, or everything in it |
| drawn from | under a roof: so far above this object. 0: from above everything |
| minimap, minimap range | the one in the corner, and metres from its middle to its edge |

Only what does not move is drawn: ground, buildings, water that is physical. An object that has
no collider is not on it. Objects with a material of their own are all the colour of light stone.

## Markers

**Map Marker** has a name (under it on the big map; `{text.mill}` works), a picture or a colour,
whether it stays on the edge of the minimap while it is further away, and how near the player
has to be. It goes where the object goes. Scripts set and remove them: **Set Map Marker**,
**Remove Map Marker**. Online, guests see what the host's scripts mark.

## Damage numbers, notices, comparing

In **Game HUD**:

- **damage numbers**: over what loses health, for the player's own hits or everybody's. Online a
  guest sees all of them.
- **notices**: what came into the bag ("+3 Wood"), a new level, and what **Show Notice** says.
- **compare items**: the card of something that can be worn says what would change, in the bag
  and in a shop: "Instead of Cap: Armor +7   Speed -1". A weapon is compared with the one in hand.

## A screen of your own

`map` is an element of [.ui documents](GAME_UI.md):

```
map id=small anchor=top_right x=-24 y=24 w=236 h=236 round=1 turn=1 range=60
map id=big   anchor=center w=1680 h=900 range=whole names=1 icon=26
```

| | |
|---|---|
| `range` | metres from its middle to its nearer edge, `whole` for all of it. Left out: what World Map says |
| `turn` | what the player looks at is up, otherwise north |
| `round`, `names`, `icon` | a round one, names under the markers, how large a marker is |
| `color`, `border`, `border_width`, `radius` | as for other elements |

`ui/map.ui` and `ui/minimap.ui` in the project take the place of the engine's. A HUD that has a
`map` itself switches the engine's minimap off.

## For scripts

| Node | Python and C++ |
|---|---|
| Set Map Marker | `map_marker(e, name, icon, r, g, b)` |
| Remove Map Marker | `map_unmark(e)` |
| Show Notice | `show_notice(text, icon)` |
