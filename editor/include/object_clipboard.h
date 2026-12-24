#pragma once

// ============================================================================
// Copied objects as one text, for the computer's clipboard. So they can be pasted
// into another open editor, or sent to somebody in a message.
//
//     GameWorldshaper objects 1
//     WHAT=Crate
//     PLACE=0 1.5 0|1 0 0 0|1 1 1|0       for each object on top: its place in the world,
//                                         rotation (w x y z), size, whether it had a parent
//     DATA=terrain_0.r32|AACAPwAAgD8=     what lies in files of its own beside a scene
//     OBJECTS
//     ...                                 the objects, as a prefab file has them
// ============================================================================

#include "object_copies.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace schizo::editor {

/// The ground of a large terrain is too much for a clipboard. When there is more than
/// this it stays behind, and only the editor it was copied in can paste it.
inline constexpr std::size_t kMostClipboardData = 16u << 20;

std::string to_clipboard_text(const CopiedObjects& copied, std::size_t most_data = kMostClipboardData);

/// Whether a text says that it is one of these. Looks at its start only.
bool is_clipboard_text(std::string_view text);

/// Nothing when it cannot be read. `note`, for the user: why, or what is missing.
CopiedObjects from_clipboard_text(std::string_view text, std::string& note);

/// What Paste takes: what was copied last, in this editor or in another one.
class ObjectClipboard {
public:
    /// Copy. Returns the text for the computer's clipboard.
    std::string put(CopiedObjects copied);

    /// Before a paste: `text` is what the computer's clipboard has now. Objects in it
    /// that this editor does not know yet take the place of its own; any other text
    /// changes nothing. Returns a note about them as above, or nothing.
    const std::string& look(std::string_view text);

    const CopiedObjects& copied() const { return copied_; }

private:
    CopiedObjects copied_;
    std::string   note_;
    std::size_t   seen_ = 0;    // the text that they are, as a hash
};

}  // namespace schizo::editor
