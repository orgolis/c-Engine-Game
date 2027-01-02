#pragma once

// ============================================================================
// UiSource -- a .ui file as the text it is, changed one value at a time.
//
// The designer (editor/include/ui_designer.h) moves and recolours elements, and what
// it writes is the same file somebody may have typed: comments, empty lines, the order
// of the values, the spaces that line them up and every word it does not know stay as
// they are. A line is counted from 0 here, and is the same one as UiDocument::Placed::line.
//
// Pure text, checked by tools/uidoc_check.
// ============================================================================

#include "ui/widget.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace schizo::ui {

class UiSource {
public:
    UiSource() = default;
    explicit UiSource(const std::string& text);
    std::string text() const;

    int                lines() const { return static_cast<int>(lines_.size()); }
    const std::string& line(int at) const { return lines_[static_cast<std::size_t>(at)]; }

    /// The first word: "button". "" for an empty line or a comment.
    std::string kind(int at) const;
    /// Every `key=value` of a line, in its order, without the quotes.
    std::vector<std::pair<std::string, std::string>> values(int at) const;
    std::optional<std::string> get(int at, const std::string& key) const;
    std::string get_or(int at, const std::string& key, const std::string& otherwise) const { return get(at, key).value_or(otherwise); }
    float       number(int at, const std::string& key, float otherwise) const;
    /// Changes the value where it stands, or puts it at the line's end (before a comment).
    void set(int at, const std::string& key, const std::string& value);
    void set(int at, const std::string& key, float value);
    void remove(int at, const std::string& key);

    /// The `ui` line: modal, pause, cover, and its values (layer). Written at the top when there is none.
    bool        option(const std::string& word) const;
    void        set_option(const std::string& word, bool on);
    std::string option_value(const std::string& key, const std::string& otherwise) const;
    void        set_option_value(const std::string& key, const std::string& value);

    /// The lines with an element on them, in drawing order.
    std::vector<int> elements() const;
    bool             is_element(int at) const;
    /// Puts a line in (at the end for -1) and says where it is now.
    int  insert(int before, const std::string& line);
    /// Takes an element out, with the `row` lines of its list.
    void erase(int at);
    /// Another element's place in the drawing order; a list takes its `row` lines with it. Says where it is now.
    int  move(int at, int before);

    /// What a list's `row` lines say.
    std::vector<std::string> rows(int list) const;
    void                     set_rows(int list, const std::vector<std::string>& rows);

    /// An id nobody has: "button", "button2", ...
    std::string free_id(const std::string& like) const;
    /// Another id, also where the file itself speaks of it: rows, `does`, pages and {id.name}.
    void rename(int at, const std::string& id);

    /// Where the element is on a screen of `w` x `h` reference pixels, and back: writes x, y, w and h
    /// for the anchor it has. Only what changes is written.
    UiRect placed(int at, float w, float h) const;
    void   place(int at, const UiRect& r, float w, float h);
    /// Hangs it from another point; it stays where it is.
    void   set_anchor(int at, const std::string& anchor, float w, float h);

    /// "12", "-3.5": as people write it.
    static std::string written(float v);
    /// As it stands after `=`: in quotes where it needs them.
    static std::string quoted(const std::string& value);

private:
    struct Word { std::size_t from, to; };
    static std::vector<Word> words(const std::string& line);
    static std::string       key_of(const std::string& line, const Word& w);
    void                     append(int at, const std::string& word);
    std::vector<int>         rows_of(int list) const;
    int                      options_line() const;

    std::vector<std::string> lines_;
    std::string              end_ = "\n";          // how its lines end
    bool                     last_ended_ = true;   // the last one too
};

/// The anchors, as they are written; "fill" covers the screen.
extern const char* const kUiAnchors[10];

}  // namespace schizo::ui
