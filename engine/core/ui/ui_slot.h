#pragma once

#include <string>
#include <vector>

namespace schizo::ui {

/// One thing of a grid or a list: a cell of an inventory, a line of a shop.
struct UiSlot {
    std::string name;     // what is in it ("" empty)
    int         count = 0;
    std::string detail;   // a second line: kind, equipped...
    std::string info;     // a description, for {<grid>.info} (not drawn in the cell)
    bool        marked = false;   // drawn with a frame (the gun in hand)
    std::string corner;           // small, top left (the key it is on)
    float       shade = 0.0f;     // 0..1: so much of the cell dark from the top (a cooldown left)
    std::string overlay;          // large, over the middle (the seconds left)
    std::string stats;            // optional second detail row for the selected item
    int         tier = -1;        // a rarity: with the grid's `tiers` colours, a stripe and a tint (-1 none)
    std::string icon;             // an image (project path) drawn as a square at the cell's left
    std::string id;               // what the game knows it by: `button does="buy goods"` hands it over
    bool        can = false;      // {<list>.can}: whether that is possible now
    std::vector<std::string> allows;  // {<list>.can_<word>}: and that
    std::vector<std::string> cells;   // a line a script wrote: its columns, the first one is the name too
};

}  // namespace schizo::ui
